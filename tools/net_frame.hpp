// Network play's steps at the end of a board's frame, shared by the window (tools/spikeout.cpp) and gamerun, so that
// the tests run the code players run (docs/handoff.md, the owner's plan step 2: one shared network set-up). Each step
// is the window's, as it was; gamerun's test modes add their own around them.
#pragma once

#include "board_backup.hpp"
#include "faults.hpp"
#include "game_history.hpp"
#include "games/games.hpp"
#include "games/spikeofe_hooks.hpp"
#include "input_table.hpp"
#include "net/compress.hpp"
#include "netplay.hpp"
#include "one_board.hpp"
#include "recording.hpp"
#include "rollback.hpp"
#include "rollback_end.hpp"
#include "room_timing.hpp"
#include "self_spoken.hpp"
#include "recomp/context.hpp"
#include "runtime/netboard.hpp"
#include "runtime/rom.hpp"
#include "runtime/state.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace tools::net_frame {

// The machines' check that they agree: every kHashEvery frames each board's main RAM hash goes to the others. Without
// rollback at once; with it kept until that frame is settled here (every board's inputs to it in, none guessed wrong):
// a frame that won't be run again.
constexpr uint64_t kHashEvery = 120;

struct Hashes {
    std::map<uint64_t, uint64_t> pending; // (rollback: frame -> hash, waiting to be settled)
    // (each settled hash also here: the game's recording keeps them, tools/net_record.hpp version 2)
    std::function<void(uint64_t frame, std::size_t index, uint64_t hash)> settled;

    // At the end of `frame`: its hash taken (`hashed`: this board's RAM is the real one here: not a shadow's, which is
    // exact only in what it sends), then those now settled sent.
    void frame_end(NetPlay& net, const InputTable& inputs, bool rollback, std::size_t boards, std::size_t index, uint64_t frame,
                   std::span<const uint8_t> ram, bool hashed) {
        net.node_check().own_frame(index, ram, rollback, frame); // (our cabinet out of the team: its packets sent as made)
        if (hashed && frame % kHashEvery == 0) {
            const uint64_t h = self_spoken::net_hash(ram); // (a node out of the team: its unread bytes left out)
            if (rollback) pending[frame] = h;
            else send(net, index, frame, h);
            ram_dump(index, frame, ram.data(), ram.size());
        }
        while (!pending.empty() && pending.begin()->first <= frame && inputs.all_set(pending.begin()->first, boards) &&
               inputs.wrong_from() > pending.begin()->first) {
            send(net, index, pending.begin()->first, pending.begin()->second);
            pending.erase(pending.begin());
        }
        // (a frame whose inputs the table has let go can never be settled: not sent. Kept, it held every later one
        // back for good: a machine out of step was never found so, its check silent to the end (net-cases g38e,
        // 2026-12-13))
        while (!pending.empty() && inputs.let_go(pending.begin()->first, boards)) {
            std::printf("hash check: board %zu, frame %llu never settled before its inputs were let go: not sent\n", index,
                        static_cast<unsigned long long>(pending.begin()->first));
            pending.erase(pending.begin());
        }
    }

private:
    void send(NetPlay& net, std::size_t index, uint64_t frame, uint64_t h) {
        net.hash(frame, index, h);
        if (settled) settled(frame, index, h);
    }
};

// The inputs a board's next frame runs on, at the end of `frame`: with rollback and guesses allowed, the ones in or a
// guess (a heard player's `ahead` frames past the last in at most, a quiet one's `quiet_ahead`); else waited for. The
// frames that may run again keep theirs (`keep` back). Nothing: the table closed (the game ends).
struct Read {
    bool guess = false;       // (rollback, past its first frame, and no switch of one board's around this frame)
    uint64_t ahead = 0;       // (rollback's guess window for a player heard from)
    uint64_t quiet_ahead = 0; // (and for one gone quiet: rollback::quiet_ahead of its history)
    uint64_t keep = 0;        // (the frames kept in the table behind this one)
};

inline std::optional<InputTable::Inputs> read_inputs(InputTable& table, std::size_t index, uint64_t frame, const Read& r) {
    bool guessed = false;
    const auto got = r.guess ? table.guess(index, frame, r.ahead, guessed, r.quiet_ahead) : table.wait(index, frame);
    if (got && frame > r.keep) table.forget_before(index, frame - r.keep);
    return got;
}

// This board's backup on every other machine now and then, for one board a PC's (any of them may run this board on
// side runs): the pages changed since the last, or whole to a machine with none of it (`bases`: the seats sent one);
// packed and sent off this thread (tools::backup). Due at the end of `frame` (rollback: a settled frame's), taken at
// the snapshot point (backup_now; a shadow's request too: the backups first).
inline bool backup_due(NetPlay& net, const backup::Maker& backups, const InputTable& inputs, bool rollback, std::size_t boards,
                       std::size_t own, uint64_t frame) {
    // (tests, BACKUP_LOG=1: backups held up three times their spacing, each condition, every 300 frames)
    if (static const bool log = std::getenv("BACKUP_LOG") != nullptr;
        log && frame >= backups.frame() + 3 * backup::kEvery && frame % 300 == 0) {
        for (std::size_t s = 0; s < boards; ++s)
            if (!inputs.all_set(frame, s + 1, own)) { // (the first board whose inputs of that frame aren't in)
                std::printf("backup held up at frame %llu: board %zu's inputs not in\n", static_cast<unsigned long long>(frame), s);
                break;
            }
        std::printf("backup held up at frame %llu (the last at %llu): seated %d, from its seat %d, own base %d, every input in %d, "
                    "none wrong %d (wrong from %llu)\n",
                    static_cast<unsigned long long>(frame), static_cast<unsigned long long>(backups.frame()), net.session().seated(),
                    frame >= net.session().seat_from(), net.own_base != NetPlay::OwnBase::waiting, inputs.all_set(frame, boards, own),
                    inputs.wrong_from() > frame, static_cast<unsigned long long>(inputs.wrong_from()));
    }
    // (a backup kept for a state asked for before its frame was final (Maker::keep): that one first, the backups in order)
    return !backups.has_kept() &&
           frame >= backups.frame() + backup::kEvery && net.session().seated() && // (a machine still joining sends none)
           frame >= net.session().seat_from() && net.own_base != NetPlay::OwnBase::waiting && // (nor before its seat's first, JoinBases)
           // (rollback: a settled frame, every other board's inputs of it in, none guessed wrong. This machine's own (`own`)
           // not waited for: never guessed, and at input delay 0 set only after this, at the frame's end, for the next: a
           // machine at delay 0 never sent a backup again, and a spectator on one board ran the host's board 3,300 frames on
           // from its last, 9 s standing still, net-cases g16o, 2026-11-29)
           (!rollback || (inputs.all_set(frame, boards, own) && inputs.wrong_from() > frame));
}

struct BackupSent {
    bool taken = false;                 // (false: taken already this frame)
    std::size_t changes = 0, whole = 0; // (the sizes sent, unpacked)
};

// `must`: the seats this frame's backup is the answer to (board_by_backup: they asked for this board's state), sent it
// even with their last still on its way. Held from them, the answer named a backup they never had: "backup of frame N
// not here", their shadow not loaded, the whole room standing still (four one-board machines asking each other at a
// coin, at neighbouring frames: Z:\Emu\tmp\ob-net.ps1 four-one, 78 s, 3 of 3; open since 2026-11-11). The order on
// the way is the session's, so it goes after the last all the same.
inline BackupSent backup_now(NetPlay& net, backup::Maker& backups, std::set<uint8_t>& bases, std::size_t boards, std::size_t index,
                             m3::LinkRing* ring, uint64_t at, const std::function<void(m3::State&)>& walk,
                             const std::vector<uint8_t>& must = {}, bool kept = false) {
    BackupSent sent;
    if (kept) { // (from the copy kept of that frame (Maker::keep), now final: its packets' counts as then, its cut abandoned then)
        for (const uint8_t s : net.take_whole_wanted()) bases.erase(s), net.forget_seat_taken(s);
        if (!backups.take_kept(at, walk)) return sent;
    } else if (backups.frame() == at) { // (taken already: the backups' turn this frame; one held then from a seat that asks
        // now sent it, all the changes it hasn't had)
        for (const uint8_t s : must)
            if (backups.owes(s)) net.send_backup(at, backups.changes_for(s), {s});
        return sent;
    }
    if (!kept) {
        for (const uint8_t s : net.take_whole_wanted()) bases.erase(s), net.forget_seat_taken(s); // (its copy not made: the whole)
        backups.take(at, walk, ring ? ring->taken(index) : 0, ring ? ring->sent(index) : 0);
        if (ring) ring->abandon_cut(index); // (one board's state alone: no cut under way)
    }
    sent.taken = true;
    if (static const bool sizes = std::getenv("BACKUP_SIZES") != nullptr; sizes)
        std::printf("backup of frame %llu%s:%s\n", static_cast<unsigned long long>(at), must.empty() ? "" : " (asked for)", backups.sizes().c_str());
    std::vector<uint8_t> to_changes, to_whole;
    std::vector<uint8_t> to = net.session().backup_watchers(); // (spectators on one board too)
    // (an open seat: none, and no base kept for it. Counted as sent one, a player who took it and caught up between two
    // backups (never "joining" at one) had changes only, "not from one here", and asked for the whole board; a board
    // request answered as "my backup" then waited behind those 6 MB, the room standing 10 s, 2026-11-23, issue22.ps1
    // -OthersOne -JoinerOne -NoHistory, the early players' boards at frame 102,040)
    const auto seats = net.session().seats();
    for (uint8_t s = 0; s < boards; ++s) // (a player still joining: none yet, Session::joining)
        if (s == index) continue;
        else if (net.session().joining(s) || (s < seats.size() && seats[s].state == ::net::Session::SeatView::State::open))
            bases.erase(s); // (whole once seated)
        else to.push_back(s);
    std::vector<uint8_t> owed; // (held back before: all the changes since the last it was sent, each its own)
    for (const uint8_t s : to) {
        if (!backups.changes_possible() || !bases.count(s)) {
            // (a player who took its seat in a game in progress at frame S: its copy of this board is its own, run
            // whole there (JoinBases), so not the whole board (~6 MB from each machine on its line at once, its inputs
            // behind them: 11.5 s, 2026-11-23): nothing before S, then every page written since this board's last backup
            // at or before S. None that old kept: whole as before; its machine asks for the whole if its copy wasn't made)
            if (s < boards && backups.changes_possible())
                if (const auto from = net.seat_taken_at(s)) {
                    if (at < *from) continue; // (not yet)
                    if (auto changes = backups.changes_since(*from)) {
                        sent.changes += changes->size();
                        net.send_backup(at, std::move(*changes), {s});
                        backups.forget(s), bases.insert(s);
                        continue;
                    }
                }
            backups.forget(s), to_whole.push_back(s), bases.insert(s);
            continue;
        }
        // (its last still on its way: none this time, the pages kept for its next; issue 30, a far player's line
        // at its slowest took a backup in more than the 2 s between them, and the rest to it waited behind them)
        if (!net.backup_through(s) && std::find(must.begin(), must.end(), s) == must.end()) backups.hold(s);
        else (backups.owes(s) ? owed : to_changes).push_back(s);
    }
    for (const uint8_t s : owed) {
        std::vector<uint8_t> raw = backups.changes_for(s);
        sent.changes = std::max(sent.changes, raw.size());
        net.send_backup(at, std::move(raw), {s});
    }
    if (!to_changes.empty()) {
        std::vector<uint8_t> raw = backups.changes();
        sent.changes = raw.size();
        net.send_backup(at, std::move(raw), std::move(to_changes));
    }
    if (!to_whole.empty()) {
        std::vector<uint8_t> raw = backups.whole();
        sent.whole = raw.size();
        net.send_backup(at, std::move(raw), std::move(to_whole));
    }
    return sent;
}

// One board a PC: the seats whose shadow of this board wants its state at the end of `frame`; leaving (`parting`, its
// frame): every other one. One state for all of them, taken at the snapshot point (board_state_now).
inline std::vector<uint8_t> board_requests(NetPlay& net, std::size_t boards, std::size_t index, uint64_t frame, bool parting) {
    std::vector<uint8_t> seats = net.take_board_requests(frame, boards);
    for (const auto& [seat, at] : net.take_late_requests()) { // (too late: told at once, it asks again for a later frame)
        std::printf("net: seat %u asked for this board's state at frame %llu, gone by here (frame %llu): told so\n", seat + 1u,
                    static_cast<unsigned long long>(at), static_cast<unsigned long long>(frame));
        net.session().send_board(seat, at, net.late_answer());
    }
    if (parting) {
        // (every other seat with a player, playing or still joining: an empty or a gone one has nobody to send to
        // (Session::send_board drops it), and its whole state was packed for it anyway, 235 ms on this thread at the
        // leave, 2026-12-02. Not one that runs every board: it runs ours whole already and never reads a state of it
        // (only one board's shadows do, Settings::wait_board); a slow upload sent each 5 MB it threw away while the room
        // waited for that PC's buttons behind them (net-cases g37, 2026-12-05). One whose mode isn't known yet: sent.)
        using State = ::net::Session::SeatView::State;
        using Boards = ::net::Session::Status::Boards;
        const auto views = net.session().seats();
        for (uint8_t s = 0; s < boards; ++s)
            if (s != index && std::find(seats.begin(), seats.end(), s) == seats.end() && s < views.size() &&
                (views[s].state == State::playing || views[s].state == State::joining) && views[s].status.boards != Boards::every)
                seats.push_back(s);
    }
    return seats;
}

// At the snapshot point: may those seats have this board's state of `frame` now? With rollback only a frame that won't
// be run again: every input it ran on in (those up to the frame before: a frame's are set at its end, for the next; the
// machine that asked sets its own of this frame only once its shadow is loaded), none wrong. One guessed wrong: asked
// again and taken when the frame is run again, from the next meeting. Nor while a shadow here waits for a state of a
// frame before it, come late (`game`, one board here): every board goes back there, this frame run again with that
// cabinet whole. Leaving: always. Never waited for here (the game's thread).
// (now: taken now; again: those seats told to ask again (a wrong guess: the frame runs again); later: none known wrong,
// but some of its inputs not in yet, or packets of a cabinet spoken for here not final yet (tools::NodeCheck,
// docs/slow-players.md step 5; never final at the frame's own end, its final packets come a trip later): taken now and
// answered once it settles (later_state, answer_later; taken again if it's run again). Asked again each time, every
// request stood unanswered while a cabinet was spoken for: "no state of it came", 2026-11-27)
enum class StateNow { now, again, later };
// (`backups`: this board's; a frame of it kept for an earlier request still waiting (backup::Maker::keep): this one waits
// too, so the backups go in frame order. Answered at once, a later frame's backup moved the backups past the kept one,
// whose backup then couldn't be made: "no state of it came", net-cases g29o, 2026-11-30)
inline StateNow board_state_when(NetPlay& net, InputTable& inputs, bool rollback, std::size_t boards, std::size_t index, uint64_t frame,
                                 const std::vector<uint8_t>& seats, bool parting, const one_board::Game* game,
                                 const backup::Maker* backups = nullptr) {
    if (rollback && !parting && frame) {
        if (backups && backups->has_kept()) return StateNow::later;
        if (inputs.wrong_from() < frame || (game && game->late_before(frame))) {
            for (const uint8_t seat : seats) net.board_request_again(seat, frame);
            return StateNow::again;
        }
        // (inputs not all in yet, none known wrong: taken now, sent once that frame settles (later_state, answer_later),
        // taken again should it be run again. Was waited for here, the game's thread standing until every machine's inputs
        // of it had come: a slow player's 0.64 s, the whole room held, net-cases g18o, 2026-11-29)
        if (!inputs.all_set(frame - 1, boards, index) || inputs.packets_unconfirmed_through(frame)) return StateNow::later;
    }
    return StateNow::now;
}
inline bool board_state_now(NetPlay& net, InputTable& inputs, bool rollback, std::size_t boards, std::size_t index, uint64_t frame,
                            const std::vector<uint8_t>& seats, bool parting, const one_board::Game* game) {
    return board_state_when(net, inputs, rollback, boards, index, frame, seats, parting, game) == StateNow::now;
}

