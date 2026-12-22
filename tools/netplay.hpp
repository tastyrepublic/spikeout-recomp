// Network play for the frontends (gamerun, the window): a net::Session
// joined to the boards' input table. Every machine runs every board; the
// local player's inputs go into the table and out to the others, the
// others' come in from the session; a player who drops stands idle.
#pragma once

#include "arcade_settings.hpp"
#include "board_backup.hpp"
#include "input_table.hpp"
#include "node_check.hpp"
#include "games/spikeofe_hooks.hpp"
#include "net/lobby.hpp"
#include "net/session.hpp"
#include "recomp/frame_timing.hpp"
#include "runtime/commboard.hpp"
#include "runtime/rom.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace tools {

// What two machines must share to play together: the ROMs (sampled) and
// the recompiled game (its functions), and the protocol.
// The network board too (`link`, null for the simulated one): its options
// change what the game does, so two machines must have the same.
inline uint64_t build_id(const m3::RomSet& roms, std::size_t functions, const m3::CommBoardOptions* link) {
    uint64_t h = 0xCBF29CE484222325ull;
    auto mix = [&](uint64_t v) { h = (h ^ v) * 0x100000001B3ull; };
    auto mixd = [&](double v) {
        uint64_t bits = 0;
        std::memcpy(&bits, &v, sizeof bits);
        mix(bits);
    };
    mix(net::kProtocol), mix(functions);
    if (!m3::games::enemy_slot_reset()) mix(0x5107u); // (tests: off, every machine's)
    mix(link != nullptr);
    if (link) {
        mix(link->comm_ram_xor), mix(link->host_sees_other_bank), mix(link->cpu_hz), mix(link->irq5_hz);
        mix(link->irq5_per_frame), mixd(link->irq5_phase), mix(link->irq5_on_e0), mix(link->slave_irq5_per_frame);
        mixd(link->link_cycles_per_byte), mix(link->send_waits_for_receive), mix(link->ring_forwarding);
        mix(link->double_buffer), mixd(link->main_frame_hz), mix(link->main_hz), mix(link->link_status);
        mix(link->ring_second_pass), mix(link->slave_table_late);
        if (link->count_matched) mix(0xC0C7u); // (2026-11-19: mixed only when on, so builds from before it differ)
        if (link->cut_through) mix(0xC07u); // (2026-11-25: likewise)
    }
    for (std::size_t r = 0; r < static_cast<std::size_t>(m3::RomRegionId::Count); ++r) {
        const auto& region = roms.region(static_cast<m3::RomRegionId>(r));
        mix(region.size());
        for (std::size_t i = 0; i < region.size(); i += 61) mix(region[i]);
    }
    return h;
}

// A settings EEPROM's 128 bytes (high byte first) as words, and back.
inline std::array<uint16_t, 64> eeprom_words(const std::vector<uint8_t>& bytes) {
    std::array<uint16_t, 64> w{};
    for (std::size_t i = 0; i < 64 && 2 * i + 1 < bytes.size(); ++i) w[i] = static_cast<uint16_t>(bytes[2 * i] << 8 | bytes[2 * i + 1]);
    return w;
}
inline std::vector<uint8_t> eeprom_bytes(const std::array<uint16_t, 64>& w) {
    std::vector<uint8_t> out;
    for (uint16_t v : w) out.push_back(static_cast<uint8_t>(v >> 8)), out.push_back(static_cast<uint8_t>(v));
    return out;
}

// Seat `seat`'s settings EEPROM as every machine starts its board: the
// player's own cabinet's, with the host's country (linked cabinets must
// share one, or the slaves show COUNTRY SETTING DIFFERENT; difficulty
// follows the master, coins and free play stay each cabinet's own:
// docs/fidelity.md). A new cabinet (none yet) starts as the host's. A host
// with none (gamerun's, a blank chip) doesn't set the country; its own
// cabinet then starts as the first other player's: a blank chip on the
// master with a slave's set up never linked (the network check cancelled;
// docs/netplay.md, "gamerun and the window in one game"). Every cabinet blank:
// as they are.
inline std::vector<uint8_t> seat_eeprom(const net::StartInfo& start, std::size_t seat) {
    auto valid = [](const std::vector<uint8_t>& bytes) {
        auto w = eeprom_words(bytes);
        return bytes.size() == 128 && ArcadeSettings{w}.valid();
    };
    const std::vector<uint8_t>& host = start.eeprom.empty() ? std::vector<uint8_t>() : start.eeprom[0];
    std::vector<uint8_t> mine = seat < start.eeprom.size() ? start.eeprom[seat] : std::vector<uint8_t>();
    auto host_words = eeprom_words(host);
    const ArcadeSettings host_settings{host_words};
    if (!valid(host)) {
        if (valid(mine)) return mine;
        for (const std::vector<uint8_t>& other : start.eeprom)
            if (valid(other)) return other;
        return mine;
    }
    auto words = eeprom_words(mine);
    ArcadeSettings settings{words};
    if (mine.size() != 128 || !settings.valid()) return host;
    if (settings.country() != host_settings.country()) settings.set_country(host_settings.country());
    return eeprom_bytes(words);
}

// A settings EEPROM with its country put back (a cabinet's own, kept after
// a game that played it as the host's).
inline std::vector<uint8_t> with_country(const std::vector<uint8_t>& eeprom, int country) {
    auto words = eeprom_words(eeprom);
    ArcadeSettings settings{words};
    if (eeprom.size() != 128 || !settings.valid() || settings.country() == country) return eeprom;
    settings.set_country(country);
    return eeprom_bytes(words);
}

// Rollback's time sync, the window's pace() and gamerun --pace alike: from NetPlay::lead (frames this machine's game
// is ahead of the furthest behind, `ahead`, and of the furthest on, `behind`: negative behind it), each frame shown a
// little later or sooner. Ahead, the others' inputs come that much later for its frames: more guessed, more and
// longer rollbacks. Held close since 2026-11-06: the lead smoothed (a reading moves a frame as packets come), from
// over a frame ahead a fiftieth of a frame later for each frame more (unseen: 98%), as before over 4 (a twentieth
// for each, up to half); behind the furthest on by over 8, a fiftieth sooner for each, up to a tenth; over 60
// behind (a stall), unpaced. It was over 4 ahead before anything: the far players' inputs four frames later, the
// input delay raised that much more (tools::DelayTuner).
class TimeSync {
public:
    static constexpr int64_t kAhead = 4, kBehind = 8, kFar = 60;
    static constexpr double kClose = 1.0; // (smoothed frames ahead before the gentle part)
    struct Step {
        bool free = false;   // far behind: not held to the pace (catch up)
        double later = 0;    // this frame that much of a frame later (negative: sooner)
        bool slowed = false, sooner = false;
    };
    Step step(int64_t ahead, int64_t behind) {
        smooth_ = seen_ ? smooth_ + (static_cast<double>(ahead) - smooth_) * 0.1 : static_cast<double>(ahead); // (~10 frames)
        seen_ = true;
        Step s;
        if (behind < -kFar) return s.free = true, s;
        if (behind < -kBehind) s.sooner = true, s.later -= std::min(0.1, 0.02 * static_cast<double>(-behind - kBehind));
        if (ahead > kAhead) s.slowed = true, s.later += std::min(0.5, 0.05 * static_cast<double>(ahead - kAhead + 1));
        else if (smooth_ > kClose && !gentle_off()) s.slowed = true, s.later += std::min(0.1, 0.02 * (smooth_ - kClose));
        return s;
    }
    static bool gentle_off() { // (tests: SPIKEOUT_SYNC_LOOSE=1, only over 4 ahead as before)
        static const bool off = std::getenv("SPIKEOUT_SYNC_LOOSE") != nullptr;
        return off;
    }

private:
    double smooth_ = 0;
    bool seen_ = false;
};