// A state asked for, its frame not final yet (StateNow::later): this board's state taken now, at that frame's end, as
// board_whole takes it (its walk, its packet counts), kept; taken again each time that frame is run again (rollback:
// later_state_again); sent once the frame settles (answer_later). (Rollback's own copy of the frame isn't a board's state:
// one board's rollback walk puts the made cabinets' network boards before it: loaded as one, "not this board's buffers",
// net-cases g15o, 2026-11-27)
// `backups` (one board's own, those seats getting its backups): those seats answered as by board_by_backup once the
// frame is final, its backup made then from the board as copied now (backup::Maker::keep): the pages changed since the
// last backup, not the whole board (5-6 MB packed for each asker: net-cases g23o, 2026-11-30); the rest the whole state.
inline std::pair<std::vector<uint8_t>, std::vector<uint8_t>> backup_or_whole(NetPlay& net, const std::vector<uint8_t>& seats);
inline void later_state(NetPlay& net, uint64_t frame, const std::vector<uint8_t>& seats, m3::LinkRing* ring, std::size_t index,
                        const std::function<void(m3::State&)>& walk, const char* tag, backup::Maker* backups = nullptr) {
    NetPlay::LaterState& l = net.later_states[frame];
    const auto add = [](std::vector<uint8_t>& to, const std::vector<uint8_t>& from) {
        for (const uint8_t s : from)
            if (std::find(to.begin(), to.end(), s) == to.end()) to.push_back(s);
    };
    if (backups) {
        const auto [by_backup, whole] = backup_or_whole(net, seats);
        add(l.backup_seats, by_backup), add(l.seats, whole);
    } else {
        add(l.seats, seats);
    }
    const uint64_t taken = ring ? ring->taken(index) : 0, sent = ring ? ring->sent(index) : 0;
    if (!l.seats.empty()) {
        m3::State st;
        walk(st);
        l.state = std::move(st.data());
    }
    l.taken = taken, l.sent = sent;
    if (backups && !l.backup_seats.empty()) backups->keep(frame, walk, taken, sent);
    if (ring) ring->abandon_cut(index); // (one board's state alone: no cut under way)
    std::printf("%s: this board's state at frame %llu: sent once that frame is final here (%zu seat(s) by its backup, %zu whole)\n", tag,
                static_cast<unsigned long long>(frame), l.backup_seats.size(), l.seats.size());
}
// (each frame, at its snapshot point: a frame whose state is kept for later, run again (rollback): its state taken anew)
inline bool later_state_again(const NetPlay& net, uint64_t frame) { return net.later_states.count(frame) != 0; }
// At each frame's end on this board's thread: the states kept (later_state) whose frames have settled, sent; one waiting
// kLaterGiveUp frames: those seats told to ask again.
inline constexpr uint64_t kLaterGiveUp = 900;
// (`by_backup`: this board's backup of a kept frame (backup_now from the copy kept, Maker::keep) taken and sent; false: none
// could be (one taken at or after it since): those seats told to ask again)
inline void answer_later(NetPlay& net, rollback::Linked* rb, uint64_t now, const char* tag, backup::Maker* backups = nullptr,
                         const std::function<bool(uint64_t, const std::vector<uint8_t>&)>& by_backup = {}) {
    for (auto it = net.later_states.begin(); it != net.later_states.end();) {
        const uint64_t frame = it->first;
        NetPlay::LaterState& l = it->second;
        if (frame >= now) { // (its frame being run (again): not before it ends)
            ++it;
            continue;
        }
        const bool settled = rb && rb->settled(frame);
        if (!settled && now < frame + kLaterGiveUp) {
            ++it;
            continue;
        }
        if (!settled) {
            std::printf("%s: this board's state at frame %llu: not final in time: asked again\n", tag, static_cast<unsigned long long>(frame));
            for (const uint8_t seat : l.seats) net.board_request_again(seat, frame);
            for (const uint8_t seat : l.backup_seats) net.board_request_again(seat, frame);
            if (backups) backups->drop_kept(frame);
            it = net.later_states.erase(it);
            continue;
        }
        if (!l.backup_seats.empty()) {
            if (by_backup && by_backup(frame, l.backup_seats)) {
                std::printf("%s: this board's state at frame %llu to %zu seat(s), now final (at frame %llu): its backup\n", tag,
                            static_cast<unsigned long long>(frame), l.backup_seats.size(), static_cast<unsigned long long>(now));
                net.send_board_after_backups(frame, one_board::pack_remote(0, 0, {}), l.backup_seats);
            } else {
                std::printf("%s: this board's state at frame %llu: no backup of it could be made: asked again\n", tag,
                            static_cast<unsigned long long>(frame));
                for (const uint8_t seat : l.backup_seats) net.board_request_again(seat, frame);
                if (backups) backups->drop_kept(frame);
            }
        }
        const std::vector<uint8_t> packed = l.seats.empty() ? std::vector<uint8_t>{} : one_board::pack_remote(l.taken, l.sent, ::net::compress(l.state));
        for (const uint8_t seat : l.seats) {
            std::printf("%s: this board's state at frame %llu to seat %u, now final (at frame %llu; %zu KB packed)\n", tag,
                        static_cast<unsigned long long>(frame), seat + 1u, static_cast<unsigned long long>(now), packed.size() / 1024);
            net.session().send_board(seat, frame, packed);
        }
        it = net.later_states.erase(it);
    }
}

// Then: as its backup of this frame (backup_now first: the pages written since the last one, sent to every machine off
// this thread), "my backup" to those who asked ...
inline void board_by_backup(NetPlay& net, uint64_t frame, const std::vector<uint8_t>& seats, const char* tag) {
    std::printf("%s: this board's state at frame %llu to %zu seat(s): its backup\n", tag, static_cast<unsigned long long>(frame),
                seats.size());
    net.send_board_after_backups(frame, one_board::pack_remote(0, 0, {}), seats);
}

// The seats asking for this board's state, split as backup_now sends: those that get its backups (answered "my
// backup of that frame") and those that don't, a seat still joining or one stepped aside (step 7) or an open one
// (answered with the whole state). Answered "my backup" too, a machine stepped aside waited for good: the answer queued
// behind a backup never sent to a joiner (2026-11-26, the owner's windows: the host left, a one-board PC stepped
// aside, its shadow of the new host's board stood 78 s).
inline std::pair<std::vector<uint8_t>, std::vector<uint8_t>> backup_or_whole(NetPlay& net, const std::vector<uint8_t>& seats) {
    std::vector<uint8_t> by_backup, whole;
    const auto views = net.session().seats();
    for (const uint8_t s : seats) {
        const bool open = s < views.size() && views[s].state == ::net::Session::SeatView::State::open;
        // (and one that asked for it whole: no copy of this board there to put the backup on, Session::want_board)
        const bool asked_whole = net.take_whole_asked(s);
        (net.session().joining(s) || open || asked_whole ? whole : by_backup).push_back(s);
    }
    return {by_backup, whole};
}

// Whether this board's state goes as its backup to the seats that get its backups (backup_or_whole), the whole to the rest;
// else the whole to all. A leaving player too (since 2026-12-02): its whole board (5 MB packed) came ~0.4 s after its last
// frame; every machine on one board had run on and went back ~24 frames to it, sending no inputs meanwhile: the room (and a
// spectator) stood 0.5 s at each leave (net-cases g16o). Its backup (the pages changed since the last, ~0.7 MB) as any
// shadow's. Not a player stepping aside (it stays: its seat taken again later, as before), and not while a backup is kept
// for an earlier request (backup::Maker::keep: the backups in frame order; whole then, as before).
inline bool state_by_backup(bool real_netboard, bool parting, bool aside, const backup::Maker& backups) {
    if (!real_netboard) return false;
    if (!parting) return true;
    return !aside && !backups.has_kept();
}

// ... or (no backups) the whole state, sent at once.
inline void board_whole(NetPlay& net, m3::LinkRing* ring, std::size_t index, uint64_t frame, const std::vector<uint8_t>& seats,
                        const std::function<void(m3::State&)>& walk, const char* tag) {
    const auto t0 = std::chrono::steady_clock::now();
    m3::State s;
    walk(s);
    const uint64_t taken = ring ? ring->taken(index) : 0, sent = ring ? ring->sent(index) : 0;
    if (ring) ring->abandon_cut(index); // (one board's state alone: no cut under way)
    const auto t1 = std::chrono::steady_clock::now();
    const std::vector<uint8_t> packed = one_board::pack_remote(taken, sent, ::net::compress(s.data()));
    const auto t2 = std::chrono::steady_clock::now();
    for (const uint8_t seat : seats) {
        std::printf("%s: this board's state at frame %llu to seat %u (%zu KB packed, %zu KB; saved in %.1f ms, compressed in "
                    "%.1f ms)\n",
                    tag, static_cast<unsigned long long>(frame), seat + 1u, packed.size() / 1024, s.data().size() / 1024,
                    std::chrono::duration<double, std::milli>(t1 - t0).count(),
                    std::chrono::duration<double, std::milli>(t2 - t1).count());
        net.session().send_board(seat, frame, packed);
    }
}

// One board here (from the hand-over): players leaving after a frame (their boards' states to come), players gone,
// seats taken. `late` (gamerun's test NET_PARTINGS_LATE): each parting taken only once its frame has passed, as one held
// up on the way.
// A player joining a game in progress, its seat from frame S (the authority chooses a multiple of 32: rollback keeps those
// frames, rollback::kAlways): every machine's copy of a board made as that board was at exactly S, not sent whole (~6 MB
// from each machine on a line at once, the inputs behind them: 11.5 s, 2026-11-23). Both ways: the joiner's copies of the
// other players' boards (their machines send every page written since their last backup at or before S: backup_now,
// Maker::changes_since) and every other machine's copy of the joiner's board (the joiner's first backup is taken at S
// itself, sent to none; its next are changes from it). A copy is made at the end of S if S is final there (every input of
// it in, no guess wrong at or before it, not being run again: delay-based play always); else read out of rollback's kept
// frame S once S is final, on that board's own thread (rollback::Linked::state_at, the same walk as the backups'), with
// its ring counts as noted there. The joiner's own first backup at the end of S, after waiting there for every input of
// S (the others, ahead of it, have sent them): taken then, or as S is run again after a wrong guess. Not had (the board not
// run whole here at S, no rollback and S gone by when it was heard of, out of rollback's window): given up 300 frames
// after S, its whole asked for (Session::want_backup) or sent, as before.
// (Replaced 2026-11-23: copies at the first frame each machine had settled after S, which differ between machines: a
// joiner's base after another's copy, its changes refused; and a joiner's frames settle last: given up on, 6 MB sent)
struct JoinBases {
    static constexpr uint64_t kEvery = 32;   // (ring counts noted at these frames: a seat's frame is one)
    static constexpr uint64_t kGiveUp = 300; // (frames after S: past rollback's window, rollback::kWindow)

    // Whether `frame`, run now (its end here, its first run or again after a wrong guess), is final: every input of it in,
    // none guessed wrong at or before it. (Not rollback::Linked::settled: that asks of a frame run before, and while going
    // back calls the frames run again not final till the catch-up ends, a run of S again with the right inputs among them)
    static bool final_now(const rollback::Linked* rb, InputTable& inputs, std::size_t boards, uint64_t frame) {
        return !rb || (inputs.all_set(frame, boards) && inputs.wrong_from() > frame);
    }
    static backup::Copy copy_of(uint64_t frame, uint64_t taken, uint64_t sent, std::vector<std::vector<uint8_t>> regions,
                                std::vector<uint8_t> small) {
        backup::Copy copy;
        copy.frame = frame, copy.taken = taken, copy.sent = sent;
        copy.regions = std::move(regions), copy.small = std::move(small);
        return copy;
    }

    // This machine's own board's frame end (its thread): the copies expected, those not had given up on, its own first
    // backup (`backups`, `bases`: backup_now's).
    static void own_frame_end(NetPlay& net, std::size_t boards, std::size_t local, uint64_t frame, InputTable& inputs,
                              const rollback::Linked* rb, backup::Maker& backups, std::set<uint8_t>& bases, recomp::Context& c,
                              m3::LinkRing* ring, std::function<void(m3::State&)> walk) {
        auto& keeper = net.keeper();
        if (keeper.expecting(local)) keeper.expect_base(local, ~0ull); // (our own board: no copy of it here)
        { // (the node check: which seats are open or still joining, now)
            const auto seats = net.session().seats();
            std::vector<bool> joining(seats.size());
            for (std::size_t s = 0; s < seats.size(); ++s)
                joining[s] = seats[s].state == ::net::Session::SeatView::State::open ||
                             seats[s].state == ::net::Session::SeatView::State::joining ||
                             (s == local && !net.session().seated()); // (ours: still catching up)
            net.node_check().seats_joining(std::move(joining));
        }
        const uint64_t from = net.session().seat_from();
        // (joined in progress: our seat's frame known; or changed since while this join's bases are still to be made (our
        // first backup still waiting: moved, or called off and taken again). Not a player back from stepping aside after a
        // join done: its copies go on from the backups, as before)
        const bool first = net.join_bases_unset(), unfinished = net.own_base == NetPlay::OwnBase::waiting;
        if (from && (first || unfinished) && net.join_bases_for(from)) {
            const auto seats = net.session().seats();
            for (std::size_t s = 0; !net.own_base_only && s < boards && s < seats.size(); ++s)
                if (s != local && seats[s].state == ::net::Session::SeatView::State::playing) keeper.expect_base(s, from);
            net.own_base = frame < from ? NetPlay::OwnBase::waiting : NetPlay::OwnBase::whole;
            if (frame >= from)
                std::printf("net: our seat's frame %llu heard of at frame %llu: our first backup whole, as before\n",
                            static_cast<unsigned long long>(from), static_cast<unsigned long long>(frame));
        } else if (from && net.join_bases_for(from) && frame < from) {
            // (back from stepping aside, our seat's new frame ahead: every other machine makes its copy of our board there,
            // as at a join, so our next backup is that frame's, sent to none. Only our own: our copies of the others go on.
            // Our backups start over once a state has been loaded (too far behind to run there), so the first one went whole
            // to every player: 5-6 MB each, none of it needed; on a 1 MB/s line the board asked for 14 s later still waited
            // behind it, the room standing 6-9 s, net-cases g37o -Players 4, 2026-12-14)
            static const bool old = std::getenv("ASIDE_WHOLE_OLD") != nullptr; // (tests: whole, as before)
            if (!old) net.own_base_only = true, net.own_base = NetPlay::OwnBase::waiting;
        }
        // (our first backup at S, as the others' copies of our board: taken at the end of S if S is final when run, else
        // read out of rollback once it is (S a multiple of kEvery: kept). Not waited for: waiting there for every input
        // of S held the joiner's first frames of play ~220 ms, 2026-11-24's internet tests)
        const auto own_taken = [&net, &backups, &bases, boards, local]() {
            const auto seats = net.session().seats();
            // (a machine sent backups before that makes no copy now (a spectator): the changes it hasn't had next, or the whole)
            for (auto s = bases.begin(); s != bases.end();)
                if (*s < boards && *s < seats.size() && seats[*s].state == ::net::Session::SeatView::State::playing) ++s;
                else if (backups.changes_possible()) backups.hold(*s), ++s;
                else s = bases.erase(s);
            for (uint8_t s = 0; s < boards && s < seats.size(); ++s)
                if (s != local && seats[s].state == ::net::Session::SeatView::State::playing) bases.insert(s);
            net.own_base = NetPlay::OwnBase::taken, net.own_base_only = false;
        };
        if (frame % kEvery == 0) // (our counts, as each other board's: for a copy read out of rollback)
            c.request_snapshot([&net, local, frame, ring](uint32_t) {
                net.note_counts(static_cast<uint8_t>(local), frame, ring ? ring->taken(local) : 0, ring ? ring->sent(local) : 0);
            });
        if (from && frame == from && net.own_base == NetPlay::OwnBase::waiting && final_now(rb, inputs, boards, frame))
            c.request_snapshot([&backups, from, local, ring, walk, own_taken](uint32_t) {
                backups.take(from, walk, ring ? ring->taken(local) : 0, ring ? ring->sent(local) : 0);
                if (ring) ring->abandon_cut(local); // (one board's state alone: no cut under way)
                own_taken();
                std::printf("net: our first backup at our seat's frame %llu, sent to none: each machine makes its own copy\n",
                            static_cast<unsigned long long>(from));
            });
        else if (from && frame > from && net.own_base == NetPlay::OwnBase::waiting && rb && rb->settled(from)) {
            std::vector<std::vector<uint8_t>> regions;
            std::vector<uint8_t> small;
            const auto counts = net.counts_at(static_cast<uint8_t>(local), from);
            if (counts && rb->state_at(local, from, regions, small)) {
                c.request_snapshot([&backups, from, frame, walk, own_taken, counts, regions = std::move(regions),
                                    small = std::move(small)](uint32_t) mutable {
                    if (!backups.adopt(from, walk, std::move(regions), std::move(small), counts->first, counts->second)) return;
                    own_taken();
                    std::printf("net: our first backup at our seat's frame %llu, from rollback's at frame %llu, sent to none: each "
                                "machine makes its own copy\n",
                                static_cast<unsigned long long>(from), static_cast<unsigned long long>(frame));
                });
            } else {
                std::printf("net: our seat's frame %llu not kept here (%s): our first backup whole, as before\n",
                            static_cast<unsigned long long>(from), counts ? "rollback's frames" : "its counts");
                net.own_base = NetPlay::OwnBase::whole;
            }
        }
        if (from && frame > from + kGiveUp && net.own_base == NetPlay::OwnBase::waiting) net.own_base = NetPlay::OwnBase::whole;
        for (const auto& [s, at] : keeper.expected())
            if (frame > at + kGiveUp) {
                std::printf("net: board %zu: no copy of it made here at frame %llu: its whole asked for\n", s,
                            static_cast<unsigned long long>(at));
                net.base_missed(static_cast<uint8_t>(s));
            }
    }

    // Each other board's frame end (its thread): its ring counts noted every kEvery frames; its copy, expected from frame
    // S, made at the end of S if final there, else read out of rollback once S is final.
    static void board_frame_end(NetPlay& net, std::size_t index, std::size_t local, uint64_t frame, InputTable& inputs,
                                const rollback::Linked* rb, std::size_t boards, recomp::Context& c, m3::LinkRing* ring,
                                std::function<void(m3::State&)> walk) {
        if (index == local) return;
        const auto from = net.keeper().expecting(index);
        const bool at_from = from && frame == *from && final_now(rb, inputs, boards, frame);
        if (frame % kEvery == 0 || at_from)
            c.request_snapshot([&net, index, frame, ring, at_from, walk = std::move(walk)](uint32_t) {
                const uint64_t taken = ring ? ring->taken(index) : 0, sent = ring ? ring->sent(index) : 0;
                net.note_counts(static_cast<uint8_t>(index), frame, taken, sent);
                if (!at_from || net.keeper().expecting(index) != frame) return;
                m3::Snapshots snaps{0};
                snaps.compare_only(true); // (as Maker: no write record of the OS taken from rollback)
                snaps.save(frame, walk);
                std::vector<std::vector<uint8_t>> regions;
                for (std::size_t r = 0; r < snaps.regions(); ++r) regions.push_back(snaps.region(r));
                net.keeper().set_base(index, copy_of(frame, taken, sent, std::move(regions), snaps.small()));
                std::printf("net: board %zu: its copy made here at frame %llu (its machine sends changes, not the whole)\n", index,
                            static_cast<unsigned long long>(frame));
            });
        else if (from && frame > *from && rb && rb->settled(*from)) { // (S final now: read out of rollback)
            std::vector<std::vector<uint8_t>> regions;
            std::vector<uint8_t> small;
            const auto counts = net.counts_at(static_cast<uint8_t>(index), *from);
            if (counts && rb->state_at(index, *from, regions, small)) {
                net.keeper().set_base(index, copy_of(*from, counts->first, counts->second, std::move(regions), std::move(small)));
                std::printf("net: board %zu: its copy made here at frame %llu from rollback's, at frame %llu (its machine sends "
                            "changes, not the whole)\n",
                            index, static_cast<unsigned long long>(*from), static_cast<unsigned long long>(frame));
            } else {
                std::printf("net: board %zu: frame %llu not kept here (%s): its whole asked for\n", index,
                            static_cast<unsigned long long>(*from), counts ? "rollback's frames" : "its counts");
                net.base_missed(static_cast<uint8_t>(index));
            }
        }
    }
};

struct SeatNews {
    std::vector<std::pair<uint8_t, uint64_t>> held; // (late: the partings not taken yet)

    void frame_end(NetPlay& net, one_board::Game& game, uint64_t frame, bool late = false) {
        for (const auto& p : net.take_partings()) held.push_back(p);
        for (auto it = held.begin(); it != held.end();)
            if (!late || frame > it->second) {
                game.parting(it->first, it->second);
                it = held.erase(it);
            } else {
                ++it;
            }
        for (const auto& [seat, from] : net.take_gone()) game.seat_gone(seat, from);
        for (const uint8_t seat : net.take_taken()) game.seat_taken(seat);
    }
};

// Every board's state for a player joining or a spectator (or a machine out of step), at the end of a frame every board
// is yet to finish: `capture_frame` (the linked boards'; 0: none under way). With rollback, a frame whose inputs are all
// in already, so taking it waits for none (the host's game held 0.1-0.15 s for a far player's at each join); until then
// (`armed`) the game a little slower (pace), the far players' inputs coming up (a player gone quiet: until its drop sets
// them). One board here (`alone`, from the hand-over): every other board runs whole first (a shadow from its
// machine's real board, asked for: Game::want_whole), then saved; a board whose player went without a parting can't be.
struct Capture {
    std::atomic<bool>& armed; // (read by the pacing too)
    std::chrono::steady_clock::time_point& armed_at;
    bool& state_pending;  // (asked for: once every board runs whole here)
    uint64_t& whole_until; // (and kept whole until then)

    // True: every board came whole here (one board) and their state is to be taken.
    bool frame_end(NetPlay& net, bool rollback, std::size_t index, uint64_t frame, std::atomic<uint64_t>& capture_frame,
                   one_board::Game* alone, const char* tag) {
        const auto capture_at = [&](uint64_t at) {
            if (!rollback) {
                capture_frame = at;
            } else if (!armed) {
                armed = true;
                armed_at = std::chrono::steady_clock::now();
            }
        };
        // (every other player's inputs here past the frame to be taken (players only: the empty cabinets are filled
        // with ours, the authority's): taking it then waits for none)
        // (no giving up after a while: taken then, its frame's inputs were waited for all the same (capture_now), the
        // game's thread standing: a player vanished as another joined, 0.74 s until the drop, net-cases g6vo, 2026-11-29.
        // A player gone quiet is dropped in 3 s, its inputs then set (none): the joiner waits that long, the room doesn't)
        // (every player keeping up: its inputs here to the next frame, so the frame two on comes in the frame's time at
        // most. Past frame + 2 asked too much of a player in step with us (delay 0, no rollback: it never runs ahead of
        // our frames): an out-of-step window's state never taken, net-window-cases w4p, 2026-11-29. A player gone quiet
        // still never keeps up: not waited for)
        if (armed && capture_frame == 0 && players_inputs_past(net.session(), index, frame + 1)) {
            capture_frame = frame + 2;
            armed = false;
        }
        // (a joiner's state in chunks from several players, item 4: a helper takes every board's state at the host's frame,
        // if not past it already (then the host sends those chunks too); one board here: none to give)
        if (const uint64_t at = net.session().take_share_capture(); at && capture_frame == 0 && !armed && !alone && at > frame + 1)
            capture_frame = at;
        if (capture_frame == 0 && !armed && net.take_state_request()) {
            // (every board here, a player waiting and others running every board: taken a little ahead, at a frame they
            // take it too, each sending part of it (Session::share_capture: kShareAhead frames, time to hear of it))
            if (!alone && net.session().hosting()) {
                constexpr uint64_t kShareAhead = 45;
                if (!net.session().share_capture(frame + kShareAhead).empty()) {
                    capture_frame = frame + kShareAhead;
                    return false;
                }
            }
            // (every board whole here now: kept so until its state is taken. Not so, one was handed back to side runs before
            // the capture's frame (asked 0.9 s after the request), never saved its part there: the capture never done, no
            // state asked for after it taken, the next two joiners waiting for good, 2026-11-23, issue22.ps1 -OthersOne
            // -JoinerOne; and one being handed back isn't whole for long)
            if (!alone || (alone->all_whole() && !alone->handing_back())) {
                if (alone) alone->want_whole(true), whole_until = frame + 10;
                capture_at(frame + 2);
            } else if (alone->can_be_whole()) {
                std::printf("%s: every board's state asked for at frame %llu: every board whole here first\n", tag,
                            static_cast<unsigned long long>(frame));
                alone->want_whole(true);
                state_pending = true;
            } else {
                std::printf("%s: every board's state asked for at frame %llu: a board whose player went is had nowhere whole, "
                            "none sent\n",
                            tag, static_cast<unsigned long long>(frame));
            }
        }
        bool saved = false;
        if (alone && state_pending && capture_frame == 0 && alone->all_whole() && !alone->handing_back()) {
            capture_at(frame + 2);
            state_pending = false, whole_until = frame + 10;
            saved = true;
        }
        if (alone && whole_until && frame >= whole_until && capture_frame == 0 && !armed) // (once the state is taken)
            alone->want_whole(false), whole_until = 0;
        return saved;
    }
};

// Auto, the board mode by this PC's speed (the window's default; gamerun --net-auto-board, the same): each board's own
// work a frame, its running less its waits at the meetings (where it waits for another board, which may itself be
// waiting for a player's inputs: 2026-11-09, those waits were counted, 12-14 ms of a two-board host's 16-17 "running",
// and a fast PC went to one board by chance), the busiest board's over 300 frames: over 97% of a frame, this PC can't
// run every board at full speed: one board from the next meeting. Then, once the other cabinets are made by side runs,
// timed again: one board kept if it keeps up, or else if 5% faster than every board was; otherwise every board again
// for the rest of the game (a PC with cores to spare runs every board faster; one busy with something else, neither
// helps). Not while running
// free or catching up, nor in the first 600 frames (the boot's loads). Each board's thread calls wait() and
// frame_end() for its own; the shown board's decide().
class AutoBoard {
public:
    enum class Verdict { none, one_board, kept, every_board_again };
    static constexpr std::size_t kBoards = 4;
    static constexpr uint64_t kFrames = 300, kAfterBoot = 600;

    // A board's wait at a meeting, in its frame.
    void wait(std::size_t board, double ms) {
        if (board < kBoards) waits_[board] += ms;
    }
    // A board's frame done, `ran_ms` from the end of its last frame's waits for inputs to here.
    void frame_end(std::size_t board, double ran_ms) {
        if (board >= kBoards) return;
        const double work = std::max(0.0, ran_ms - waits_[board]);
        work_us_[board] += static_cast<uint64_t>(work * 1000);
        last_ms_[board] = work;
        waits_[board] = 0;
    }
    // A board's own work in its last frame (ms): SlowPlay's measure, the same as this one's.
    double last_work_ms(std::size_t board) const { return board < kBoards ? last_ms_[board].load() : 0.0; }
    double busiest_last_ms() const {
        double most = 0;
        for (const auto& ms : last_ms_) most = std::max(most, ms.load());
        return most;
    }
    // The shown board's frame end. `switched`: one board set up; `timed`: a frame to count (one board: the others on
    // side runs; every board: one board not asked for yet); `skip`: running free or catching up. `ms` (out): the
    // busiest board's work a frame, when a verdict is given.
    Verdict decide(uint64_t frame, bool switched, bool timed, bool skip, double& ms) {
        if (decided_) return Verdict::none;
        if (!started_) started_ = true, from_ = frame;
        if (!timed || skip || frame < from_ + kAfterBoot) {
            restart();
            return Verdict::none;
        }
        if (++frames_ < kFrames) return Verdict::none;
        uint64_t busiest = 0;
        for (std::size_t b = 0; b < kBoards; ++b) busiest = std::max(busiest, work_us_[b] - work_from_[b]);
        ms = static_cast<double>(busiest) / 1000 / kFrames;
        restart();
        const double budget = 1000.0 / recomp::FrameTiming::kRefreshHz;
        // (tests: SPIKEOUT_TEST_AUTO_MS=N, one board once frames take over N ms: a PC too slow, played)
        static const char* test_ms = std::getenv("SPIKEOUT_TEST_AUTO_MS");
        const double limit = test_ms ? std::atof(test_ms) : 0.97 * budget;
        if (!switched) {
            if (ms <= limit) return Verdict::none;
            every_ms_ = ms;
            return Verdict::one_board;
        }
        // (one board kept when it keeps up: every board didn't. Only when it doesn't either, the faster of the two:
        // every board's time was measured earlier, in another part of the game (attract or a light moment, one board
        // in play: 2026-11-09, one board sent back for being slower than every board's 1.4 ms of attract mode))
        decided_ = true;
        return ms <= limit || ms < 0.95 * every_ms_ ? Verdict::kept : Verdict::every_board_again;
    }
    double every_board_ms() const { return every_ms_; }
    // (Auto can still go to one board: not switched yet, nor decided for good: SlowPlay waits for that first)
    bool may_switch() const { return !decided_ && every_ms_ == 0; }
    // Step 3 of docs/slow-players.md: a joiner on every board whose catch-up (drawing nothing, `speed` the game's = 1)
    // was under CatchUp::kEveryBoardSpeed goes to one board at its seat, not after 900 frames of play too slow. Every
    // board's time a frame guessed from that speed (playing ~1.5x the work of catching up: kPlayCost), for the one-board
    // verdict. True: one board wanted now (said in the log).
    // (kPlayCost: docs/slow-players.md step 1, every board on the window's game thread: 12.3 ms of logic and the rest,
    // 5.1 ms drawing on the whole PC; 10.2 and 7.2 held to 2 cores: drawing adds 0.4-0.7 of the rest)
    static constexpr double kPlayCost = 1.5;
    bool slow_catch_up(double speed, double every_board_speed, const char* tag) {
        if (decided_ || every_ms_ > 0 || speed <= 0 || speed >= every_board_speed) return false;
        const double budget = 1000.0 / recomp::FrameTiming::kRefreshHz;
        every_ms_ = budget * kPlayCost / speed;
        std::printf("%s: caught up at %.2fx the game's speed here (under %.1fx): too slow to play every board (about %.1f ms "
                    "a frame); one board from now\n", tag, speed, every_board_speed, every_ms_);
        return true;
    }

private:
    void restart() {
        frames_ = 0;
        for (std::size_t b = 0; b < kBoards; ++b) work_from_[b] = work_us_[b];
    }
    std::array<double, kBoards> waits_{};                 // (each board's own thread's)
    std::array<std::atomic<uint64_t>, kBoards> work_us_{}; // (each board's own work so far, microseconds)
    std::array<uint64_t, kBoards> work_from_{};
    std::array<std::atomic<double>, kBoards> last_ms_{};
    uint64_t frames_ = 0, from_ = 0;
    double every_ms_ = 0;
    bool started_ = false, decided_ = false;
};
// A player in play too slow for the room (docs/slow-players.md, step 7), the last step after frame skip (the window's
// drawing, tools/frame_skip.hpp) and one board (Auto): over kSeconds (at least kFrames frames: a slow PC runs fewer), this PC's own time a frame (its run,
// waits for the others' inputs not counted: `ran_ms`, the shown board's, every board here in turns) over kSlow of a
// frame's time, and the room held meanwhile (the furthest other player's game, NetPlay::room_frame, moving under
// kHeld of the game's speed: they wait for us). Both: this machine steps aside (Session::step_aside) and watches until
// it keeps up, its seat kept. Not while Auto can still go to one board (`board_left`), nor in kSettle seconds after
// taking a seat (its own catch-up's measure said it keeps up then). The window and gamerun the same.
class SlowPlay {
public:
    static constexpr uint64_t kFrames = 60;    // (frames at least in a measure)
    static constexpr double kSeconds = 5;     // (a measure: by time, not 300 frames: at 0.4x those took 13 s, the room held all that time)
    static constexpr double kSlow = 1.05, kHeld = 0.95, kSettle = 20;