// A spectator's pace, the window's pace() and gamerun --pace alike. Its inputs come as the players' own link brings
// them (Session::deliver_watched gives a frame out once every seat's are in net::kWatchLag beyond it: the lag moves the
// edge back, it doesn't smooth it), in bursts over a far link. Paced as a player, a frame late for them was caught up
// at once, running at the edge again, and waited at the next burst: on one board over the internet ~220 ms pauses
// every second or two and 1.2x runs between, 22 s of 28 slow (2026-12-03, tools/internet-tests.sh spectator-window-one;
// as old as one-board spectators). Now a frame late (its inputs waited for, or this PC slow) moves the schedule that
// much later, kept as lag: after a few, the bursts come in time. More than kSpare frames in hand (their inputs in
// beyond it): a fiftieth of a frame sooner each frame, until back to that (the lag bounded, ~1 s over kWatchLag).
struct WatchPace {
    static constexpr uint64_t kSpare = 60;
    // The frames past `frame` whose inputs every board has here.
    static uint64_t spare(const InputTable& inputs, std::size_t boards, uint64_t frame) {
        uint64_t least = ~0ull;
        for (std::size_t b = 0; b < boards && b < inputs.boards(); ++b) least = std::min(least, inputs.next(b));
        return least != ~0ull && least > frame + 1 ? least - frame - 1 : 0;
    }
    // How far to move the schedule (seconds; positive: later), this frame `late_s` late against it (negative: early).
    static double shift(double late_s, uint64_t spare) {
        if (late_s > 0) return late_s;
        if (spare > kSpare) return -0.02 / recomp::FrameTiming::kRefreshHz;
        return 0;
    }
};

class NetPlay {
public:
    NetPlay(InputTable& table, uint64_t build, std::function<void(const std::string&)> log)
        : table_(table), log_(std::move(log)) {
        net::Session::Callbacks cb;
        cb.started = [this](const net::StartInfo& info) {
            std::lock_guard guard(lock_);
            start_ = info;
            changed_.notify_all();
        };
        cb.input = [this](uint8_t seat, uint64_t frame, const net::InputBytes& in) {
            table_.set(seat, frame, {in[0], in[1], in[2], in[3]});
            keeper_.input(seat, frame, {in[0], in[1], in[2], in[3]});
            // (the room timing plan: how late this seat's buttons come here, in ms against the time this machine's own
            // schedule ran (or will run) their frame: frame_due's; not in whole frames against how far our game had got,
            // which our own stalls and catch-ups moved, and 17 ms steps hid what matters)
            if (measuring_.load(std::memory_order_relaxed) && seat < lateness_.size()) {
                const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
                std::lock_guard guard(late_lock_);
                if (due_anchor_frame_) {
                    constexpr double kTick = 1e9 / recomp::FrameTiming::kRefreshHz; // (a frame, ns)
                    const double due = static_cast<double>(due_anchor_ns_) +
                                       (static_cast<double>(frame) - static_cast<double>(due_anchor_frame_)) * kTick;
                    const double ms = (static_cast<double>(now) - due) / 1e6;
                    auto& ring = lateness_[seat];
                    ring.push_back(static_cast<int16_t>(std::clamp(ms, -3000.0, 3000.0)));
                    if (ring.size() > kLateKept) ring.pop_front();
                }
            }
        };
        // (a quiet player: guessed as far as the long window meanwhile, standing still: the game goes on)
        cb.quiet = [this](uint8_t seat, bool quiet) { table_.set_quiet(seat, quiet); };
        cb.idle = [this](uint8_t seat, uint64_t frame) { // (its inputs none from there come as anyone's)
            // (and are none here at once: they come as far as the authority's own, and one board a PC reads the other
            // cabinets' a frame or so ahead of its own: with no input delay, a wait for frames made only as ours are)
            // (a player vanished: its last input held net::kDropHeld frames first, as the session fills it and as every
            // guess had it; one whose parting said its inputs end: none at once, as its parting has them already)
            bool ended = false;
            {
                std::lock_guard guard(lock_);
                ended = seat < inputs_ended_.size() && inputs_ended_[seat];
            }
            const uint64_t last_frames = ended ? 0 : ::net::kDropHeld;
            table_.hold_from(seat, frame, {}, last_frames);
            keeper_.hold_from(seat, frame, last_frames);
            {
                std::lock_guard guard(lock_);
                gone_.push_back({seat, frame});
                if (seat < absent_.size()) absent_[seat] = true;
            }
            changed_.notify_all(); // (a wait for its board ends)
        };
        cb.taken = [this](uint8_t seat, uint64_t frame) { // (a player's again: its board asked of its machine as any)
            {
                std::lock_guard guard(lock_);
                if (seat < inputs_ended_.size()) inputs_ended_[seat] = false;
            }
            table_.hold_until(seat, frame);
            keeper_.hold_until(seat, frame);
            node_check_.seat_taken(seat, frame);
            std::lock_guard guard(lock_);
            taken_.push_back(seat);
            seat_taken_at_[seat] = frame;
            keeper_.expect_base(seat, frame); // (its board run whole here as it joined: our copy from it; not our own: JoinBases)
            if (seat < absent_.size()) absent_[seat] = false;
        };
        cb.untaken = [this](uint8_t seat) { // (its take cancelled: open again, held as before it was taken, its player watching)
            table_.hold_until(seat, ~0ull);
            keeper_.hold_until(seat, ~0ull);
            std::lock_guard guard(lock_);
            seat_taken_at_.erase(seat);
            keeper_.expect_base(seat, ~0ull);
        };
        cb.state_wanted = [this] { state_wanted_ = true; };
        cb.resync = [this](const net::StartInfo& info) {
            std::lock_guard guard(lock_);
            resync_ = info;
            resync_pending_ = true;
        };
        cb.desync = [this](uint8_t seat, uint64_t key) {
            ++desyncs_;
            const std::string what = "board " + std::to_string(key % net::kMaxSeats) + " differs from seat " + std::to_string(seat + 1) +
                                     "'s at frame " + std::to_string(key / net::kMaxSeats);
            if (log_) log_(what);
            problem("desync", what, key / net::kMaxSeats);
        };
        cb.log = [this](const std::string& s) {
            if (log_) log_(s);
        };
        // (the log file's only: through log_ the window's room page showed it, "a send failed: system error 65" in place of
        // "waiting for players" on an iPad whose room was open and fine, 2026-12-13)
        cb.detail = [](const std::string& s) { std::printf("net: %s\n", s.c_str()); };
        cb.report_wanted = [this](uint8_t seat, uint64_t frame, std::string why) { // (the host: a joiner's error just after joining)
            const std::string who = seat >= ::net::kMaxSeats ? "a spectator" : "seat " + std::to_string(seat + 1);
            const std::string what = who + " saw the game's Communication error just after joining, at frame " + std::to_string(frame) +
                                     " (" + why + "): this room's report, its history before it";
            if (log_) log_(what);
            problem("comm-error-room", what, frame);
        };
        cb.board_wanted = [this](uint8_t seat, uint64_t frame, bool whole) {
            board_trace("asked by seat " + std::to_string(seat + 1) + " for frame " + std::to_string(frame) + " (here " + std::to_string(frame_now_.load()) + ")" +
                        (whole ? ", whole" : ""));
            if (whole) { // (it has no copy of this board to put a backup on: answered with the whole state, wanted_whole)
                std::lock_guard guard(lock_);
                whole_asked_.insert(seat);
            }
            // (a frame this machine has passed already: told at once, from the backups' sender (with what was queued to it
            // before), not at the game thread's next frame end: that thread can stand waiting for the asker's inputs while
            // the asker stands waiting for this answer; the two stood 30 s, 2026-11-22, a player just seated 30+ frames
            // ahead of the host, which wanted its board whole for the next joiner's state)
            // (but a frame to be run again here, rollback's, a guess wrong at or before it: kept for its run again, as
            // a wrong guess's request is (board_request_again): answered "too late", the asker waited for a later
            // frame, 30 frames more on side runs, and said "no state of it came" (net-cases g15o g24o g28o g29o,
            // 2026-11-29: the request came a frame after the board had run it on a guess found wrong))
            if (frame && frame < frame_now_.load() && rerun_from() <= frame) {
                board_trace("kept: frame " + std::to_string(frame) + " to be run again here");
                board_request_again(seat, frame);
                return;
            }
            if (frame < frame_now_.load()) {
                std::printf("net: seat %u asked for this board's state at frame %llu, gone by here (frame %llu): told so at once\n",
                            seat + 1u, static_cast<unsigned long long>(frame), static_cast<unsigned long long>(frame_now_.load()));
                send_board_after_backups(frame, late_answer(), {seat});
                start_backup_sender();
                return;
            }
            std::lock_guard guard(lock_);
            boards_wanted_.push_back({seat, frame});
        };
        cb.parting = [this](uint8_t seat, uint64_t frame, bool inputs_end) {
            if (inputs_end) { // (its inputs end there: none from the next frame at once, as a step aside's, not after its goodbye)
                {
                    std::lock_guard guard(lock_);
                    if (seat < inputs_ended_.size()) inputs_ended_[seat] = true;
                }
                table_.hold_from(seat, frame + 1, {});
                keeper_.hold_from(seat, frame + 1);
            }
            {
                std::lock_guard guard(lock_);
                partings_.push_back({seat, frame});
            }
            if (inputs_end) changed_.notify_all(); // (a wait for its inputs ends)
        };
        // (a player stepped aside, step 7: its inputs none from the next frame at once (as a drop's, cb.idle), its board
        // whole here from its state at that frame (as a parting's); its player still here, its seat kept: no drop)
        cb.aside = [this](uint8_t seat, uint64_t frame) {
            node_check_.seat_aside(seat, frame);
            table_.hold_from(seat, frame + 1, {});
            keeper_.hold_from(seat, frame + 1);
            {
                std::lock_guard guard(lock_);
                partings_.push_back({seat, frame});
                asides_.push_back({seat, frame});
            }
            changed_.notify_all();
        };
        cb.board = [this](uint8_t seat, uint64_t frame, std::vector<uint8_t> state) {
            board_trace("board of seat " + std::to_string(seat + 1) + " for frame " + std::to_string(frame) + " came, " + std::to_string(state.size()) + " bytes");
            if (state.size() == 8) { // ("too late": the frame that machine was at (late_answer); asked past it next)
                uint64_t at = 0;
                for (int k = 0; k < 8; ++k) at |= uint64_t{state[static_cast<std::size_t>(k)]} << (8 * k);
                std::lock_guard guard(lock_);
                late_hint_[seat] = std::max(late_hint_[seat], at);
            }
            // ("my backup of that frame" (one_board::pack_remote with no state: its 16 bytes of counts): that backup came
            // just before it; the copy kept then, as another backup (for another machine's shadow) may follow at once)
            std::optional<backup::Copy> copy;
            if (state.size() == 16)
                if (backup::Copy c = keeper_.copy(seat); c.frame == frame) copy = std::move(c);
            {
                std::lock_guard guard(lock_);
                boards_[{seat, frame}] = std::move(state);
                if (copy) {
                    for (auto it = board_copies_.begin(); it != board_copies_.end();) // (any never taken, long gone by)
                        it = it->first.first == seat && it->first.second + 600 < frame ? board_copies_.erase(it) : std::next(it);
                    board_copies_[{seat, frame}] = std::move(*copy);
                }
            }
            changed_.notify_all();
        };
        cb.backup = [this](uint8_t seat, uint64_t frame, std::vector<uint8_t> backup) {
            const bool ok = keeper_.backup(seat, backup);
            static const bool say = std::getenv("NET_BACKUPS_IN") != nullptr; // (tests: each backup that comes, and taken or not)
            if (say && log_) log_("backup of seat " + std::to_string(seat + 1) + " at frame " + std::to_string(frame) + ", " +
                                  std::to_string(backup.size() / 1024) + " KB packed: " + (ok ? "kept" : "not from one here"));
            if (ok) return;
            std::lock_guard guard(lock_); // (changes from one not had: its whole asked for next, not from in here)
            backup_missing_.push_back(seat);
        };
        cb.backup_wanted = [this](uint8_t seat) {
            std::lock_guard guard(lock_);
            whole_wanted_.push_back(seat);
        };
        cb.node = [this](uint8_t seat, uint64_t seq, std::vector<uint8_t> node) { node_check_.received(seat, seq, node); };
        session_ = std::make_unique<net::Session>(std::move(cb), build);
        node_check_.set_session(session_.get());
        node_check_.set_problem([this](const std::string& what, uint64_t frame) { problem("node", what, frame); });
    }