    // The shown board's frame end, playing (seated, not catching up, not a spectator; else `playing` false: started
    // afresh). True: step aside now (said in the log, with the numbers).
    // `room_sig`: the room as it is (Session::room_signature: the host, each seat's state): a measure the room changed
    // in is let go (a player leaving or dropped, a host change, a joiner taking a seat: the room pauses for those, and
    // this machine takes on boards, which isn't this PC being slow). Stepping aside wants kMeasures slow measures in a
    // row, and a measure with a frame over kSpike frames' time in it is let go too (a state loaded, a shadow set up).
    // (2026-11-26, the owner's windows: the host closed its window, the room paused 2.6 s for its drop, and one PC
    // stepped aside on that measure alone, then hung waiting as a watcher)
    bool frame_end(uint64_t frame, bool playing, double ran_ms, std::optional<uint64_t> room, bool board_left, uint64_t room_sig,
                   const char* tag) {
        const auto now = std::chrono::steady_clock::now();
        const double budget = 1000.0 / recomp::FrameTiming::kRefreshHz;
        if (!playing) {
            count_ = 0, slow_ = 0, seated_at_ = {};
            return false;
        }
        if (seated_at_ == std::chrono::steady_clock::time_point{}) seated_at_ = now;
        if (room_sig != sig_) sig_ = room_sig, count_ = 0, slow_ = 0, changed_at_ = now; // (the room changed: afresh)
        // (one-off work under way here (a gone player's board run on from its backup: 10 s at 0.3x the game's speed, a
        // false step aside, net-cases g20o, 2026-11-28): as a room change, the measures over it let go)
        if (one_off_.load() > 0) count_ = 0, slow_ = 0, changed_at_ = now;
        if (board_left || !room || std::chrono::duration<double>(now - seated_at_).count() < kSettle ||
            std::chrono::duration<double>(now - changed_at_).count() < kSeconds) {
            count_ = 0;
            return false;
        }
        if (count_ == 0) ran_ = 0, room_from_ = *room, at_ = now, spike_ = false;
        ran_ += ran_ms;
        spike_ = spike_ || ran_ms > kSpike * budget;
        if (++count_ < kFrames || std::chrono::duration<double>(now - at_).count() < kSeconds) return false;
        const double secs = std::chrono::duration<double>(now - at_).count();
        const double ms = ran_ / static_cast<double>(count_);
        const double room_speed = secs > 0 && *room > room_from_ ? static_cast<double>(*room - room_from_) / secs / recomp::FrameTiming::kRefreshHz : 0.0;
        count_ = 0;
        if (spike_) return false; // (not counted either way)
        if (ms <= kSlow * budget || room_speed >= kHeld) {
            slow_ = 0;
            return false;
        }
        if (++slow_ < kMeasures) return false;
        slow_ = 0;
        std::printf("%s: this PC takes %.1f ms a frame (a frame is %.1f) and the room ran at %.2fx the game's speed, %d measures of "
                    "%.1f s in a row, at frame %llu: too slow for the room, stepping aside\n",
                    tag, ms, budget, room_speed, kMeasures, secs, static_cast<unsigned long long>(frame));
        history::say("too slow for the room: %.1f ms a frame, the room at %.2fx: stepping aside", ms, room_speed);
        return true;
    }
    static constexpr int kMeasures = 2;
    static constexpr double kSpike = 10; // (frames' time)
    // One-off work under way (any thread): while one lives, no measure counts (frame_end).
    struct OneOff {
        OneOff() { ++one_off_; }
        ~OneOff() { --one_off_; }
        OneOff(const OneOff&) = delete;
        OneOff& operator=(const OneOff&) = delete;
    };

private:
    static inline std::atomic<int> one_off_{0};
    uint64_t count_ = 0, room_from_ = 0, sig_ = 0;
    int slow_ = 0;
    bool spike_ = false;
    double ran_ = 0;
    std::chrono::steady_clock::time_point at_{}, seated_at_{}, changed_at_{};
};

// The room timing plan (docs/room-timing.md, tools/room_timing.hpp), the window's and gamerun's the same, once a second
// in play (with the input delay on Auto):
// - this machine's rollback room: rollback's window (0 without rollback), in its status (Session::Status::room); each
//   other seat's jitter here (Status::jitter), measured all the time in play.
// - the authority: every kEvery seconds the room's plan from every playing seat's status (round trips, rooms, jitter), sent
//   (Session::send_plan) once a new one has come out the same twice and costs kBetter less than the one in use (or
//   that one no longer fits); the one in use sent again every kResend seconds (joiners, a new authority's room).
// - every machine: its input delay moved a frame a second toward the plan's (returned); its offset used by
//   NetPlay::lead and room_frame (time sync aims for it).
// No plan yet (the room's first seconds, a joiner's): -1, the starting delay stands (DelayTuner::base); the first plan, and a
// new one when the players change, sent at once.
class RoomPlanner {
public:
    static constexpr int kEvery = 2, kResend = 5, kReach = 2;
    static constexpr int kFloorStart = 1, kFloorMost = 3, kFloorLook = 5, kFloorCalm = 30;
    static constexpr double kStutters = 1.0;
    static constexpr double kJitterStep = 2.0;
    static constexpr double kBetter = 0.05, kSlack = 8.0; // (kSlack: ms of a frame an input may come late unnoticed)

    // A second's step. `work_ms`: this machine's own time a frame lately (its run, waits off), `window`: rollback's
    // frames (0: none), `catches`, `late`: this second's catch-ups after going back, and those longer than a frame. Returns the delay to use (-1: none planned).
    int64_t step(NetPlay& net, std::size_t me, std::size_t boards, uint64_t window, uint64_t late, uint64_t have, const char* tag) {
        ++seconds_;
        // (this machine's room: as far back as rollback keeps (its window), 0 without rollback. Not measured from its
        // spare time: that swings second by second, and on a loaded PC came out 1 frame, which put the near players on
        // delay (2026-11-26); a PC too slow for its guessing is the slow-player steps' (frame skip, one board, stepping
        // aside), which act on it alone. The owner's choice for now: measured again once tried on separate PCs)
        room_ = static_cast<int>(std::min<uint64_t>(window, RoomTiming::kWindow));
        // (tests, SPIKEOUT_TEST_ROOM=N: this machine's room capped at N frames, as a PC that can't afford deeper guessing)
        static const int test_room = std::getenv("SPIKEOUT_TEST_ROOM") ? std::atoi(std::getenv("SPIKEOUT_TEST_ROOM")) : -1;
        if (test_room >= 0 && room_ > 0) room_ = std::min(room_, test_room);
        // This machine's delay floor (Status::floor; the plan never puts its delay under it): a re-run here is every
        // cabinet's whole board, so a wrong guess is dear. With 0 delay everywhere every press of another player was
        // guessed and re-run, catch-ups 32 ms on average, the owner's windows stuttering at each press (2026-11-26; a
        // close player's frame of delay halved the stutters, measured 2026-11-11). From kFloorStart; a frame more while
        // its catch-ups longer than a frame (`late`) come kStutters a second or more over kFloorLook seconds (up to
        // kFloorMost), a frame less after kFloorCalm calm seconds. 0 without rollback (there inputs are waited for).
        if (room_ == 0) {
            floor_ = 0;
        } else {
            if (!floor_started_) floor_started_ = true, floor_ = kFloorStart, floor_moved_ = seconds_;
            stutters_.push_back(late);
            while (stutters_.size() > static_cast<std::size_t>(kFloorCalm)) stutters_.pop_front();
            const auto rate = [&](int n) {
                const std::size_t k = std::min<std::size_t>(stutters_.size(), static_cast<std::size_t>(n));
                uint64_t sum = 0;
                for (std::size_t i = stutters_.size() - k; i < stutters_.size(); ++i) sum += stutters_[i];
                return k ? static_cast<double>(sum) / static_cast<double>(k) : 0.0;
            };
            if (floor_ < kFloorMost && seconds_ >= floor_moved_ + kFloorLook && rate(kFloorLook) >= kStutters) {
                ++floor_, floor_moved_ = seconds_;
                std::printf("%s: delay floor %d (re-runs stuttering %.1f times a second)\n", tag, floor_, rate(kFloorLook));
            } else if (floor_ > 0 && seconds_ >= floor_moved_ + kFloorCalm && rate(kFloorCalm) < kStutters / 4) {
                --floor_, floor_moved_ = seconds_;
                std::printf("%s: delay floor %d (calm for %d s)\n", tag, floor_, kFloorCalm);
            }
        }
        // (measured all the time in play: the jitter is the same whatever the plan and time sync are doing)
        auto& session = net.session();
        net.set_measuring(session.seated() && !session.stepped_aside());
        static const bool debug = std::getenv("ROOM_PLAN_DEBUG") != nullptr;
        if (debug && seconds_ % 5 == 0) {
            std::printf("%s: room plan: room %d, delay %llu;", tag, room_, static_cast<unsigned long long>(have));
            for (std::size_t s = 0; s < boards && s < ::net::kMaxSeats; ++s) {
                if (s == me) continue;
                const auto st = net.lateness_stats(s);
                std::printf(" seat %zu late n %d p5 %d p50 %d p95 %d;", s + 1, st[0], st[1], st[2], st[3]);
            }
            std::printf("\n");
        }
        // (the authority: the plan)
        if (session.authority_here() && seconds_ % kEvery == 0) plan_here(net, me, boards, tag);
        const auto plan = session.plan();
        if (!plan || me >= ::net::kMaxSeats) return -1;
        const int64_t want = std::max<int64_t>(0, plan->delay[me]);
        return want > static_cast<int64_t>(have) ? static_cast<int64_t>(have) + 1 : want < static_cast<int64_t>(have) ? static_cast<int64_t>(have) - 1 : want;
    }
    // This machine's rollback room as measured (for its status).
    int room() const { return room_; }
    // And its delay floor (for its status: the plan's least delay for it)
    int floor() const { return floor_; }
    // For a network game's report (the window's game stats; no names, no addresses): the plans this game had, the one
    // in use at the end (each seat's delay and offset), and each other seat's lateness here (samples, median, 95th
    // percentile, jitter): real players' lines, to tune the plan from (the owner, 2026-11-26).
    std::string report_json(NetPlay& net, std::size_t me, std::size_t boards) const {
        const auto plan = net.session().plan();
        std::string j = "{\"plans\":" + std::to_string(plan ? plan->seq : 0) + ",\"room\":" + std::to_string(room_);
        j += ",\"delay\":[", j.reserve(256);
        for (std::size_t s = 0; s < boards && s < ::net::kMaxSeats; ++s) j += (s ? "," : "") + std::to_string(plan ? plan->delay[s] : -1);
        j += "],\"ahead\":[";
        for (std::size_t s = 0; s < boards && s < ::net::kMaxSeats; ++s) j += (s ? "," : "") + std::to_string(plan ? plan->offset[s] : 0);
        j += "],\"late_ms\":[";
        for (std::size_t s = 0; s < boards && s < ::net::kMaxSeats; ++s) {
            const auto st = net.lateness_stats(s); // (samples, 5th, 50th, 95th)
            j += std::string(s ? "," : "") + (s == me || st[0] == 0 ? "null"
                                                                    : "{\"n\":" + std::to_string(st[0]) + ",\"p50\":" + std::to_string(st[2]) +
                                                                          ",\"p95\":" + std::to_string(st[3]) + "}");
        }
        return j + "]}";
    }
    // Each seat's jitter here, ms (for its status: the margin the authority adds to that way; none: not measured yet)
    static std::array<int16_t, ::net::kMaxSeats> jitter(const NetPlay& net, std::size_t me) {
        std::array<int16_t, ::net::kMaxSeats> out;
        out.fill(::net::Session::Status::kNoJitter);
        for (std::size_t s = 0; s < out.size(); ++s)
            if (s != me)
                if (const auto j = net.jitter_ms(s)) out[s] = static_cast<int16_t>(std::clamp(*j, 0, 3000));
        return out;
    }
    // Not in play (catching up, watching): nothing measured meanwhile
    static void pause(NetPlay& net) { net.set_measuring(false); }

private:
    // The authority's part, every kEvery seconds: the room as it is (taken here, cheap), solved on a thread of its own
    // (~15 ms: never on the game's or the window's thread), its answer acted on at the next turn.
    void plan_here(NetPlay& net, std::size_t me, std::size_t boards, const char* tag) {
        auto& session = net.session();
        if (job_.valid() && job_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) decide(session, job_.get(), tag);
        if (job_.valid()) return; // (still solving the last)
        Job j;
        if (!room_now(net, me, boards, j)) return;
        j.reach = j.now && j.room.in == planned_in_ ? kReach : 0; // (the players the same: a step at a time)
        job_ = std::async(std::launch::async, [j]() mutable {
            j.best = RoomTiming::solve(j.room, j.now ? &j.was : nullptr, j.reach);
            return j;
        });
    }
    struct Job {
        RoomTiming::Room room;
        RoomTiming::Plan was, best;
        std::optional<::net::Session::Plan> now;
        bool jitter = false; // (a jitter margin measured on every way)
        int reach = 0;       // (no machine moved further than this from the plan in use: RoomTiming::solve)
    };
    // The room for the plan: who plays, how far back each can guess, and each way's frames: half the round trip, less
    // kSlack, plus that way's jitter (Status::jitter: how much later than usual its late buttons come, measured where
    // they arrive). Half the round trip is exact for how late buttons come on average, whatever the line's two ways:
    // time sync goes by the same half, so the games sit apart by just what makes up the difference (worked out
    // 2026-11-26: a way measured as it really is, its lateness minus how far apart the games run, comes back to half
    // the round trip; a correction from raw lateness only chased the plan's own moves, the near players' delays rose to
    // 5-9). What the average hides is the jitter: Wi-Fi's, a busy line's; it is the same whatever the plan.
    bool room_now(NetPlay& net, std::size_t me, std::size_t boards, Job& j) {
        auto& session = net.session();
        using State = ::net::Session::SeatView::State;
        const auto seats = session.seats();
        RoomTiming::Room& r = j.room;
        r.seats = std::min<std::size_t>(boards, RoomTiming::kSeats);
        const std::size_t n = std::min<std::size_t>(r.seats, RoomTiming::kSeats); // (as r.seats: the bound the compiler can see)
        const auto mine = session.round_trips();
        const auto mine_jitter = jitter(net, me);
        std::array<std::array<int, RoomTiming::kSeats>, RoomTiming::kSeats> trip{}, jit{};
        for (auto& row : trip) row.fill(-1);
        for (auto& row : jit) row.fill(::net::Session::Status::kNoJitter);
        for (std::size_t s = 0; s < n && s < seats.size(); ++s) {
            const auto& v = seats[s];
            const bool playing = s == me || (v.state == State::playing && v.status.room >= 0);
            if (!playing || (s != me && v.joining != ::net::Session::SeatView::Joining::none)) continue;
            r.in[s] = true;
            r.room[s] = s == me ? room_ : v.status.room;
            r.floor[s] = s == me ? floor_ : std::max<int>(0, v.status.floor);
            for (std::size_t k = 0; k < n; ++k) {
                trip[s][k] = s == me ? (k < mine.size() ? mine[k] : -1) : v.status.trips[k];
                jit[s][k] = s == me ? mine_jitter[k] : v.status.jitter[k]; // (seat k's buttons' jitter at s)
            }
        }
        j.now = session.plan();
        if (j.now) for (std::size_t s = 0; s < RoomTiming::kSeats; ++s) j.was.delay[s] = j.now->delay[s], j.was.offset[s] = j.now->offset[s];
        constexpr double kFrameMs = 1000.0 / recomp::FrameTiming::kRefreshHz;
        j.jitter = true;
        for (std::size_t i = 0; i < n; ++i)
            for (std::size_t k = 0; k < n; ++k) {
                if (i == k || !r.in[i] || !r.in[k]) continue;
                const int a = trip[i][k], b = trip[k][i];
                const int ms = a >= 0 && b >= 0 ? (a + b) / 2 : std::max(a, b);
                if (ms < 0) return false; // (a pair not measured yet: no plan this time)
                const int jm = jit[k][i]; // (i's buttons at k)
                if (jm == ::net::Session::Status::kNoJitter) j.jitter = false;
                r.t[i][k] = std::max(0.0, (ms / 2.0 - kSlack) / kFrameMs);
                // (kept inside the window only; the margin in use moved only when the measure differs by over kJitterStep frames:
                // on one PC four games sharing its CPU read 100-180 ms on every way, swinging, and the far player's delay went
                // 2 to 13 frames, the plan changing every few seconds, 2026-11-26)
                double& used = jitter_used_[i][k];
                if (jm != ::net::Session::Status::kNoJitter) {
                    const double now = std::max(0, jm) / kFrameMs;
                    if (used < 0 || std::abs(now - used) > kJitterStep) used = now;
                }
                // (measured, reported, not planned from yet: the owner's choice, 2026-11-26, until real players' reports and the
                // internet tests show what it really is: on one PC, four windows read huge jitter on every way and the plan gave
                // everyone 5-15 frames of delay (net-window-matrix auto x4: 2 frames a second at worst). ROOM_PLAN_JITTER=1 plans
                // from it, for tests)
                static const bool use_jitter = std::getenv("ROOM_PLAN_JITTER") != nullptr;
                r.jitter[i][k] = use_jitter ? std::max(0.0, used) : 0.0;
            }
        if (std::getenv("ROOM_PLAN_DEBUG")) {
            std::printf("room plan table:");
            for (std::size_t i = 0; i < n; ++i)
                for (std::size_t k = 0; k < n; ++k)
                    if (i != k && r.in[i] && r.in[k]) std::printf(" %zu>%zu %.1f+%.1f (trip %d jitter %d)", i + 1, k + 1, r.t[i][k], r.jitter[i][k], trip[i][k], jit[k][i]);
            for (std::size_t i = 0; i < n; ++i)
                if (r.in[i]) std::printf("; room %zu: %d", i + 1, r.room[i]);
            std::printf("\n");
        }
        return true;
    }
    void decide(::net::Session& session, const Job& j, const char* tag) {
        const RoomTiming::Plan& best = j.best;
        if (!best.ok()) return;
        const auto now = session.plan();
        if (now != j.now) return; // (a plan sent meanwhile: this one was for the last; the next turn's is for it)
        const double cost_now = now ? RoomTiming::cost(j.room, j.was) : std::numeric_limits<double>::infinity();
        std::array<int8_t, ::net::kMaxSeats> d{}, o{};
        for (std::size_t s = 0; s < RoomTiming::kSeats; ++s) d[s] = static_cast<int8_t>(best.delay[s]), o[s] = static_cast<int8_t>(best.offset[s]);
        const bool differs = !now || now->delay != d || now->offset != o;
        const char* from = j.jitter ? "round trips, jitter measured" : "round trips";
        // (no plan yet, or the room's players changed (a joiner, one gone): sent at once, no second look; a joiner's first
        // seconds on the starting delay only)
        if (!now || j.room.in != planned_in_) {
            if (differs) std::printf("%s: the room's timing plan: cost %.2f (%s; %s)\n", tag, best.cost, from, now ? "the players changed" : "the first");
            session.send_plan(d, o);
            planned_in_ = j.room.in, candidate_.reset(), resent_ = seconds_;
            return;
        }
        if (differs && best.cost < cost_now - kBetter) {
            if (candidate_ && candidate_->first == d && candidate_->second == o) {
                std::printf("%s: the room's timing plan: cost %.2f, was %.2f (%s)\n", tag, best.cost, cost_now, from);
                session.send_plan(d, o);
                candidate_.reset(), resent_ = seconds_;
            } else {
                candidate_ = std::make_pair(d, o); // (the same next time: then sent)
            }
            return;
        }
        candidate_.reset();
        if (now && seconds_ >= resent_ + kResend) session.send_plan(now->delay, now->offset), resent_ = seconds_;
    }

    uint64_t seconds_ = 0, resent_ = 0;
    int floor_ = 0;
    bool floor_started_ = false;
    uint64_t floor_moved_ = 0;
    std::deque<uint64_t> stutters_; // (catch-ups longer than a frame, each second)
    std::future<Job> job_; // (the authority's plan being solved)
    int room_ = 0;
    std::array<bool, RoomTiming::kSeats> planned_in_{}; // (the players the last plan sent was for)
    std::array<std::array<double, RoomTiming::kSeats>, RoomTiming::kSeats> jitter_used_ = [] {
        std::array<std::array<double, RoomTiming::kSeats>, RoomTiming::kSeats> a{};
        for (auto& row : a) row.fill(-1);
        return a;
    }(); // (each way's jitter margin in use, frames; -1: none yet)
    std::optional<std::pair<std::array<int8_t, ::net::kMaxSeats>, std::array<int8_t, ::net::kMaxSeats>>> candidate_;
};

// (tests: SPIKEOUT_TEST_PLAY_MS=FROM:MS[:UNTIL], each frame from FROM (to UNTIL) MS longer here: a PC slowed in play
// (busy, hot), for step 7; the window's shown board and gamerun's own, before Auto's and SlowPlay's measure)
inline void test_slow_play(uint64_t frame) {
    static const auto spec = [] {
        std::array<uint64_t, 3> v{~0ull, 0, ~0ull};
        if (const char* s = std::getenv("SPIKEOUT_TEST_PLAY_MS"))
            std::sscanf(s, "%llu:%llu:%llu", reinterpret_cast<unsigned long long*>(&v[0]), reinterpret_cast<unsigned long long*>(&v[1]),
                        reinterpret_cast<unsigned long long*>(&v[2]));
        return v;
    }();
    if (frame >= spec[0] && frame < spec[2] && spec[1] > 0) std::this_thread::sleep_for(std::chrono::milliseconds(spec[1]));
}

// (what Auto decided, in the log: the same words from the window and gamerun)
inline void auto_board_said(AutoBoard::Verdict v, double ms, double every_ms, const char* tag) {
    const double budget = 1000.0 / recomp::FrameTiming::kRefreshHz;
    if (v == AutoBoard::Verdict::one_board)
        std::printf("%s: every board takes %.2f ms a frame here (a frame is %.2f): one board from now\n", tag, ms, budget);
    else if (v != AutoBoard::Verdict::none)
        std::printf("%s: one board takes %.2f ms a frame here (every board %.2f): %s\n", tag, ms, every_ms,
                    v == AutoBoard::Verdict::kept ? "kept" : "every board again, for the rest of the game");
    if (v == AutoBoard::Verdict::one_board) history::say("one board wanted: every board takes %.1f ms a frame", ms);
    else if (v == AutoBoard::Verdict::kept) history::say("one board kept: %.1f ms a frame (every board %.1f)", ms, every_ms);
    else if (v != AutoBoard::Verdict::none) history::say("every board wanted again: one board takes %.1f ms a frame (every board %.1f)", ms, every_ms);
}

// Every other player lost at once (net::Session::held, issue 52): this machine's own board stands here, at a frame's
// end, until the frontend has settled it (tools/room_return.hpp), and every other board waits for it as for any late
// machine's inputs: nobody else is there to be held up. True if it stood (the caller's pace starts afresh then).
// `quit`: the boards stopping.
inline bool hold_alone(const net::Session& session, uint64_t frame, const std::function<bool()>& quit, const char* tag) {
    if (!session.held()) return false;
    const auto from = std::chrono::steady_clock::now();
    std::printf("%s: the game stands still at frame %llu: every other player lost\n", tag, static_cast<unsigned long long>(frame));
    std::fflush(stdout);
    while (session.held() && !quit()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (!quit())
        std::printf("%s: the game goes on from frame %llu after %.1f s\n", tag, static_cast<unsigned long long>(frame),
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count());
    return true;
}

// Joined in progress, the cabinet taken: still short of the frame it is ours from (the authority chose it ahead of its
// own frame then), run unpaced until there, as catching up (2026-11-10: the inputs come in order, behind the state and
// the rest, so the furthest of them lag the others' game; caught up by them, a joiner took its seat ~300 frames short
// and ran to it at the time sync's pace, 5 s, the others held all that time).
// Also while the cabinet is asked for and the answer not here yet (a far meeting: not yet, asked again). The window
// keeps its loading screen meanwhile and draws nothing (2026-11-14, the owner: the game shown once ours; drawing
// slowed a joiner still catching up: measured at 1.6x, it ran on at ~1.2-1.4x to the frame and the room waited for it).
inline bool behind_own_seat(NetPlay& net, uint64_t frame) {
    if (net.session().seat_pending()) return true;
    const uint64_t from = net.session().seat_from();
    return from && frame + 2 < from;
}

// Joined in progress (run on from a state): caught up with the others (as far as the furthest of their inputs: one
// seat alone may be a cabinet whose player left, its inputs stopped where they did); our cabinet then (the caller:
// Session::take_seat, rollback's guesses and snapshots from frame + 2). Not caught up after a few seconds but faster
// than the game: the cabinet asked for from where we'll meet the others (take_at), they play on. Not faster than the
// game: the cabinet taken anyway; the others then wait for this machine as for any slow player. A spectator runs
// net::kWatchLag behind every seat.
// Each catch-up as it ended, for the network game's stats (the window's game_stats: taken and cleared there): a JSON
// object each, at most kMost a game. Any thread. (2026-11-17: joins that never ended showed nothing in the reports)
struct JoinLog {
    static constexpr std::size_t kMost = 32;
    static JoinLog& get() {
        static JoinLog log;
        return log;
    }
    void add(std::string j) {
        std::lock_guard guard(lock_);
        if (joins_.size() < kMost) joins_.push_back(std::move(j));
    }
    // (a catch-up started: one started again before the last ended is a restart, as a spectator's Left/Right makes)
    int started() {
        std::lock_guard guard(lock_);
        return open_++;
    }
    int ended() {
        std::lock_guard guard(lock_);
        const int restarts = open_ > 0 ? open_ - 1 : 0;
        open_ = 0;
        return restarts;
    }
    std::string take_json() {
        std::lock_guard guard(lock_);
        std::string s = "[";
        for (std::size_t i = 0; i < joins_.size(); ++i) s += (i ? "," : "") + joins_[i];
        joins_.clear();
        return s + "]";
    }

private:
    std::mutex lock_;
    std::vector<std::string> joins_;
    int open_ = 0;
};

// (tests: frames at most `speed` times the game's (0: no cap), whatever the PC: a joiner catching up or on its way to its
// cabinet at a speed of the test's choosing (SPIKEOUT_TEST_CATCHUP_SPEED, SPIKEOUT_TEST_TOSEAT_SPEED). Added milliseconds
// a frame (the _MS switches) gave a speed that depended on how busy the PC was: net-cases g34's joiner, meant to be
// gaining but slower than it promised, ran at 0.82-0.87x and was cancelled instead, 2026-12-02)
struct TestPace {
    double speed = 0;
    std::chrono::steady_clock::time_point due{};
    void frame() {
        if (speed <= 0) return;
        const auto now = std::chrono::steady_clock::now();
        if (due == std::chrono::steady_clock::time_point{} || now - due > std::chrono::milliseconds(250)) due = now; // (after a gap)
        due += std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<double>(1.0 / (speed * recomp::FrameTiming::kRefreshHz)));
        if (due > now) std::this_thread::sleep_until(due);
    }
    static double from_env(const char* name) {
        const char* v = std::getenv(name);
        return v ? std::atof(v) : 0;
    }
};

struct CatchUp {
    uint64_t from = 0; // (the first frame run here; 0: not started)
    std::chrono::steady_clock::time_point at{};
    uint64_t start_behind = 0; // (frames behind then)
    uint64_t behind = 0;       // (and now)
    // A catch-up going on past kStuckSeconds: told once (the window: a "join" problem report), with what it waits for.
    static constexpr double kStuckSeconds = 20;
    std::function<void(const std::string& what, uint64_t frame)> on_stuck;

    // True: caught up (or taken anyway).
    bool frame_end(NetPlay& net, std::size_t boards, std::size_t me, bool spectating, uint64_t frame, const char* tag) {
        // (the furthest input of the others, and the least: every frame below that one has all its inputs in, so it is as
        // far as this machine can run; the seat holding it back)
        uint64_t front = 0, least = ~0ull;
        std::size_t holder = 0;
        for (std::size_t s = 0; s < boards; ++s)
            if (s != me || spectating) {
                const uint64_t known = net.session().inputs_known(static_cast<uint8_t>(s));
                front = std::max(front, known);
                if (known < least) least = known, holder = s;
            }
        if (least == ~0ull) least = 0;
        const auto lagged = [](uint64_t f) { return f > ::net::kWatchLag ? f - ::net::kWatchLag : 0; };
        if (spectating) front = lagged(front), least = lagged(least); // (it runs that far behind them)
        behind = front > frame ? front - frame : 0;
        // (tests: SPIKEOUT_TEST_CATCHUP_MS=N, each frame caught up N ms longer: a slow PC's join, to see it)
        static const int test_catchup_ms = std::getenv("SPIKEOUT_TEST_CATCHUP_MS") ? std::atoi(std::getenv("SPIKEOUT_TEST_CATCHUP_MS")) : 0;
        if (test_catchup_ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(test_catchup_ms));
        static TestPace catchup_pace{TestPace::from_env("SPIKEOUT_TEST_CATCHUP_SPEED")};
        catchup_pace.frame();
        const auto now = std::chrono::steady_clock::now();
        // (this PC's own speed: the frames that had the next frames' inputs here already, so none waited for the wire)
        if (from && last_end != std::chrono::steady_clock::time_point{} && last_free)
            work_s += std::chrono::duration<double>(now - last_end).count(), ++work_frames;
        last_end = now, last_free = frame + 2 < least && least != ~0ull;
        if (!from) { // (how long it takes: from the first frame run here to the others)
            from = frame, at = now, start_behind = behind, said_waiting = false;
            work_s = 0, work_frames = 0;
            said_at = now, said_frame = frame, stuck_said = false, waiting = "";
            JoinLog::get().started();
            std::printf("%s: catching up from frame %llu, the others at %llu, as %s %zu\n", tag, static_cast<unsigned long long>(frame),
                        static_cast<unsigned long long>(front), spectating ? "a spectator, watching seat" : "a player, seat", me + 1);
        }
        const double so_far = std::chrono::duration<double>(now - at).count();
        // (every 5 s while it goes on: where it is, what holds it, which rule waits; past kStuckSeconds, told once)
        if (std::chrono::duration<double>(now - said_at).count() >= 5) {
            const double secs = std::chrono::duration<double>(now - said_at).count();
            const double rate = frame > said_frame ? static_cast<double>(frame - said_frame) / secs : 0.0;
            char line[400];
            std::snprintf(line, sizeof line,
                          "after %.0f s, as a %s: frame %llu; every input in to %llu (seat %zu's the least), the furthest to %llu; "
                          "%llu frames short of the furthest, %.1f frames a second over the last %.0f s (%.2fx); waiting: %s",
                          so_far, spectating ? "spectator" : "player", static_cast<unsigned long long>(frame),
                          static_cast<unsigned long long>(least), holder + 1, static_cast<unsigned long long>(front),
                          static_cast<unsigned long long>(behind), rate, secs, rate / recomp::FrameTiming::kRefreshHz,
                          waiting.empty() ? "nothing yet" : waiting.c_str());
            std::printf("%s: still catching up %s\n", tag, line);
            if (so_far >= kStuckSeconds && !stuck_said && !watching) { // (watching: on purpose, not stuck)
                stuck_said = true;
                if (on_stuck) on_stuck(std::string("catching up ") + line, frame);
            }
            said_at = now, said_frame = frame;
        }
        // (no input from past the state yet: the others' inputs since come after the state, queued behind it on the
        // way, so the furthest known is still older than the state: not caught up whatever it says (2026-11-09: taken
        // at once, the seat came 390 frames ahead, run to at the game's pace: the others held 6.2 s). Never taken
        // before: this machine can't run its frames past the state yet, so the others would only wait for it (issue 22,
        // 2026-11-13: it was taken after 10 s anyway, the joiner still receiving the inputs, the room stood still 16 s);
        // the others quiet meanwhile, nobody waits either way)
        if (front < from) {
            waiting = "no inputs past the state yet";
            if (so_far >= 10 && !said_waiting) {
                said_waiting = true;
                std::printf("%s: no inputs past the state yet after %.0f s (the others at %llu, the state at %llu): our "
                            "cabinet not taken until they come\n", tag, so_far, static_cast<unsigned long long>(front),
                            static_cast<unsigned long long>(from));
            }
            return false;
        }
        take_at = 0, take_frame = 0, take_rate = 0;
        if (!running) running = true, run_from = frame, run_at = now, samples.clear(); // (its speed: from the first frame it could run)
        // A player, the room's frame known (the players' own datagrams: NetPlay::room_frame): judged against where the
        // room really is (docs/slow-players.md, step 2; it replaces the rules below, fix A's 1 s and 30 frames among
        // them, which judged by the inputs received: those come seconds late while the backlog pours in, so a joiner
        // gaining on the room looked like it was falling behind, and a slow room's furthest input was never reached).
        if (!spectating) {
            if (const auto room = net.room_frame(me)) return by_room(net, *room, least, frame, now, so_far, tag);
            // (watching, the room's frame not to be had a moment (nobody heard from for a second): watching on, never
            // the old rules' "taken anyway", which took the cabinet 37 s into a watch, 2026-11-25)
            if (watching) return false;
        }
        if (frame + 4 >= front) { // caught up
            std::printf("%s: caught up at frame %llu: %llu frames in %.1f s (%.2fx the game's speed)\n", tag,
                        static_cast<unsigned long long>(frame), static_cast<unsigned long long>(frame - from), so_far,
                        so_far > 0 ? static_cast<double>(frame - from) / so_far / recomp::FrameTiming::kRefreshHz : 0.0);
            return finish("caught", spectating, frame, so_far);
        }
        // Run as far as every input is in, for a second, the rest of the gap only the seats' inputs apart (input delays,
        // the authority's fills of empty cabinets a few frames ahead: 8-9 frames seen, 2026-11-17): caught up too. It
        // waited for the furthest input before, which a machine at the room's pace never reaches: a joiner of a slow room
        // (a far, slow player in it) and spectators waited for good, nothing said (reports 3730, 3925, 4236; reproduced
        // with Codespaces). A spread over kSpreadMost is a seat stopped (a player gone): left to the rules below.
        if (frame + 1 >= least && front - least <= kSpreadMost) {
            if (bound_since == std::chrono::steady_clock::time_point{}) bound_since = now;
            if (now - bound_since >= std::chrono::seconds(1)) {
                std::printf("%s: caught up at frame %llu, as far as every input is in (the furthest %llu frames on): %llu frames "
                            "in %.1f s (%.2fx the game's speed)\n",
                            tag, static_cast<unsigned long long>(frame), static_cast<unsigned long long>(front - frame),
                            static_cast<unsigned long long>(frame - from), so_far,
                            so_far > 0 ? static_cast<double>(frame - from) / so_far / recomp::FrameTiming::kRefreshHz : 0.0);
                return finish("caught", spectating, frame, so_far);
            }
        } else {
            bound_since = {};
        }
        // (5 s of running: from the first frame it could run, not from the first here: a far joiner's inputs past the state
        // come late (through the relay, ~95 ms each way: after 4.6 s), so 5 s from the first frame left it half a second
        // of running, its speed none, and the cabinet was taken anyway, the room stood 8-10 s (2026-11-14, the window test))
        if (std::chrono::duration<double>(now - run_at).count() <= 5) {
            waiting = "caught up needs 4 frames of the furthest; its first 5 s of running";
            return false;
        }
        // Not caught up after 5 s. Gaining on the room (this machine runs the game faster than the arcade's pace): the
        // cabinet asked for from the frame where we'll meet the room, by our speed, a second's margin; the others play
        // on meanwhile, nobody waits (2026-11-13, the owner's choice for 0.1.0-preview5.1: before, it was taken at once,
        // hundreds of frames ahead of us, and every machine stood still while we ran them: ~4 s at 1.3x). Measured by
        // frames run, not by the gap: the others' inputs from the seconds the state was on its way still pour in, so the
        // gap can grow while we gain (the old test called that "not gaining").
        if (!spectating) {
            constexpr double game = recomp::FrameTiming::kRefreshHz;
            const double running_s = std::chrono::duration<double>(now - run_at).count();
            const double rate = running_s > 0.5 ? static_cast<double>(frame - run_from) / running_s : 0.0; // (frames a second)
            const double gain = rate - game;
            if (gain >= 0.05 * game) {
                const double seconds = static_cast<double>(front - frame) / gain;
                if (seconds > kMeetMost) { // (too far yet: on catching up, nobody waits)
                    waiting = "gaining, but the meeting over 20 s off yet";
                    return false;
                }
                take_at = front + static_cast<uint64_t>((seconds + 1.0) * game);
                take_frame = frame, take_rate = rate; // (for the authority's own sum: the room may be further on)
                std::printf("%s: catching up at %.2fx, %llu frames behind after %.0f s: our cabinet asked for from frame %llu, "
                            "where we'll be in %.0f s (the others play on)\n",
                            tag, rate / game, static_cast<unsigned long long>(front - frame), so_far,
                            static_cast<unsigned long long>(take_at), seconds + 1.0);
                history::say("seat asked for: catching up at %.2fx, %.0f s from it", rate / game, seconds + 1.0);
                return finish("asked", spectating, frame, so_far);
            }
        }
        // Not faster than the game (or a spectator not gaining): as before, the cabinet taken anyway; the others then
        // wait for this machine as for any slow player (what to do for those is still open: memory taken-anyway-rule)
        if (front - frame + 30 < start_behind) { // (a spectator still gaining: on)
            waiting = "caught up needs 4 frames of the furthest; closed 30+ frames of its start, so not taken anyway";
            return false;
        }
        std::printf("%s: not gaining on the others (%llu frames behind after %.0f s): %s\n", tag,
                    static_cast<unsigned long long>(front - frame), so_far,
                    spectating ? "watching from here" : "the cabinet taken anyway");
        std::printf("%s: caught up at frame %llu: %llu frames in %.1f s (%.2fx the game's speed)\n", tag,
                    static_cast<unsigned long long>(frame), static_cast<unsigned long long>(frame - from), so_far,
                    so_far > 0 ? static_cast<double>(frame - from) / so_far / recomp::FrameTiming::kRefreshHz : 0.0);
        return finish("anyway", spectating, frame, so_far);
    }
    bool said_waiting = false; // (the wait for inputs past the state logged)
    // When true came back: the frame to ask our cabinet from (Session::take_seat), 0 for the authority's own choice.
    uint64_t take_at = 0;
    uint64_t take_frame = 0; // (and with it: our frame then, and our speed, frames a second: Session::take_seat)
    double take_rate = 0;
    // (seconds: a meeting further off isn't asked for yet. The authority's own sum, from where the room really is, comes
    // out later than ours, then half again and a second, and it hands a cabinet over at most a minute ahead (it says not
    // yet past that): 20 s here keeps the ask inside it)
    static constexpr double kMeetMost = 20;
    // (frames: the most the seats' inputs may be apart for "as far as every input is in" to count as caught up)
    static constexpr uint64_t kSpreadMost = 30;