    // A problem noticed (tools/problem_report.hpp: a bundle saved for it, the window's; gamerun only logs): an out of
    // step, a made packet different from its real one. Any thread (the session's, the game's).
    void on_problem(std::function<void(const std::string& kind, const std::string& what, uint64_t frame)> fn) {
        std::lock_guard guard(problem_lock_);
        problem_ = std::move(fn);
    }
    void problem(const std::string& kind, const std::string& what, uint64_t frame) {
        std::function<void(const std::string&, const std::string&, uint64_t)> fn;
        {
            std::lock_guard guard(problem_lock_);
            fn = problem_;
        }
        if (fn) fn(kind, what, frame);
    }

    // One board a PC's check: the packets made here for the other cabinets against their real ones (tools/
    // node_check.hpp): the ring's on_departure gives it every packet; set() once the game's seats are known.
    NodeCheck& node_check() { return node_check_; }
    // States of this board asked for whose frames weren't final yet (tools::net_frame::later_state / answer_later): kept
    // with its packet counts then, sent once settled. This board's thread only.
    struct LaterState {
        std::vector<uint8_t> seats;        // (answered with the whole state)
        std::vector<uint8_t> backup_seats; // (answered "my backup", that frame's backup made once final: backup::Maker::keep)
        std::vector<uint8_t> state; // (this board's state at that frame, as board_whole takes it: taken again if it runs again)
        uint64_t taken = 0, sent = 0;
    };
    std::map<uint64_t, LaterState> later_states;