    // (frames: "caught up" leaves this much: a datagram's few frames, the inputs' arrival jitter)
    static constexpr uint64_t kNear = 4;
    // (seconds: the window the speed is measured over; the gain on the room over it, not since the start: a slow stretch
    // (the state unpacked, the disk) no longer marks a joiner slow for good)
    static constexpr double kSpeedWindow = 3;
    // (seconds of the room's frames: a watching joiner further behind asks for every board's state again)
    static constexpr double kFreshBehind = 10;
    // A player that couldn't gain on the room, watching it (shown, its seat kept): its status says so (the seat lists,
    // the notices). Cleared once it takes its seat (finish).
    bool watching = false;
    // A new catch-up for a watcher run on from a fresh state (the window makes its boards, and so this, anew there):
    // watching on (else "stopped watching" and again 5 s later, the seat lists and the host's notice flickering each
    // fresh state, 2026-11-26), the next fresh state asked a further kFreshBehind from where this one left it.
    // Watching also wants this PC's own pace proved before the seat is asked for (`work`): a watcher (stepped aside,
    // its take called off, or run on from a fresh state) is near the room's frame whenever the room waited for it, so
    // "caught up" and "gaining" said nothing of its speed (2026-12-05, internet case oneboard: the UK host, 25.7 ms a
    // frame, stepped aside, the room stood ~2 s for its board's state, it was "caught" in that stand and took its
    // seat back 46 frames later, as slow as before: it would have stepped aside again every ~30 s, the others stood
    // ~2 s each time).
    void keep_watching() { watching = true, fresh_from_pending = true, need_pace = true; }
    // This frame's own work (ms; its waits for inputs off: SlowPlay's measure, taken the same way), each frame before
    // frame_end. Watching: over a measure of SlowPlay's length (kSeconds, at least kFrames frames; one with a frame
    // over kSpike frames' time let go: a state loaded) at most a frame's time a frame (kPaceBack; stepping aside was
    // over kSlow of it): this PC keeps up, its seat asked for by the rules (by_room) from then on.
    static constexpr double kPaceBack = 1.0;
    void work(double ran_ms, const char* tag) {
        if (!need_pace || paced) return;
        const double budget = 1000.0 / recomp::FrameTiming::kRefreshHz;
        const auto now = std::chrono::steady_clock::now();
        if (pace_frames == 0) pace_at = now, pace_ms = 0, pace_spike = false;
        pace_ms += ran_ms, ++pace_frames;
        pace_spike = pace_spike || ran_ms > SlowPlay::kSpike * budget;
        const double secs = std::chrono::duration<double>(now - pace_at).count();
        if (pace_frames < SlowPlay::kFrames || secs < SlowPlay::kSeconds) return;
        const double ms = pace_ms / static_cast<double>(pace_frames);
        const uint64_t n = pace_frames;
        pace_frames = 0;
        if (pace_spike) return;
        last_pace_ms = ms;
        if (ms > kPaceBack * budget) return;
        paced = true;
        std::printf("%s: watching, this PC keeps up now: %.1f ms a frame over %llu frames (%.1f s; a frame is %.1f): our seat "
                    "asked for by the catch-up's rules\n",
                    tag, ms, static_cast<unsigned long long>(n), secs, budget);
        history::say("watching: this PC keeps up now, %.1f ms a frame", ms);
    }
    bool need_pace = false, paced = false; // (watching: this PC's pace to prove first; proved)
    double last_pace_ms = 0;               // (the last measure's, for the progress line)

private:
    uint64_t pace_frames = 0;
    double pace_ms = 0;
    bool pace_spike = false;
    std::chrono::steady_clock::time_point pace_at{};

public:
    // Once finished: this PC's speed while catching up (the game's speed = 1; drawing nothing), 0 when too short to
    // measure (a joiner that was near the room). Step 3 of docs/slow-players.md: one board at once for a slow PC.
    double speed = 0;
    // Catching up draws nothing, ~1.5x less work than playing (AutoBoard::kPlayCost): an every-board PC that caught up
    // slower than this would play under the game's speed (a 5% margin) on every board.
    static constexpr double kEveryBoardSpeed = 1.05 * AutoBoard::kPlayCost;

private:
    // Judged against the room's frame (a player): caught up once nothing is still on its way (each player's backlog
    // in) and every frame with its inputs in has been run, so all that's left is the wire; else, after kSpeedWindow of
    // running, the gain on the room over the last kSpeedWindow: gaining 5% of the game's speed or more, the cabinet
    // asked for from where we'll meet the room (it plays on); not gaining after 5 s, taken anyway as before (step 4
    // replaces that with watching).
    bool by_room(NetPlay& net, const NetPlay::Room& room, uint64_t least, uint64_t frame, std::chrono::steady_clock::time_point now,
                 double so_far, const char* tag) {
        constexpr double game = recomp::FrameTiming::kRefreshHz;
        behind = room.game > frame ? room.game - frame : 0;
        if (fresh_from_pending) fresh_from = behind, fresh_from_pending = false;
        // (a fresh state loaded (watching, far behind): run on from much further on; its speed measured from there)
        if (!samples.empty() && (frame < samples.back().frame || frame > samples.back().frame + 60)) {
            std::printf("%s: run on from frame %llu (a fresh state), the room at %llu\n", tag, static_cast<unsigned long long>(frame),
                        static_cast<unsigned long long>(room.game));
            samples.clear(), run_from = frame, run_at = now, fresh_asked = false;
            // (the next asked only once a further kFreshBehind behind from here: the state is seconds old when it comes (a
            // one-board host makes every board whole first: the room 545 frames past it, 2026-11-25), so asking again
            // at once went round for good)
            fresh_from = behind;
        }
        // (watching: not before this PC has shown it keeps up (keep_watching, work); it watches on meanwhile)
        const bool may_take = !need_pace || paced;
        if (may_take && room.backlog <= kNear && frame + 1 + kNear >= least) {
            std::printf("%s: caught up at frame %llu, the room at %llu (%llu frames on the way): %llu frames in %.1f s (%.2fx the "
                        "game's speed)\n",
                        tag, static_cast<unsigned long long>(frame), static_cast<unsigned long long>(room.game),
                        static_cast<unsigned long long>(behind), static_cast<unsigned long long>(frame - from), so_far,
                        so_far > 0 ? static_cast<double>(frame - from) / so_far / game : 0.0);
            return finish("caught", false, frame, so_far);
        }
        // (the speed over the last kSpeedWindow: one sample a frame, the oldest kept the last one past the window)
        samples.push_back({now, frame, room.game});
        while (samples.size() > 2 && std::chrono::duration<double>(now - samples[1].at).count() >= kSpeedWindow) samples.pop_front();
        const Sample& old = samples.front();
        const double window = std::chrono::duration<double>(now - old.at).count();
        if (window < kSpeedWindow) {
            waiting = room.backlog > kNear ? "the backlog still coming; the speed's first 3 s" : "the speed's first 3 s";
            return false;
        }
        const double rate = static_cast<double>(frame - old.frame) / window; // (frames a second)
        const double room_rate = static_cast<double>(room.game > old.room ? room.game - old.room : 0) / window;
        const double gain = rate - room_rate;
        if (may_take && gain >= 0.05 * game) {
            const double seconds = static_cast<double>(behind) / gain;
            if (seconds > kMeetMost) { // (too far yet: on catching up, nobody waits)
                waiting = "gaining on the room, but the meeting over 20 s off yet";
                return false;
            }
            // (the room goes on at its own measured pace meanwhile, not the game's: a room slowed by a slow player ran at
            // 0.70x in a test, and the game's pace asked for a meeting ~6 s further than needed)
            take_at = room.inputs + static_cast<uint64_t>((seconds + 1.0) * room_rate);
            take_frame = frame, take_rate = rate; // (for the authority's own sum)
            std::printf("%s: catching up at %.2fx (the room at %.2fx), %llu frames behind the room after %.0f s: our cabinet asked "
                        "for from frame %llu, where we'll be in %.0f s (the others play on)\n",
                        tag, rate / game, room_rate / game, static_cast<unsigned long long>(behind), so_far,
                        static_cast<unsigned long long>(take_at), seconds + 1.0);
            history::say("seat asked for: catching up at %.2fx (the room %.2fx), %.0f s from it", rate / game, room_rate / game, seconds + 1.0);
            return finish("asked", false, frame, so_far);
        }
        if (std::chrono::duration<double>(now - run_at).count() <= 5) {
            waiting = "not gaining on the room yet; its first 5 s of running";
            return false;
        }
        // Not gaining after 5 s: watching (step 4; it was "taken anyway", the room then standing still 1.6-2.4 s for
        // it, 2026-11-25's tests). The seat stays ours and open (the authority fills its inputs: our character idle),
        // the room plays on; we run on behind it, shown, and take the seat by the rule above once we gain on it (a fresh
        // state brings us near it again).
        if (!watching) {
            watching = true;
            std::printf("%s: not gaining on the room (%llu frames behind it, %.2fx against its %.2fx over the last %.0f s): "
                        "watching until this PC keeps up (the seat kept, the room plays on)\n",
                        tag, static_cast<unsigned long long>(behind), rate / game, room_rate / game, window);
            history::say("not gaining on the room: %.2fx against its %.2fx, %llu frames behind", rate / game, room_rate / game,
                         static_cast<unsigned long long>(behind));
        }
        waiting = may_take ? "watching: not gaining on the room"
                           : (last_pace_ms > 0 ? "watching: this PC not keeping up yet (" + std::to_string(static_cast<int>(last_pace_ms + 0.5)) + " ms a frame)"
                                               : std::string("watching: this PC's pace being measured"));
        // (fallen far behind: every board's state asked for again, rather than every input since kept and run)
        if (behind > fresh_from + static_cast<uint64_t>(kFreshBehind * game) && !fresh_asked) {
            fresh_asked = true;
            std::printf("%s: watching, %llu frames (%.0f s) behind the room: its boards asked for again\n", tag,
                        static_cast<unsigned long long>(behind), static_cast<double>(behind) / game);
            history::say("watching, %llu frames behind: the boards asked for again", static_cast<unsigned long long>(behind));
            net.session().ask_fresh_state();
        }
        return false;
    }
    struct Sample {
        std::chrono::steady_clock::time_point at;
        uint64_t frame, room;
    };
    std::deque<Sample> samples;
    std::chrono::steady_clock::time_point last_end{}; // (the last frame's end, and whether the next had its inputs then)
    bool last_free = false;
    double work_s = 0;
    uint64_t work_frames = 0;
    bool fresh_asked = false; // (every board's state asked for again, watching: once until it comes)
    uint64_t fresh_from = 0;  // (frames behind the room just after the last fresh state: the next asked kFreshBehind past it)
    bool fresh_from_pending = false; // (keep_watching: fresh_from taken at the next frame)
    std::chrono::steady_clock::time_point bound_since{}; // (since when every input in has been run, the spread small)
    bool running = false;
    uint64_t run_from = 0;
    std::chrono::steady_clock::time_point run_at{};
    std::chrono::steady_clock::time_point said_at{}; // (the last progress line, and our frame then)
    uint64_t said_frame = 0;
    bool stuck_said = false;
    std::string waiting; // (the rule that last said not yet, for the progress line)
    // (ended: "caught" (caught up), "asked" (the cabinet asked for ahead), "anyway" (not gaining: taken anyway, or a
    // spectator watching from there); into the game's stats)
    bool finish(const char* ended, bool spectating, uint64_t frame, double seconds) {
        char j[256];
        std::snprintf(j, sizeof j,
                      "{\"spectator\":%s,\"ended\":\"%s\",\"seconds\":%.1f,\"start_behind\":%llu,\"frames\":%llu,\"speed\":%.2f,"
                      "\"restarts\":%d}",
                      spectating ? "true" : "false", ended, seconds, static_cast<unsigned long long>(start_behind),
                      static_cast<unsigned long long>(frame - from),
                      seconds > 0 ? static_cast<double>(frame - from) / seconds / recomp::FrameTiming::kRefreshHz : 0.0,
                      JoinLog::get().ended());
        JoinLog::get().add(j);
        // (this PC's speed catching up, drawing nothing, over the frames that didn't wait for inputs; 0 if under 2 s of them)
        speed = work_frames >= 120 && work_s > 0 ? static_cast<double>(work_frames) / work_s / recomp::FrameTiming::kRefreshHz : 0.0;
        if (speed > 0)
            std::printf("this PC catching up, drawing nothing: %.2fx the game's speed over %llu frames that had their inputs\n",
                        speed, static_cast<unsigned long long>(work_frames));
        last_end = {}, last_free = false;
        from = 0, said_waiting = false, running = false, bound_since = {};
        if (watching) std::printf("watching ended: the seat asked for (%s)\n", ended);
        watching = false, fresh_asked = false, fresh_from = 0, fresh_from_pending = false;
        need_pace = false, paced = false, pace_frames = 0, last_pace_ms = 0;
        return true;
    }
};

// Joined in progress (or back from stepping aside), our cabinet ours from a frame we're still running towards: that it
// will be reached before the room gets there. Asked from our speed then (CatchUp), but a PC can slow down after (four
// games on one PC: a player stepped aside asked at 1.17x and ran at 0.68x, the room reached its frame first and waited
// ~70 s for its inputs, net-cases -Players 4 g22jo, 2026-12-02). Each frame until we're there: our speed and the room's
// over kWindow; if the room would get there first (with kMargin), the frame moved later (gaining: a new meeting, as
// CatchUp's) or the take cancelled (not gaining: watching again, the seat kept): Session::postpone_seat. The room never
// waits for it. True: cancelled, catching up (watching) again from here. The window and gamerun the same.
struct SeatPromise {
    static constexpr double kWindow = 3;  // (seconds the speeds are measured over)
    static constexpr double kMargin = 1;  // (seconds: we must be there this much before the room)
    static constexpr double kNotNear = 2; // (seconds: asked only while the room is further off than this: the authority's lead)
    bool frame_end(NetPlay& net, std::size_t me, uint64_t frame, const char* tag) {
        auto& session = net.session();
        if (session.take_cancelled()) {
            samples.clear();
            std::printf("%s: our cabinet not taken after all: catching up, watching until this PC keeps up (the seat kept)\n", tag);
            history::say("seat not taken after all: watching again");
            return true;
        }
        const uint64_t seat = session.seat_from();
        // (tests, SPIKEOUT_TEST_TOSEAT_MS=N: each frame on the way to our cabinet's N ms longer: a PC slower after it asked
        // than when it measured, still gaining or not: the frame moved or the take cancelled)
        static const int to_seat_ms = std::getenv("SPIKEOUT_TEST_TOSEAT_MS") ? std::atoi(std::getenv("SPIKEOUT_TEST_TOSEAT_MS")) : 0;
        if (to_seat_ms > 0 && seat && frame + 2 < seat) std::this_thread::sleep_for(std::chrono::milliseconds(to_seat_ms));
        static TestPace to_seat_pace{TestPace::from_env("SPIKEOUT_TEST_TOSEAT_SPEED")};
        if (seat && frame + 2 < seat) to_seat_pace.frame();
        if (!seat || frame + 2 >= seat || session.postpone_pending()) {
            if (!seat || frame + 2 >= seat) samples.clear();
            return false;
        }
        const auto room = net.room_frame(me);
        if (!room) return false;
        // (tests, SPIKEOUT_TEST_GIVE_UP_SEAT=1: our cabinet not to be taken after all, once, asked as we run with the
        // room, guessing: as a PC that got there and slowed down again)
        static bool give_up = std::getenv("SPIKEOUT_TEST_GIVE_UP_SEAT") != nullptr;
        if (give_up && frame + 1 >= room->game && session.postpone_seat(0, frame, 0)) {
            give_up = false;
            std::printf("%s: our cabinet given up at frame %llu, the room at %llu (a test)\n", tag, static_cast<unsigned long long>(frame),
                        static_cast<unsigned long long>(room->game));
            return false;
        }
        const auto now = std::chrono::steady_clock::now();
        samples.push_back({now, frame, room->game});
        while (samples.size() > 2 && std::chrono::duration<double>(now - samples[1].at).count() >= kWindow) samples.pop_front();
        const auto& old = samples.front();
        const double window = std::chrono::duration<double>(now - old.at).count();
        if (window < kWindow || now < next_ask) return false;
        constexpr double game = recomp::FrameTiming::kRefreshHz;
        const double rate = static_cast<double>(frame - old.frame) / window;
        const double room_rate = static_cast<double>(room->game > old.room ? room->game - old.room : 0) / window;
        if (room_rate <= 0 || room->game >= seat) return false;
        const double ours = rate > 0 ? static_cast<double>(seat - frame) / rate : 1e9, theirs = static_cast<double>(seat - room->game) / room_rate;
        if (ours + kMargin <= theirs || theirs <= kNotNear) return false; // (in time; or too near to move: as before)
        const double gain = rate - room_rate;
        uint64_t at = 0;
        if (gain >= 0.05 * game) {
            const uint64_t behind = room->game > frame ? room->game - frame : 0;
            at = room->inputs + static_cast<uint64_t>((static_cast<double>(behind) / gain + 1.0 + kMargin) * room_rate);
            // (never before the frame it has now: the room's inputs here can lag the room, and an earlier frame was asked
            // for (3296 with the seat at 3648, net-cases g34e, 2026-12-02); the authority never moves it earlier anyway)
            at = std::max(at, seat + 1);
        }
        std::printf("%s: our cabinet's frame %llu out of reach: we'd be there in %.1f s at %.2fx, the room in %.1f s at %.2fx: %s\n",
                    tag, static_cast<unsigned long long>(seat), ours, rate / game, theirs, room_rate / game,
                    at ? ("asked from " + std::to_string(at)).c_str() : "not gaining, asked not to take it after all");
        history::say("seat out of reach: us at %.2fx, the room at %.2fx: %s", rate / game, room_rate / game, at ? "asked for later" : "given up for now");
        if (session.postpone_seat(at, frame, rate)) next_ask = now + std::chrono::seconds(2), samples.clear();
        return false;
    }

private:
    struct Sample {
        std::chrono::steady_clock::time_point at;
        uint64_t frame, room;
    };
    std::deque<Sample> samples;
    std::chrono::steady_clock::time_point next_ask{};
};

// Rollback, at the very end of `frame`: the boards this machine fills the inputs of told first, by its own board
// (`tell`): those aren't waited for. Then this board's snapshot after the frame (the last asked: another state taken
// here leaves no cut), lazily: only the frames a going back may need (Linked::wants, the same for every board), the
// first from `from` always (none while catching up: every input of those frames is in, none guessed; `from` ~0 then).
// Where rollback starts again after a catch-up: set by our own board at the end of its frame F to F + this. The boards
// meet after each frame, so another may have finished F already, never F + 1: rollback_frame_end's two saves before it
// (from - 2, from - 1) must be F + 1 and later. With F + 2, F was saved by the boards still in it only: "the boards saved
// different frames", nothing gone back for (net-cases g22jo, 2026-12-05). The first guess a frame later: that frame's
// inputs waited for instead, once a catch-up.
constexpr uint64_t kCatchUpRollbackAhead = 3;

// Rollback ending (RollbackEnd: a player stepping aside, or its cabinet not taken after all), each end of this machine's
// own board's frame: true once every guess made is settled, rollback to be switched off then (rollback_from ~0) and the
// watching begun. `rb` null: no rollback, at once. ROLLBACK_END_AT_ONCE=1 (tests): at once, as before 2026-12-13.
inline bool rollback_ended(RollbackEnd& end, const rollback::Linked* rb, uint64_t frame, const char* tag) {
    static const bool at_once = std::getenv("ROLLBACK_END_AT_ONCE") != nullptr;
    if (!end.ending()) return false;
    if (!rb || at_once) {
        end.clear();
        return true;
    }
    const uint64_t at = end.at();
    switch (end.frame_end(frame, [rb](uint64_t f) { return rb->settled(f); })) {
    case RollbackEnd::Step::done:
        std::printf("%s: rollback off after frame %llu: every guess to frame %llu settled\n", tag, static_cast<unsigned long long>(frame),
                    static_cast<unsigned long long>(at));
        return true;
    case RollbackEnd::Step::gave_up:
        std::printf("%s: rollback off after frame %llu: a guess to frame %llu never settled\n", tag, static_cast<unsigned long long>(frame),
                    static_cast<unsigned long long>(at));
        faults::note("rollback: switched off with a guess not settled");
        return true;
    default: return false;
    }
}

inline void rollback_frame_end(rollback::Linked& rb, NetPlay* net, bool tell, std::size_t boards, std::size_t index, uint64_t frame,
                               uint64_t from, recomp::Context& c) {
    if (tell && net) {
        std::vector<bool> local(boards);
        for (std::size_t s = 0; s < boards; ++s) local[s] = net->session().fills_inputs(static_cast<uint8_t>(s), frame + 1);
        rb.set_local(std::move(local));
    }
    // (and the frame before `from` always: the first guess is `from`'s, and going back for it needs the state before
    // it. Kept from `from` only, a wrong first guess went back to the newest kept before, the last snapshot before a
    // catch-up, long let go: "frame N guessed wrong, too far back to go", out of step for good. Seen when a player
    // caught up the moment its cabinet's taking was called off, guessing from its very next frames: net-cases
    // -Players 4 g22je, 2026-12-03, twice, both times wrong exactly at `from`)
    // (and the one before that: with a board made on side runs, going back is one frame further (Linked::between), so a
    // wrong first guess needs `from` - 2: kept from `from` - 1 only, "frame 4996 guessed wrong, too far back to go" just
    // after a stepped-aside player's catch-up on one board, net-cases g22jo, 2026-12-05. Both are saved by each board on
    // its own (not Linked::wants' one answer for all), so both must be frames no board has run yet when `from` is set:
    // kCatchUpRollbackAhead)
    if (from && (frame + 1 == from || frame + 2 == from)) {
        c.request_snapshot([&rb, index, frame](uint32_t) { rb.save(index, frame); });
        return;
    }
    if (frame >= from && (frame == from || rb.wants(frame))) c.request_snapshot([&rb, index, frame](uint32_t) { rb.save(index, frame); });
}

// Then each board saves its state at the end of `capture_frame` (the last to save sends them all). With rollback, saved
// as that frame runs, and again each time it is run again (a guess before it found wrong); the state is sent only once
// the frame is final (LinkedState::final_frame, at the boards' meetings). Was: its inputs waited for here, on the game's
// thread: a shared capture's frame is fixed 45 frames ahead, and a helper vanishing meanwhile held the host and every
// helper there until its drop, ~3 s (net-cases g6ve, 2026-11-30).
inline bool capture_now(InputTable& /*inputs*/, bool /*rollback*/, std::size_t /*boards*/, std::size_t /*me*/, uint64_t frame,
                        uint64_t capture_frame) {
    return capture_frame != 0 && frame == capture_frame;
}

// One board a PC (piece 6): set up at a meeting of the boards (every one stopped), once it is wanted, as the window
// always did; gamerun's network play the same since 2026-11-09. Wanted: no guesses meanwhile, so that a frame settles
// soon (running ahead on guesses, none would). Due: not while every board's state is being saved (`capture_frame`); with
// rollback not where going back (`back`, Linked::between's answer at this meeting), and only on a frame that won't be
// run again, every input of it in. `frame`: the staying board's frames done.
inline bool one_board_due(one_board::Game& game, bool rollback, uint64_t capture_frame, uint64_t back, uint64_t frame,
                          uint64_t rollback_from, InputTable& inputs, std::size_t boards) {
    // (not while a player's machine is quiet: no frame settles until it is heard again or dropped (~3 s), and held, this
    // machine stood that long and the room with it (a joiner setting up as a player vanished, net-cases g6vlo, 1.4-1.9 s,
    // 2026-12-04): guessed on meanwhile as any rollback game, set up after. The window calls this too)
    const bool quiet = rollback && inputs.any_quiet(boards);
    if (rollback) game.hold_guesses(quiet ? 0 : ~0ull);
    if (capture_frame != 0 || quiet) return false;
    return !rollback || (back == 0 && frame >= rollback_from && inputs.all_set(frame, boards) && inputs.wrong_from() > frame);
}

// What the set-up needs of the program around it.
struct OneBoardSetUp {
    NetPlay& net;
    std::vector<one_board::Board*> parts{}; // every board's part, by index
    std::size_t local = 0;                // the board that stays (this machine's; a spectator's: the watched seat's)
    uint32_t slice = 8;                   // lines between the boards' meetings
    m3::LinkRing* ring = nullptr;
    // A board whose player went without a parting, and a spectator's shadows: a backup run on here (the real network
    // board only, the ROM set at hand): the link and bus settings this machine's boards have.
    bool real_netboard = true;
    const m3::RomSet* roms = nullptr;
    m3::CommBoardOptions link{};
    std::function<void(m3::Bus&)> configure{};
    bool spectating = false;
    rollback::Linked* rollback = nullptr;
    uint64_t guess_ahead = 0; // (rollback's window, in frames)
    // (rollback's guesses from this frame on: none while catching up, no history kept then; the program's own)
    const std::atomic<uint64_t>* rollback_from = nullptr;
    const RollbackEnd* rollback_end = nullptr; // (and not from its end on)
    InputTable* inputs = nullptr;
    std::function<void(std::size_t seat, uint64_t frame, m3::Bus& bus)> replay_frame{}; // (tests: a backup run on, each frame)
    const char* tag = "spikeout";
};