    // One board a PC: every other board's last backup, the packets to it and its player's inputs since
    // (tools::backup); and the seats wanting this machine's own board's next backup whole, since the last asked.
    backup::Keeper& keeper() { return keeper_; }
    // Every board's state for a player joining or a spectator (session().send_state's), packed and sent on the
    // backups' thread: the game goes on meanwhile (packed on the game thread, the host's game held 0.2-0.6 s at each
    // join; the session keeps every frame's inputs, so the state may go out a little after its frame).
    // (`make`: the state, made there too: LinkedState::assemble's 80 MB copy)
    // (each such state as packed, on that thread: the window keeps the newest for its problem bundles; set before play)
    std::function<void(uint64_t frame, const std::vector<uint8_t>& packed)> on_state_packed;
    // (tests: NET_BOARD_TRACE=1, a board's state asked of this machine and its way out, and those coming here, in the log)
    void board_trace(const std::string& what) {
        static const bool on = std::getenv("NET_BOARD_TRACE") != nullptr;
        if (on && log_) log_("board trace: " + what);
    }
    void send_state_later(uint64_t frame, std::function<std::vector<uint8_t>()> make) {
        {
            std::lock_guard guard(backup_lock_);
            BackupOut b;
            b.frame = frame, b.whole_state = true, b.make = std::move(make);
            backups_out_.push_back(std::move(b));
        }
        start_backup_sender();
        backup_queued_.notify_all();
    }
    // This machine's own board's backup out (backup::Maker's, not packed yet) to each of `seats`: packed and sent on
    // a thread of its own (the whole board takes 100 ms or so), every backup in the order given.
    void send_backup(uint64_t frame, std::vector<uint8_t> raw, std::vector<uint8_t> seats) {
        {
            std::lock_guard guard(backup_lock_);
            for (const uint8_t s : seats) ++backups_packing_[s];
            backups_out_.push_back({frame, std::move(raw), std::move(seats), {}, false, {}});
        }
        start_backup_sender();
        backup_queued_.notify_all();
    }
    // Every backup to seat `seat` through (none being packed, the session's last acknowledged): backup_now holds the
    // next back from a seat still taking the last (issue 30).
    bool backup_through(uint8_t seat) {
        {
            std::lock_guard guard(backup_lock_);
            const auto it = backups_packing_.find(seat);
            if (it != backups_packing_.end() && it->second > 0) return false;
        }
        return session_->backup_through(seat);
    }
    void start_backup_sender() {
        {
            std::lock_guard guard(backup_lock_);
            if (!backup_sender_.joinable())
                backup_sender_ = std::jthread([this](std::stop_token stop) {
                    for (;;) {
                        BackupOut b;
                        {
                            std::unique_lock guard2(backup_lock_);
                            backup_queued_.wait(guard2, stop, [&] { return !backups_out_.empty(); });
                            if (stop.stop_requested()) return;
                            b = std::move(backups_out_.front());
                            backups_out_.pop_front();
                            ++backup_in_hand_;
                        }
                        struct InHand { // (handed to the session, or dropped: no longer in hand, whichever way this turn ends)
                            NetPlay& n;
                            ~InHand() {
                                std::lock_guard g(n.backup_lock_);
                                --n.backup_in_hand_;
                            }
                        } in_hand{*this};
                        if (b.whole_state) { // (send_state_later: every board's, to the players and spectators asking)
                            const auto started = std::chrono::steady_clock::now();
                            b.raw = b.make();
                            // (a joiner's state in chunks from several players, item 4: the host's plan and chunks, or a
                            // helper's; the whole state packed too only for a machine still waiting for it (a spectator))
                            const uint64_t host_share = session_->share_frame(), helper_share = session_->share_helper_frame();
                            if (b.frame == host_share || (b.frame == helper_share && !session_->hosting())) {
                                if (const char* dir = std::getenv("SPIKEOUT_SHARE_DUMP"); dir && *dir) { // (tests: the state chunked)
                                    const std::string path = std::string(dir) + "/share-" + std::to_string(b.frame) + "-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count() % 1000000) + ".raw";
                                    if (std::FILE* f = std::fopen(path.c_str(), "wb")) std::fwrite(b.raw.data(), 1, b.raw.size(), f), std::fclose(f);
                                }
                                std::vector<net::Session::ShareChunk> chunks = net::Session::share_chunks(b.raw);
                                std::size_t n = chunks.size(), packed = 0;
                                for (const auto& c : chunks) packed += c.packed.size();
                                if (b.frame == host_share)
                                    session_->share_state(b.frame, static_cast<uint32_t>(b.raw.size()), std::move(chunks));
                                else
                                    session_->share_offer(b.frame, std::move(chunks));
                                std::printf("net: every board's state at frame %llu in %zu chunks, %zu KB packed, %s (in %.0f ms, off the game thread)\n",
                                            static_cast<unsigned long long>(b.frame), n, packed / 1024, b.frame == host_share ? "the host's plan" : "ours offered",
                                            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
                                std::fflush(stdout);
                                if (b.frame != host_share || !session_->state_wanted()) {
                                    if (on_state_packed && b.frame == host_share) on_state_packed(b.frame, net::compress(b.raw));
                                    continue;
                                }
                            }
                            std::vector<uint8_t> packed = net::compress(b.raw);
                            std::printf("net: every board's state at frame %llu: %zu KB, %zu KB packed (in %.0f ms, off the game "
                                        "thread)\n",
                                        static_cast<unsigned long long>(b.frame), b.raw.size() / 1024, packed.size() / 1024,
                                        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
                            std::fflush(stdout);
                            if (on_state_packed) on_state_packed(b.frame, packed); // (kept for a problem's bundle)
                            session_->send_state(b.frame, std::move(packed));
                            continue;
                        }
                        if (b.raw.empty()) { // (send_board_after_backups)
                            for (const uint8_t seat : b.seats) session_->send_board(seat, b.frame, b.board);
                            board_trace("board of frame " + std::to_string(b.frame) + " to the session, " + std::to_string(b.board.size()) + " bytes");
                            continue;
                        }
                        const std::vector<uint8_t> packed = net::compress(b.raw);
                        for (const uint8_t seat : b.seats) session_->send_backup(seat, b.frame, packed);
                        board_trace("backup of frame " + std::to_string(b.frame) + " to the session, " + std::to_string(packed.size() / 1024) + " KB packed");
                        std::lock_guard guard2(backup_lock_);
                        for (const uint8_t seat : b.seats) --backups_packing_[seat];
                    }
                });
        }
        backup_queued_.notify_all();
    }
    // Anything still with the backup sender (queued, or taken and not yet handed to the session): a leaving player waits
    // for it, then for the session's own sending, before its goodbye (its state sent as its backup: one_board_state_by_backup)
    bool backups_sending() {
        std::lock_guard guard(backup_lock_);
        return !backups_out_.empty() || backup_in_hand_ > 0;
    }
    // One board a PC: a board's state for other machines' shadows, sent after the backups queued before it (from
    // their thread: it may say "my backup of this frame", which must come first).
    void send_board_after_backups(uint64_t frame, std::vector<uint8_t> board, std::vector<uint8_t> seats) {
        {
            std::lock_guard guard(backup_lock_);
            backups_out_.push_back({frame, {}, std::move(seats), std::move(board), false, {}});
        }
        backup_queued_.notify_all();
    }
    std::vector<uint8_t> take_whole_wanted() {
        std::lock_guard guard(lock_);
        return std::exchange(whole_wanted_, {});
    }

    // One board a PC (tools/one_board.hpp): the seats that want this machine's own board's state at the end of
    // `frame` (taken: answer each with session().send_board); and a seat's board's state at the end of `frame`, as
    // asked with session().want_board, waited for (nothing: the time is up, or the session closed).
    // (each frame's: the backups to be asked for whole are asked for here, not from the session's own thread)
    std::vector<uint8_t> take_board_requests(uint64_t frame, std::size_t boards = 0) {
        frame_now_.store(frame); // (the frame this machine's board is at: a request for one before it is late on arrival)

        std::vector<uint8_t> missing;
        {
            std::lock_guard guard(lock_);
            missing = std::exchange(backup_missing_, {});
        }
        for (const uint8_t seat : missing) session_->want_backup(seat);
        const uint64_t rerun = rerun_from(); // (before the lock: see set_late_rerun)
        std::lock_guard guard(lock_);
        std::vector<uint8_t> seats;
        for (auto it = boards_wanted_.begin(); it != boards_wanted_.end();)
            if (it->second <= frame) {
                if (it->second == frame) seats.push_back(it->first);
                // (a frame gone by but to be run again here (rollback, a guess wrong at or before it): kept for that run,
                // as board_wanted does with one come after it (net-cases g29o, 2026-11-29: come between that frame's end
                // and the next, it was told "too late" as that frame was about to be run again))
                else if (it->second > 0 && rerun <= it->second) boards_again_.push_back(*it);
                else late_requests_.push_back(*it); // (one asked for a frame gone by: too late, answered with nothing)
                it = boards_wanted_.erase(it);
            } else {
                ++it;
            }
        for (auto it = boards_again_.begin(); it != boards_again_.end();) // (kept while that frame may be run again)
            if (it->second == frame || it->second + kAgainFrames < frame ||
                // (or its frame not to be run again after all: every input up to it in, none guessed wrong back there)
                (boards && it->second < frame && it->second > 0 && table_.all_set(it->second - 1, boards) &&
                 rerun > it->second)) {
                if (it->second == frame) seats.push_back(it->first);
                // (not run again: answered "too late", the asker asking again for a later frame. Dropped unanswered, it waited
                // 30 s for it, its game held for it and this machine for its inputs, 2026-11-23)
                else late_requests_.push_back(*it);
                it = boards_again_.erase(it);
            } else {
                ++it;
            }
        return seats;
    }
    // Those asked for a frame already gone by here when the asking came (each seat and frame): answered at once with an
    // empty state, which the asker takes as none (one_board::unpack_remote) and asks again for a later frame. Dropped
    // without a word, the asker waited wait_board's 30 s, the whole room standing (2026-11-22, a room on one board as
    // a late player took a seat: one machine 30+ frames ahead of the host when its request came)
    std::vector<std::pair<uint8_t, uint64_t>> take_late_requests() {
        std::lock_guard guard(lock_);
        return std::exchange(late_requests_, {});
    }
    // ("too late"'s answer: this machine's frame now, 8 bytes, which one_board::unpack_remote takes as no state (fewer
    // than its 16), on any build; this build's asker asks past it next, ask_at)
    std::vector<uint8_t> late_answer() const {
        std::vector<uint8_t> out(8);
        const uint64_t at = frame_now_.load();
        for (int k = 0; k < 8; ++k) out[static_cast<std::size_t>(k)] = static_cast<uint8_t>(at >> (8 * k));
        return out;
    }
    // The frame to ask seat `seat`'s machine for its board's state at, at least `frame`: kAskMargin past where it said it
    // was when last told "too late" (it goes on meanwhile: the answer's way back and the next request's way there).
    static constexpr uint64_t kAskMargin = 20;
    // And past where its machine is now, as its datagrams say (its own input frame, half the round trip and their age
    // added, its delay off: its game's frame, which its "too late" goes by): a machine far behind the room (catching up
    // after a step aside, a slow spectator) asked for frames its answerers had passed, told "too late" one round trip at
    // a time, ~20 frames past each answer, and missed the frame its seat was taken from: the room waited ~70 s for it
    // (net-cases -Players 4 g22jo, 2026-12-02)
    uint64_t ask_at(uint8_t seat, uint64_t frame) {
        uint64_t at = frame;
        {
            const auto t = session_->timing();
            constexpr double kFrameMs = 1000.0 / recomp::FrameTiming::kRefreshHz;
            if (seat < t.size() && t[seat].own != 0 && t[seat].own_age_ms >= 0 && t[seat].quiet_ms >= 0 && t[seat].quiet_ms <= 1000) {
                const double transit = t[seat].rtt > 0 ? t[seat].rtt / 2.0 : 0.0;
                const double game = static_cast<double>(t[seat].own) + (transit + t[seat].own_age_ms) / kFrameMs -
                                    (t[seat].delay > 0 ? t[seat].delay : 0);
                if (game > 0) at = std::max(at, static_cast<uint64_t>(game + 0.5) + kAskMargin);
            } else if (const auto room = room_frame(seat)) {
                // (nothing heard from that machine itself (a spectator talks to the host alone): the room's frame, the
                // furthest player's: the same g16o, the spectator 2 s behind asking two players for a frame they had
                // passed, standing 129 s for states that never came)
                at = std::max(at, room->game + kAskMargin);
            }
        }
        std::lock_guard guard(lock_);
        const auto h = late_hint_.find(seat);
        return h == late_hint_.end() ? at : std::max(at, h->second + kAskMargin);
    }
    // One board here (rollback): the first frame to be run again for a shadow's state still to come late
    // (one_board::Game::late_rerun_from), asked without this one's lock held (the game's lock is held when it asks
    // things of this one); none (nullptr): no one-board game. With a guess wrong at or before it, a frame gone by here
    // may still be run again: a state asked for it is kept for that run (boards_again_), not told "too late".
    void set_late_rerun(std::function<uint64_t()> from) {
        std::lock_guard guard(rerun_lock_);
        late_rerun_ = std::move(from);
    }
    uint64_t rerun_from() {
        uint64_t from = table_.wrong_from();
        std::lock_guard guard(rerun_lock_);
        if (late_rerun_) from = std::min(from, late_rerun_());
        return from;
    }
    // (rollback: one taken for a frame run on a wrong guess: asked again, for when that frame is run again: kept that
    // long, not dropped as gone by at the next frame)
    void board_request_again(uint8_t seat, uint64_t frame) {
        std::lock_guard guard(lock_);
        boards_again_.push_back({seat, frame});
    }
    // The room timing plan's measure: how late each seat's buttons come here (`on`: measuring; turning it off, or
    // reset(): what was measured let go, as after a new plan: only what comes once it has settled counts).
    void set_measuring(bool on) {
        if (measuring_.exchange(on) == on || on) return;
        reset_measures();
    }
    void reset_measures() {
        std::lock_guard guard(late_lock_);
        for (auto& ring : lateness_) ring.clear();
        due_anchor_frame_ = 0;
    }
    // This machine's schedule: `frame` runs at `due` (its pace's; each paced frame). The time each seat's buttons are
    // measured against.
    void frame_due(uint64_t frame, std::chrono::steady_clock::time_point due) {
        std::lock_guard guard(late_lock_);
        due_anchor_frame_ = frame, due_anchor_ns_ = std::chrono::duration_cast<std::chrono::nanoseconds>(due.time_since_epoch()).count();
    }
    // Seat `seat`'s jitter here, ms: how much later than usual its late buttons come (the 95th percentile of their
    // lateness over the last ~10 s less its median: the same whatever the plan and time sync do, which only move both).
    // None: too few measured.
    // (tests: ROOM_PLAN_DEBUG: a seat's lateness here, ms: samples, 5th, 50th and 95th percentiles)
    std::array<int, 4> lateness_stats(std::size_t seat) const {
        std::vector<int16_t> v;
        {
            std::lock_guard guard(late_lock_);
            if (seat < lateness_.size()) v.assign(lateness_[seat].begin(), lateness_[seat].end());
        }
        if (v.empty()) return {0, 0, 0, 0};
        std::sort(v.begin(), v.end());
        return {static_cast<int>(v.size()), v[v.size() * 5 / 100], v[v.size() / 2], v[v.size() * 95 / 100]};
    }
    std::optional<int> jitter_ms(std::size_t seat) const {
        std::vector<int16_t> v;
        {
            std::lock_guard guard(late_lock_);
            if (seat >= lateness_.size() || lateness_[seat].size() < 300) return std::nullopt;
            v.assign(lateness_[seat].begin(), lateness_[seat].end());
        }
        const auto at = [&](std::size_t pct) {
            const auto it = v.begin() + static_cast<std::ptrdiff_t>(v.size() * pct / 100);
            std::nth_element(v.begin(), it, v.end());
            return static_cast<int>(*it);
        };
        const int median = at(50), late = at(95);
        return std::max(0, late - median);
    }
    // The players who stepped aside (step 7), each after a frame, since the last asked (for the notices).
    std::vector<std::pair<uint8_t, uint64_t>> take_asides() {
        std::lock_guard guard(lock_);
        return std::exchange(asides_, {});
    }
    // This machine stepping aside after `frame` (step 7: Session::step_aside): our own cabinet's inputs none from the next
    // here too at once (the authority's from there, as any open seat's), until it is ours again (cb.taken). True: done.
    bool step_aside(std::size_t me, uint64_t frame) {
        if (!session_->step_aside(frame)) return false;
        table_.hold_from(me, frame + 1, {});
        node_check_.seat_aside(me, frame);
        keeper_.hold_from(me, frame + 1);
        return true;
    }
    // The seats leaving, each after a frame, their boards' states at its end to come (Session::announce_parting); and
    // those whose player has gone (left or dropped), since the last asked.
    std::vector<std::pair<uint8_t, uint64_t>> take_partings() {
        std::lock_guard guard(lock_);
        return std::exchange(partings_, {});
    }
    // (each with the frame its inputs are none from: the same on every machine, agreed)
    std::vector<std::pair<uint8_t, uint64_t>> take_gone() {
        std::lock_guard guard(lock_);
        return std::exchange(gone_, {});
    }
    // The frame seat `seat` became a player's in a game joined in progress (none: a player from the start, or not
    // heard): its machine runs every board whole there, its copies of this board made from its own
    // (backup::Maker::changes_since, net_frame::JoinBases).
    std::optional<uint64_t> seat_taken_at(uint8_t seat) {
        std::lock_guard guard(lock_);
        const auto it = seat_taken_at_.find(seat);
        return it == seat_taken_at_.end() ? std::nullopt : std::optional<uint64_t>(it->second);
    }
    // (each board's ring counts at its snapshot point of every 32nd frame (the frames a seat is taken from, and rollback
    // keeps: a copy of it read out of rollback after that frame needs them, net_frame::JoinBases); run again, noted again)
    void note_counts(uint8_t seat, uint64_t frame, uint64_t taken, uint64_t sent) {
        std::lock_guard guard(lock_);
        auto& at = counts_at_[seat];
        at[frame] = {taken, sent};
        while (at.size() > 16) at.erase(at.begin());
    }
    std::optional<std::pair<uint64_t, uint64_t>> counts_at(uint8_t seat, uint64_t frame) {
        std::lock_guard guard(lock_);
        const auto s = counts_at_.find(seat);
        if (s == counts_at_.end()) return std::nullopt;
        const auto it = s->second.find(frame);
        return it == s->second.end() ? std::nullopt : std::optional<std::pair<uint64_t, uint64_t>>(it->second);
    }
    // This machine joined in progress: its own board's first backup, at its seat's frame (net_frame::JoinBases): none
    // yet, waited for there (the frame known before it was run), taken, or not to be (known too late: the whole sent).
    enum class OwnBase : uint8_t { none, waiting, taken, whole };
    std::atomic<OwnBase> own_base{OwnBase::none};
    bool own_base_only = false; // (waiting as a player back from stepping aside: its copies of the others not made anew; its own board's thread)
    // (once: this machine, joined in progress, sets its copies of the others expected: net_frame::JoinBases)
    // (and again whenever our seat's frame changes (SeatPromise: moved later, or the take called off and taken again
    // from another): our copies of the others expected at that frame, not the first one. Set once, a joiner whose take
    // was called off at 7,104 and taken again from 5,568 waited for copies at 7,104, a late shadow's load standing on
    // them, net-cases g11o at 4 players, 2026-12-05. The others' side: cb.taken / cb.untaken, each take its frame)
    bool join_bases_for(uint64_t from) { return join_bases_from_.exchange(from) != from; }
    bool join_bases_unset() const { return join_bases_from_.load() == 0; }
    void forget_seat_taken(uint8_t seat) {
        std::lock_guard guard(lock_);
        seat_taken_at_.erase(seat);
    }
    // (a joiner's copy of seat `seat`'s board not made after all: its whole asked for)
    void base_missed(uint8_t seat) {
        keeper_.expect_base(seat, ~0ull);
        std::lock_guard guard(lock_);
        backup_missing_.push_back(seat);
    }
    // And those taken by a player (a game joined in progress), since the last asked.
    std::vector<uint8_t> take_taken() {
        std::lock_guard guard(lock_);
        return std::exchange(taken_, {});
    }
    // One board a PC: a board's state for a shadow said to be its backup of `frame` (send_board_after_backups): the
    // copy kept here of that board, once that backup is in (sent before it; a few seconds at most).
    // Whether seat `seat` asked for this board's state whole (Session::want_board: no copy of it there): true once,
    // as it's answered (net_frame::backup_or_whole).
    bool take_whole_asked(uint8_t seat) {
        std::lock_guard guard(lock_);
        return whole_asked_.erase(seat) != 0;
    }
    std::optional<backup::Copy> backup_at(uint8_t seat, uint64_t frame) {
        {
            std::lock_guard guard(lock_);
            if (const auto it = board_copies_.find({seat, frame}); it != board_copies_.end()) {
                backup::Copy copy = std::move(it->second);
                board_copies_.erase(it);
                return copy;
            }
        }
        // (that backup came just before its note, on the same channel (cb.board): its copy here is at that frame now,
        // or can't be (changes from one this machine never had: its whole is asked for), unless a base is still to come
        // from this machine's own run (Keeper::expect_base: the backups held meanwhile go on it then). Only that is
        // waited for, 5 s at most by the clock. Was: always, 5,000 sleeps of 1 ms, ~15.6 ms each on Windows: a joiner
        // without a copy of that seat stood 78 s at a shadow's late load, the room with it, net-cases g11o at 4
        // players, 2026-12-05)
        for (const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
             keeper_.expecting(seat) && std::chrono::steady_clock::now() < until;) {
            const auto f = keeper_.frame(seat);
            if (f && *f >= frame) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        backup::Copy copy = keeper_.copy(seat);
        if (copy.frame != frame) return std::nullopt;
        return copy;
    }
    // Whether that state has come (waited for up to `timeout`), left for wait_board.
    bool has_board(uint8_t seat, uint64_t frame, std::chrono::milliseconds timeout) {
        std::unique_lock guard(lock_);
        return changed_.wait_for(guard, timeout, [&] { return boards_.count({seat, frame}) != 0; });
    }
    std::optional<std::vector<uint8_t>> wait_board(uint8_t seat, uint64_t frame, std::chrono::milliseconds timeout) {
        std::unique_lock guard(lock_);
        changed_.wait_for(guard, timeout, [&] { return boards_.count({seat, frame}) != 0 || (seat < absent_.size() && absent_[seat]); });
        const auto it = boards_.find({seat, frame});
        if (it == boards_.end()) return std::nullopt;
        std::vector<uint8_t> state = std::move(it->second);
        boards_.erase(it);
        return state;
    }

    net::Session& session() { return *session_; }

    // Rollback's time sync: how far this machine (seat `me`) runs ahead of the others, in frames, as their inputs
    // show it (each frame's inputs go out as that machine sets them, the input delay on: the same for all is
    // assumed), half the round trip allowed for their way here. `ahead`: of the furthest behind, `behind`: of the
    // furthest ahead (negative: behind it). Machines not heard from for a while (gone silent: a crash, a stall) left
    // out: the game runs on with guesses for them rather than waiting. None to go by: both 0.
    struct Lead {
        int64_t ahead = 0, behind = 0;
    };
    Lead lead(std::size_t me) const {
        const auto t = session_->timing();
        // (game frames, not input frames: each machine's inputs run its own delay ahead of its game, and each chooses
        // its own (tools::DelayTuner): a machine with a longer one looked ahead as far, and was slowed for nothing)
        const bool delays = t[me].delay >= 0;
        const int64_t mine = static_cast<int64_t>(t[me].next) - (delays ? t[me].delay : 0);
        // (the room timing plan: each machine aims to run its offset ahead of the room's clock, so the others are measured
        // against where they should be from us, not level: docs/room-timing.md)
        const auto plan = session_->plan();
        const auto offset = [&](std::size_t s) -> int64_t { return plan && s < plan->offset.size() ? plan->offset[s] : 0; };
        Lead l;
        bool any = false;
        for (std::size_t s = 0; s < t.size(); ++s) {
            if (s == me || t[s].quiet_ms < 0 || t[s].quiet_ms > 300 || t[s].next == 0) continue;
            const int64_t transit = t[s].rtt > 0 ? static_cast<int64_t>(t[s].rtt / 2 / 17.4 + 0.5) : 0;
            const int64_t theirs = static_cast<int64_t>(t[s].next) - (delays && t[s].delay >= 0 ? t[s].delay : delays ? t[me].delay : 0);
            const int64_t d = mine - (theirs + transit) - (offset(me) - offset(s));
            l.ahead = any ? std::max(l.ahead, d) : d;
            l.behind = any ? std::min(l.behind, d) : d;
            any = true;
        }
        return l;
    }

    // Where the room's game is now, in game frames (seat `me` left out), as the players' own datagrams say: each
    // one's own input frame, its input delay off, half the round trip and the time since it came added (both at the
    // game's pace). Not the inputs received: a joiner gets those seconds late, its backlog still pouring in, so the
    // received ones said a joiner gaining on the room was falling behind (docs/slow-players.md, step 2). The furthest of
    // the players (an open seat, a machine not heard from for a second or itself still catching up behind them
    // doesn't hold it back); none to go by: nothing. `inputs`: the same moment in the input streams' frames (the
    // furthest player's own input frame now, its delay on: what a seat frame such as Session::take_seat's is in).
    // `backlog`: the most frames of a player's inputs that exist (its last datagram said so) but haven't come here in
    // order yet: a joiner's backlog still on its way. 0 (or the few of one datagram): nothing left to come but the live
    // frames, so whatever we can't run yet is only the wire.
    struct Room {
        uint64_t game = 0, inputs = 0, backlog = 0;
    };
    std::optional<Room> room_frame(std::size_t me) const {
        const auto t = session_->timing();
        constexpr double kFrameMs = 1000.0 / recomp::FrameTiming::kRefreshHz;
        std::optional<Room> room;
        // (the room timing plan: each machine runs its offset ahead of the room's clock: its frame taken to where ours
        // should be beside it, docs/room-timing.md)
        const auto plan = session_->plan();
        const auto offset = [&](std::size_t s) -> double { return plan && s < plan->offset.size() ? plan->offset[s] : 0; };
        for (std::size_t s = 0; s < t.size(); ++s) {
            if (s == me || !t[s].playing || t[s].own == 0 || t[s].own_age_ms < 0 || t[s].quiet_ms < 0 || t[s].quiet_ms > 1000) continue;
            const double transit = t[s].rtt > 0 ? t[s].rtt / 2.0 : 0.0;
            const double inputs = static_cast<double>(t[s].own) + (transit + t[s].own_age_ms) / kFrameMs;
            const double game = inputs - (t[s].delay > 0 ? t[s].delay : 0) - offset(s) + offset(me);
            const uint64_t backlog = t[s].own > t[s].next ? t[s].own - t[s].next : 0;
            const Room r{game > 0 ? static_cast<uint64_t>(game + 0.5) : 0, static_cast<uint64_t>(inputs + 0.5), 0};
            const uint64_t most = room ? std::max(room->backlog, backlog) : backlog;
            if (!room || r.game > room->game) room = r;
            room->backlog = most;
        }
        return room;
    }

    // Until the game starts (the host's start, or ours), or the time is up.
    std::optional<net::StartInfo> wait_start(std::chrono::milliseconds timeout) {
        std::unique_lock guard(lock_);
        if (timeout.count() > 0) changed_.wait_for(guard, timeout, [&] { return start_.has_value(); }); // (0: a look; a wait of 0 slept a timer tick, net::LobbyClient::next)
        return start_;
    }

    // The local player's inputs set at the end of `frame`: out to the others,
    // and into the table as the session takes them (a cabinet taken in a
    // game in progress: only from the frame it is ours).
    void local(std::size_t /*seat*/, uint64_t frame, const InputTable::Inputs& in) {
        session_->local_input(frame, {in.bank0, in.bank1, in.controls, in.controls2});
    }
    // The host: a machine waits for every board's state (send it with
    // session().send_state, compressed); true once a request.
    bool take_state_request() { return state_wanted_.exchange(false); }
    // Ours out of step: every board as the host has them, to run on from.
    std::optional<net::StartInfo> take_resync() {
        std::lock_guard guard(lock_);
        auto r = std::move(resync_);
        resync_.reset();
        resync_pending_ = false;
        return r;
    }
    // One has come (the boards stop, to run on from it).
    bool resync_pending() const { return resync_pending_; }
    // A board's hash at the end of `frame` (compared with the others').
    void hash(uint64_t frame, std::size_t board, uint64_t hash) { session_->report_hash(frame * net::kMaxSeats + board, hash); }
    uint64_t desyncs() const { return desyncs_; }

private:
    InputTable& table_;
    std::function<void(const std::string&)> log_;
    std::mutex problem_lock_;
    std::function<void(const std::string&, const std::string&, uint64_t)> problem_;
    std::mutex lock_;
    std::condition_variable changed_;
    std::optional<net::StartInfo> start_, resync_;
    std::vector<std::pair<uint8_t, uint64_t>> boards_wanted_, partings_;     // (seat, frame)
    std::set<uint8_t> whole_asked_; // (seats that asked for this board's state whole: no copy of it there, Session::want_board)
    std::vector<std::pair<uint8_t, uint64_t>> asides_;                       // (seat, frame: stepped aside after it, take_asides)
    std::vector<std::pair<uint8_t, uint64_t>> boards_again_;                 // (seat, frame: rollback's, board_request_again)
    std::vector<std::pair<uint8_t, uint64_t>> late_requests_;                // (seat, frame: asked too late, take_late_requests)
    std::atomic<uint64_t> frame_now_{0}; // (the frame this machine's board last ended: take_board_requests)
    std::array<bool, ::net::kMaxSeats> inputs_ended_{}; // (seats whose parting said their inputs end: cb.idle, none held)
    static_assert(InputTable::kGuessHeld == ::net::kDropHeld, "a vanished player's drop must be what was guessed for it");
    std::mutex rerun_lock_; // (late_rerun_'s: never with lock_ held)
    std::function<uint64_t()> late_rerun_;
    // The room timing plan's measure (cb.input): how late each seat's buttons came, the last kLateKept, while measuring
    static constexpr std::size_t kLateKept = 3600; // (~60 s: the jitter measured over a minute, not 10 s)
    uint64_t due_anchor_frame_ = 0; // (frame_due: 0 none)
    int64_t due_anchor_ns_ = 0;
    std::atomic<bool> measuring_{false};
    mutable std::mutex late_lock_;
    std::array<std::deque<int16_t>, net::kMaxSeats> lateness_{};
    std::map<uint8_t, uint64_t> late_hint_; // (each seat's machine's frame, as its last "too late" said)
    static constexpr uint64_t kAgainFrames = 256;                             // (longer than rollback's window)
    std::vector<std::pair<uint8_t, uint64_t>> gone_;
    std::vector<uint8_t> taken_, whole_wanted_, backup_missing_;
    std::map<uint8_t, uint64_t> seat_taken_at_; // (cb.taken: each seat's frame, taken in progress)
    std::atomic<uint64_t> join_bases_from_{0}; // (join_bases_for: the seat frame our copies' bases are expected at)
    std::map<uint8_t, std::map<uint64_t, std::pair<uint64_t, uint64_t>>> counts_at_; // (note_counts)
    std::array<bool, net::kMaxSeats> absent_{}; // (by seat: its player gone, nobody's since)
    std::map<std::pair<uint8_t, uint64_t>, std::vector<uint8_t>> boards_; // (seat, frame): a board's state, compressed
    std::map<std::pair<uint8_t, uint64_t>, backup::Copy> board_copies_;    // (and "my backup": the copy as it came)
    backup::Keeper keeper_{net::kMaxSeats};
    NodeCheck node_check_;
    std::atomic<uint64_t> desyncs_{0};
    std::atomic<bool> state_wanted_{false}, resync_pending_{false};
    std::unique_ptr<net::Session> session_; // (its thread, calling back into the above, stops before them)
    // (backups being packed and sent: stopped first, before the session they send through)
    struct BackupOut {
        uint64_t frame = 0;
        std::vector<uint8_t> raw, seats;
        std::vector<uint8_t> board; // (send_board_after_backups: a board's state, sent as is; raw empty)
        bool whole_state = false;   // (send_state_later: every board's state, made by `make`, for session().send_state)
        std::function<std::vector<uint8_t>()> make;
    };
    std::mutex backup_lock_;
    std::condition_variable_any backup_queued_;
    std::deque<BackupOut> backups_out_;
    std::map<uint8_t, int> backups_packing_; // (by seat: backups queued here, not handed to the session yet)
    int backup_in_hand_ = 0;                 // (the sender: one taken from the queue, not handed to the session yet: backups_sending)
    std::jthread backup_sender_;
};

// ---- Internet play: the lobby (net::LobbyClient) ----

// Whether every other player's inputs (seats with a player, not `me`) are known here past `frame`: every board's state
// taken at `frame` then waits for none (the empty cabinets are the authority's to fill, with its own).
inline bool players_inputs_past(const net::Session& session, std::size_t me, uint64_t frame) {
    const auto seats = session.seats();
    for (std::size_t s = 0; s < seats.size(); ++s)
        if (s != me && seats[s].state == net::Session::SeatView::State::playing &&
            session.inputs_known(static_cast<uint8_t>(s)) <= frame)
            return false;
    return true;
}

// (tests: SPIKEOUT_RAM_DUMP=DIR@FROM-TO, each board's main RAM written at the frames hashed between them, as
// DIR/TAG-b<board>-f<frame>.bin (TAG: SPIKEOUT_RAM_DUMP_TAG, else "run"): what differs when a hash check does)
inline void ram_dump(std::size_t board, uint64_t frame, const uint8_t* ram, std::size_t size) {
    static const char* spec = std::getenv("SPIKEOUT_RAM_DUMP");
    if (!spec) return;
    static std::string dir;
    static unsigned long long from = 0, to = 0;
    static const bool parsed = [] {
        const std::string s = spec;
        const auto at = s.rfind('@');
        dir = s.substr(0, at);
        if (at != std::string::npos) std::sscanf(s.c_str() + at + 1, "%llu-%llu", &from, &to);
        return true;
    }();
    (void)parsed;
    if (frame < from || (to && frame > to)) return;
    const char* tag = std::getenv("SPIKEOUT_RAM_DUMP_TAG");
    const std::string path = dir + "/" + (tag ? tag : "run") + "-b" + std::to_string(board) + "-f" + std::to_string(frame) + ".bin";
    if (std::FILE* f = std::fopen(path.c_str(), "wb")) {
        std::fwrite(ram, 1, size, f);
        std::fclose(f);
    }
}

inline std::string hex64(uint64_t v) {
    char buf[20];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(v));
    return buf;
}

inline net::Json address_list(const std::vector<net::Address>& list) {
    net::Json out = net::Json::array();
    for (const net::Address& a : list) out.push(a.str());
    return out;
}

inline std::vector<net::Address> parse_addresses(const net::Json& list) {
    std::vector<net::Address> out;
    for (const net::Json& j : list.items())
        if (auto a = net::parse_address(j.as_string())) out.push_back(*a);
    return out;
}

// The lobby connected and greeted (its welcome: whether it offers a relay).
inline std::optional<net::Json> lobby_hello(net::LobbyClient& lobby, uint64_t build, const std::string& name,
                                            const std::string& url) {
    lobby.connect(hex64(build), name, url);
    auto welcome = lobby.wait_for("welcome", 10000);
    if (!welcome || (*welcome)["t"].as_string() != "welcome") return std::nullopt;
    return welcome;
}

// The lobby asked for a login to the relay (Cloudflare's TURN).
inline net::Json turn_message() {
    net::Json m = net::Json::object();
    m.set("t", "turn");
    return m;
}
// The lobby's answer to it: the relay asked for an address with that login. False: no relay in it.
inline bool use_turn(const net::Json& turn, net::Session& session) {
    for (const net::Json& server : turn["iceServers"].items()) {
        const std::string& user = server["username"].as_string();
        std::vector<net::Address> addresses; // (each UDP address it gives, tried in turn: Cloudflare's 3478 and 53)
        for (const net::Json& u : server["urls"].items()) {
            const std::string& url = u.as_string(); // turn:HOST:PORT?transport=udp
            if (user.empty() || url.rfind("turn:", 0) != 0 || url.find("transport=udp") == std::string::npos) continue;
            const std::size_t colon = url.find(':', 5), q = url.find('?');
            const auto ip = net::resolve(url.substr(5, colon - 5));
            const unsigned long port = std::strtoul(url.substr(colon + 1, q - colon - 1).c_str(), nullptr, 10);
            if (ip && port) addresses.push_back({*ip, static_cast<uint16_t>(port)});
        }
        if (addresses.empty()) continue;
        session.use_relay(addresses, user, server["credential"].as_string());
        return true;
    }
    return false;
}

// The session's addresses on the internet before it is offered or joins:
// our router's (Cloudflare's STUN), and a relay address (Cloudflare's TURN,
// credentials from the lobby) if the lobby has one. Up to a few seconds.
inline void find_addresses(net::LobbyClient& lobby, net::Session& session, bool relay,
                           const std::function<void(const std::string&)>& log) {
    // (tests: SPIKEOUT_TEST_NO_RELAY_AT_FIRST: none got here, asked for again later: tools/relay_keeper.hpp)
    if (std::getenv("SPIKEOUT_TEST_NO_RELAY_AT_FIRST")) relay = false;
    if (const auto stun = net::resolve("stun.cloudflare.com")) session.find_public_address({*stun, 3478});
    if (relay) {
        lobby.send(turn_message());
        if (const auto turn = lobby.wait_for("turn", 5000); turn && (*turn)["t"].as_string() == "turn") {
            use_turn(*turn, session);
        } else if (log) {
            log("no relay from the lobby");
        }
    }
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5); // (a relay refused on one port: the next)
    while (std::chrono::steady_clock::now() < until &&
           (!session.public_address() || (relay && !session.relay_address())))
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (log) log(std::string("internet: ") + (session.public_address() ? "our address " + session.public_address()->str() : "no public address") +
                 (session.relay_address() ? ", relay " + session.relay_address()->str() : ""));
}

// Offers the session's game on the lobby (public: in its list; either way
// by the code returned). `takeover`: the code of the room this machine hosts
// now (its host left the game in progress): the lobby lists it under that
// code again, as it was, if it still remembers it (else a new code).
inline net::Json offer_message(net::Session& session, const std::string& name, uint8_t seats, bool listed, const std::string& takeover) {
    net::Json m = net::Json::object();
    m.set("t", "host"), m.set("name", name), m.set("seats", static_cast<int>(seats)), m.set("public", listed);
    m.set("session", hex64(session.session_id())), m.set("port", static_cast<int>(session.port()));
    m.set("candidates", address_list(session.candidates()));
    if (!takeover.empty()) m.set("takeover", takeover);
    m.set("key", hex64(session.room_key())); // (the lobby's alone: our own room listed again over another connection)
    return m;
}
inline std::optional<std::string> lobby_offer(net::LobbyClient& lobby, net::Session& session, const std::string& name,
                                              uint8_t seats, bool listed, const std::string& takeover = {}) {
    lobby.send(offer_message(session, name, seats, listed, takeover));
    const auto hosted = lobby.wait_for("hosted", 10000);
    if (!hosted || (*hosted)["t"].as_string() != "hosted") return std::nullopt;
    return (*hosted)["code"].as_string();
}

// The host's part while players join: each joiner's addresses opened to, its country (the lobby's) kept.
inline void lobby_pump(net::LobbyClient& lobby, net::Session& session) {
    while (auto m = lobby.next())
        if ((*m)["t"].as_string() == "joiner") session.expect(parse_addresses((*m)["candidates"]), (*m)["country"].as_string());
}

// Joins the game with this code (the session listening, its addresses found).
// (`watch`: as a spectator, Session::watch; the lobby lets one into a full game)
inline bool lobby_join(net::LobbyClient& lobby, net::Session& session, uint64_t build, const std::string& code,
                       const std::string& name, std::string& error, bool watch = false) {
    net::Json m = net::Json::object();
    m.set("t", "join"), m.set("code", code), m.set("port", static_cast<int>(session.port()));
    if (watch) m.set("watch", true);
    m.set("candidates", address_list(session.candidates()));
    lobby.send(m);
    const auto joining = lobby.wait_for("joining", 10000);
    if (!joining || (*joining)["t"].as_string() != "joining") {
        error = joining ? (*joining)["why"].as_string() : "the lobby didn't answer";
        return false;
    }
    net::GameInfo game;
    game.session = std::strtoull((*joining)["session"].as_string().c_str(), nullptr, 16);
    game.build = build;
    game.name = (*joining)["name"].as_string();
    game.seats = static_cast<uint8_t>((*joining)["seats"].as_number(2));
    game.candidates = parse_addresses((*joining)["candidates"]);
    if (!(watch ? session.watch(game, name) : session.join(game, name))) {
        error = session.error();
        return false;
    }
    return true;
}

} // namespace tools