// The set-up itself: every other board handed over, run whole until the rules find the game calm; their shadows from
// their machines' real boards (Session::want_board), or from their players' backups run on here. Returns the frame.
inline uint64_t set_up_one_board(one_board::Game& game, const OneBoardSetUp& u) {
    one_board::Board& stays = *u.parts[u.local];
    const std::size_t boards = u.parts.size();
    one_board::Game::Settings s;
    s.stays = u.local;
    for (std::size_t b = 0; b < boards; ++b)
        if (b != u.local) s.going.push_back(b);
    s.frame = stays.timing.frames();
    s.tasks = s.rules = true;
    s.slice = u.slice;
    s.master_lead = one_board::master_lead(u.link);
    s.net = true;
    // (a shadow from the other machine's real board, asked of it: docs/netplay.md)
    NetPlay* net = &u.net;
    const char* tag = u.tag;
    // (with no copy of that board here to put its machine's backup on (a player who joined in progress, its base still to
    // come, or never made): its whole state asked for. Answered "my backup" it was refused here and the whole asked for
    // with its next backup, the room standing ~4.7 s (net-cases g6o-p4 and g6vlo-p4, 2026-12-08))
    s.ask_board = [net, tag](std::size_t seat, uint64_t frame) {
        const bool whole = !net->keeper().frame(seat) || net->keeper().expecting(seat).has_value();
        if (whole)
            std::printf("%s: board %zu's state for frame %llu asked for whole: no copy of it here to put its backup on\n", tag, seat,
                        static_cast<unsigned long long>(frame));
        net->session().want_board(static_cast<uint8_t>(seat), frame, whole);
    };
    s.ask_at = [net](std::size_t seat, uint64_t frame) { return net->ask_at(static_cast<uint8_t>(seat), frame); };
    s.seat_open = [net](std::size_t seat, uint64_t frame) { // (open, or a player joining it still catching up: nobody's cabinet yet, whose
        // machine can't answer for it: one handed back then, its shadow asked of the joiner, the room stood 30 s, 2026-11-22)
        using State = ::net::Session::SeatView::State;
        const auto seats = net->session().seats();
        return seat < seats.size() && (seats[seat].state == State::open || seats[seat].state == State::joining ||
                                       // (taken from a frame not reached yet (a player still catching up, its cabinet the one it will
                                       // be at): not its until then; treated as a player's, handed back and its machine asked for it, it
                                       // answered with its whole board (6.4 MB) before its first backup, the room waiting 17 s, 2026-11-23)
                                       [&] { const auto from = net->seat_taken_at(static_cast<uint8_t>(seat)); return from && frame < *from; }());
    };
    s.seated = [net, spectating = u.spectating](uint64_t frame) {
        return spectating || (net->session().seated() && frame >= net->session().seat_from());
    };
    s.wait_board = [net, tag](std::size_t seat, uint64_t frame) -> std::optional<one_board::RemoteBoard> {
        const auto t0 = std::chrono::steady_clock::now();
        auto packed = net->wait_board(static_cast<uint8_t>(seat), frame, std::chrono::seconds(30));
        if (!packed) return std::nullopt;
        const auto t1 = std::chrono::steady_clock::now();
        auto board = one_board::unpack_remote(*packed, [](std::span<const uint8_t> d) { return ::net::decompress(d, ::net::kMaxBoardState); });
        const bool backup = board && board->state.empty();
        if (backup) { // ("my backup of that frame": from the copy kept here)
            auto copy = net->backup_at(static_cast<uint8_t>(seat), frame);
            if (!copy) { // (our copy of it not from that machine's backups (a base we didn't have): its whole board asked
                         // for with its next backup, so the next "my backup" answer is one we can load)
                std::printf("%s: board %zu's backup of frame %llu not here: its whole board asked for next\n", tag, seat,
                            (unsigned long long)frame);
                history::say("seat %zu's cabinet state can't be used: asked for whole", seat + 1);
                net->session().want_backup(static_cast<uint8_t>(seat));
                return std::nullopt;
            }
            board->regions = std::move(copy->regions), board->small = std::move(copy->small);
            board->taken = copy->taken, board->sent = copy->sent;
        }
        std::printf("%s: board %zu's state for frame %llu%s: waited %.1f ms for it, unpacked in %.1f ms\n", tag, seat,
                    (unsigned long long)frame, backup ? " (its backup)" : "", std::chrono::duration<double, std::milli>(t1 - t0).count(),
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count());
        history::say("seat %zu's cabinet state loaded%s, waited %.0f ms for", seat + 1, backup ? " (its backup)" : " (whole)",
                     std::chrono::duration<double, std::milli>(t1 - t0).count());
        return board;
    };
    s.rewind_link = [ring = u.ring](std::size_t seat, const one_board::RemoteBoard& b) {
        if (ring)
            std::printf("one board: board %zu's port there: taken %llu, sent %llu; here: taken %llu, sent %llu (board 0 here: "
                        "taken %llu, sent %llu)\n",
                        seat, (unsigned long long)b.taken, (unsigned long long)b.sent, (unsigned long long)ring->taken(seat),
                        (unsigned long long)ring->sent(seat), (unsigned long long)ring->taken(0), (unsigned long long)ring->sent(0));
        if (!ring || (ring->taken(seat) == b.taken && ring->sent(seat) == b.sent)) return;
        ring->rewind(seat, b.taken);
        ring->unsend(seat, b.sent);
    };
    // (a board whose player went without a parting: its last backup run on here, the packets to each board and its
    // player's inputs kept since its backup for that: tools::backup)
    if (u.real_netboard && u.roms) {
        s.backup_frame = [net](std::size_t seat) { return net->keeper().frame(seat); };
        s.replay = [net, tag, roms = u.roms, link = u.link, configure = u.configure, slice = u.slice, spectating = u.spectating,
                    each = u.replay_frame](std::size_t seat, uint64_t until,
                                           std::function<bool(uint64_t)> live) -> std::optional<one_board::RemoteBoard> {
            // (a spectator: the newest of the backups kept at or before the frame: its players' are taken ahead of it)
            const backup::Copy copy = spectating ? net->keeper().copy_for(seat, until) : net->keeper().copy(seat);
            if (!copy.valid() || copy.frame > until) {
                std::printf("%s: board %zu: no backup of it at or before frame %llu here\n", tag, seat, (unsigned long long)until);
                return std::nullopt;
            }
            std::function<void(uint64_t, m3::Bus&)> each_frame;
            if (each) each_frame = [each, seat](uint64_t frame, m3::Bus& bus) { each(seat, frame, bus); };
            backup::Replay r{*roms, m3::games::kSpikeoutFinalEdition, link, configure,
                             [](recomp::Context& c) { m3::games::install_spikeout_hooks(c); }, slice, copy,
                             net->keeper().log(seat),
                             [net, seat](uint64_t frame) { return net->keeper().inputs(seat, frame); }, std::move(live),
                             std::move(each_frame)};
            try {
                const SlowPlay::OneOff one_off; // (this PC slow meanwhile on purpose: not a slow player)
                auto result = r.run(until);
                if (!result) return std::nullopt;
                std::printf("%s: board %zu run on from its backup at frame %llu to %llu in %.1f s\n", tag, seat,
                            static_cast<unsigned long long>(copy.frame), static_cast<unsigned long long>(until), result->seconds);
                return one_board::RemoteBoard{std::move(result->state), result->taken, result->sent, {}, {}};
            } catch (const std::exception& e) {
                std::printf("%s: board %zu's backup can't be run on: %s\n", tag, seat, e.what());
                return std::nullopt;
            }
        };
        if (u.ring)
            u.ring->on_departure([net](std::size_t to, uint64_t seq, uint64_t at, const std::vector<uint8_t>& data) {
                net->keeper().packet(to, seq, at, data);
                net->node_check().departed(to, seq, at, data);
            });
        s.record_fix = [net](std::size_t seat, remote::Block& next, uint32_t rec) { net->node_check().fix_record(seat, next, rec); };
        s.header_fix = [net](std::size_t seat, const std::function<void(std::size_t, uint8_t)>& put) { net->node_check().fix_header(seat, put); };
        // A spectator on one board (docs/netplay.md, "Spectators on one board"): no machine to ask for a cabinet's state;
        // its shadow is its player's backup run on here to the frame (the backups sent to it from now on, within the
        // players' spare upload: Session::set_watch_one_board; a few kept, its frames behind theirs).
        if (u.spectating) {
            net->keeper().set_keep(3);
            net->session().set_watch_one_board(true);
            s.ask_board = [](std::size_t, uint64_t) {};
            s.wait_board = [replay = s.replay](std::size_t seat, uint64_t frame) -> std::optional<one_board::RemoteBoard> {
                return replay(seat, frame, [](uint64_t) { return true; }); // (its packets in the log: this board met it there)
            };
        }
    }
    // (rollback: the switches only on frames that won't be run again, Game::may_guess; a board on side runs no part of
    // its own, its network board in this one's snapshots; the module's state kept and put back with this board's)
    if (rollback::Linked* rb = u.rollback) {
        s.guess_ahead = u.guess_ahead;
        s.guess_allowed = [from = u.rollback_from, end = u.rollback_end](uint64_t frame) {
            return (!from || frame >= from->load()) && (!end || end->may_guess(frame));
        };
        s.history = rb->depth();
        s.quiet_ahead = rollback::quiet_ahead(s.history);
        InputTable* table = u.inputs;
        // (this machine's own inputs not waited for: never guessed, and at input delay 0 set only at the frame's end, after
        // the rules ask about it: no hand-back on a frame then, as backup_due, 2026-11-29)
        // (a spectator's `local` is the watched seat, whose inputs come from its machine: none left out then)
        s.settled = [table, boards, own = u.spectating ? ~std::size_t{0} : u.local](uint64_t frame) {
            return table->all_set(frame, boards, own) && table->wrong_from() > frame;
        };
        s.part_whole = [rb](std::size_t board, bool whole, uint64_t frame) { rb->set_active(board, whole, frame); };
        s.hold_parts = [rb] { return std::unique_lock<std::mutex>(rb->parts_lock()); };
        s.rewound = [rb](std::size_t board) { return rb->rewound_to(board); };
        s.pin = [rb](uint64_t frame) { rb->pin(frame); };
        s.has_board = [net](std::size_t seat, uint64_t frame, uint32_t ms) {
            return net->has_board(static_cast<uint8_t>(seat), frame, std::chrono::milliseconds(ms));
        };
        s.run_again_from = [table](uint64_t frame) { table->run_again_from(frame, true); }; // (a late shadow: back to its frame exactly)
        // Step 5, option 3 (docs/slow-players.md): a cabinet out of the team spoken for by its machine, its real packets
        // put in as they leave (NodeCheck::patch) and gone back for when one comes late and differs in what is read: only
        // while they come (one in the last second's packets), every frame kept while any is (a correction's frame).
        static const bool no_speak = std::getenv("ONEBOARD_NO_SPEAK") != nullptr; // (tests: as before, never spoken)
        if (!u.spectating && u.ring && !no_speak) {
            static const bool safety = [] {
                const char* v = std::getenv("NODE_CORRECT");
                return v && v[0] == '1';
            }();
            s.speakable = [net](std::size_t seat) {
                const uint64_t now = net->node_check().last_seq(seat);
                return now != 0 && net->node_check().hearing(seat, now, 3 * 60);
            };
            s.on_spoken = [net, rb](std::size_t seat, bool on) {
                net->node_check().set_spoken(seat, on);
                rb->keep_every(safety || net->node_check().any_spoken());
            };
        }
    }
    game.set_up(u.parts, std::move(s));
    // (a state asked for a frame to be run again here for a shadow's state still to come late: kept for that run, not told
    // "too late" (NetPlay::set_late_rerun; net-cases g24o, 2026-11-29). The window clears it before this game goes)
    if (net && u.rollback) net->set_late_rerun([&game] { return game.late_rerun_from(); });
    for (std::size_t b = 0; b < boards; ++b)
        if (b != u.local) game.hand_over(*u.parts[b], true);
    if (rollback::Linked* rb = u.rollback) {
        remote::Cabinets* cab = stays.cabinets.get();
        // (under the staying board's cabinets_lock: a shadow's hand-back changes the module on its own thread with it held
        // (Game::handed_back), while the staying board keeps the module at its snapshot on its own: copied as it
        // changed, a bad memory access, net-cases -Players 4 g22o, 2026-12-02)
        std::recursive_mutex* lock = &stays.cabinets_lock;
        rb->attach_extra(
            u.local,
            [cab, lock] {
                std::lock_guard guard(*lock);
                return std::shared_ptr<const void>(std::make_shared<remote::Cabinets::Kept>(cab->keep()));
            },
            [cab, lock](const void* k) {
                std::lock_guard guard(*lock);
                cab->put_back(*static_cast<const remote::Cabinets::Kept*>(k));
            });
        // (a switch: set up only on a settled frame, no guesses through the next, nothing gone back to before that one:
        // the module's state kept from its save on)
        game.hold_guesses(stays.timing.frames() + 1 + one_board::Game::kAfterPin);
        rb->pin(stays.timing.frames() + 1);
        // The safety net (2026-11-11, docs/netplay.md "The safety net: the real packets put in"): each other cabinet's
        // real node (its machine sends it once its frame is settled there) put in for the made one as it leaves, if it
        // has come (NodeCheck::patch); come after, and different, every board goes back to the frame the made one left
        // in and runs again, the real one put in this time. So a side run's mistake lasts a few frames, not the game.
        // Only with rollback (without, a real node in or not by the time decides what a frame makes: out of step); not
        // for a spectator (no machine of its own sends to it). Every frame kept (lazy snapshots may keep none within the
        // ring's window: "too far back to go").
        // OFF by default (NODE_CORRECT=1 turns it on): proved not to hold (2026-11-11, NODE_SPOIL=6600,120, two machines
        // 40 ms apart): a wrong made packet is taken in by this machine's own board, whose real nodes then carry the
        // mistake to the others; putting that right takes a chain of corrections, one network trip each, slower than the
        // ring's window over any distance: out of step either way (docs/netplay.md, "The safety net").
        static const bool off = [] {
            const char* v = std::getenv("NODE_CORRECT");
            return !(v && v[0] == '1');
        }();
        // (tests: NODE_SPOIL=FRAME[,COUNT], the first made packet from another cabinet that leaves at or after the
        // staying board's FRAME and the COUNT-1 after it on that link (default 1) spoiled (a byte of their first record
        // flipped), every time they are sent: what a side run's mistake would do. With the net, their real ones put
        // in; without (NODE_CORRECT=0), out of step)
        static const uint64_t spoil = [] {
            const char* v = std::getenv("NODE_SPOIL");
            return v ? std::strtoull(v, nullptr, 0) : 0ull;
        }();
        static const uint64_t spoil_count = [] {
            const char* v = std::getenv("NODE_SPOIL");
            const char* c = v ? std::strchr(v, ',') : nullptr;
            return c ? std::max<uint64_t>(1, std::strtoull(c + 1, nullptr, 0)) : uint64_t{1};
        }();
        struct Spoiled {
            std::atomic<uint64_t> seq{0};
            std::atomic<std::size_t> from{0};
        };
        static Spoiled spoiled;
        // Corrections are wanted for cabinets out of the team too (step 5, option 3: NodeCheck::set_spoken), whose packets
        // are their real ones or guesses: so with rollback always set; the safety net's (cabinets in play) only on.
        if (u.ring && u.inputs && !u.spectating && rb) {
            if (!off) rb->keep_every(true);
            InputTable* table = u.inputs;
            one_board::Board* staying = &stays;
            net->node_check().set_correct_all(!off);
            net->node_check().set_correcting([table](uint64_t frame) { table->run_again_from(frame); },
                                             [staying] { return staying->timing.frames(); });
            // (and not while catching up: no history kept then, so a wrong guess had nothing to go back to: "frame 4960
            // guessed wrong, too far back to go" just after a one-board catch-up, net-cases g22jo, 2026-12-05. Its real one
            // waited for instead, as the inputs are then)
            net->node_check().set_may_guess([g = &game, from = u.rollback_from, end = u.rollback_end](uint64_t frame) {
                return (!from || frame >= from->load()) && (!end || end->may_guess(frame)) && g->may_guess(frame);
            });
            net->node_check().set_guess_settling([table](uint64_t frame) { table->packet_guessed(frame); },
                                                 [table](uint64_t frame) { table->packet_confirmed(frame); });
            // (a spoken seat's buttons as its record has them: its guessed idle records, NodeCheck::guess)
            net->node_check().set_buttons([table](std::size_t seat, uint64_t frame) -> std::optional<uint32_t> {
                const auto in = table->get(seat, frame);
                if (!in) return std::nullopt;
                return tools::remote::held_word(in->bank0, in->controls, in->controls2);
            });
            if (!off) std::printf("%s: one board: the other cabinets' real packets put in as they come (the safety net)\n", tag);
            u.ring->on_patch([net, local = u.local, at = &stays](std::size_t from, uint64_t seq, std::vector<uint8_t>& data) {
                if (spoil && from != local && data.size() >= NodeCheck::kNodeBytes && !m3::link_extra(data)) {
                    if (spoiled.seq.load() == 0 && at->timing.frames() >= spoil) spoiled.from = from, spoiled.seq = seq;
                    const uint64_t first = spoiled.seq.load();
                    if (first && seq >= first && seq < first + 3 * spoil_count && from == spoiled.from.load()) {
                        data[0x10B] ^= 0x40;
                        std::printf("node spoil: board %zu's packet %llu spoiled (frame %llu)\n", from, (unsigned long long)seq,
                                    (unsigned long long)at->timing.frames());
                    }
                }
                net->node_check().patch(from, seq, data);
            });
        } else if (u.ring && u.inputs && !u.spectating && spoil) {
            u.ring->on_patch([net, local = u.local, at = &stays](std::size_t from, uint64_t seq, std::vector<uint8_t>& data) {
                if (spoil && from != local && data.size() >= NodeCheck::kNodeBytes && !m3::link_extra(data)) {
                    if (spoiled.seq.load() == 0 && at->timing.frames() >= spoil) spoiled.from = from, spoiled.seq = seq;
                    const uint64_t first = spoiled.seq.load();
                    // (a link's data frames: every third number, between a sync frame and the ring's second pass)
                    if (first && seq >= first && seq < first + 3 * spoil_count && from == spoiled.from.load()) {
                        data[0x10B] ^= 0x40;
                        std::printf("node spoil: board %zu's packet %llu spoiled (frame %llu)\n", from, (unsigned long long)seq,
                                    (unsigned long long)at->timing.frames());
                    }
                }
                net->node_check().patch(from, seq, data);
            });
        }
    }
    return stays.timing.frames();
}

} // namespace tools::net_frame
