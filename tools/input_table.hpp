// Each board's inputs, by frame: the meeting point between where inputs come
// from (keys and pads, --press, a recording, other players over the
// network) and the boards that read them. A board reads at the end of each
// frame the inputs for the next, as recordings keep them (tools::Recording:
// the inputs set at the end of frame F), so a run is decided by the table
// alone, not by when an input happened to come in.
//
// Each board's frames are set in order (frame F only after F - 1, gaps
// filled with the last inputs set). A frame not yet set can be waited for
// (delay-based network play: a board holds its frame until every player's
// inputs for it are in). Thread-safe: sources and boards on threads of
// their own.
#pragma once

#include "recording.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace tools {

class InputTable {
public:
    using Inputs = Recording::Inputs;
    static constexpr uint64_t kGuessHeld = 8; // (rollback: frames a missing player is guessed to hold what they held)

    explicit InputTable(std::size_t boards) : boards_(boards) {}
    std::size_t boards() const { return boards_.size(); }

    // Board `board`'s inputs set at the end of `frame` (and of the frames
    // since the last set, if any were skipped). A frame already set keeps
    // what it had.
    void set(std::size_t board, uint64_t frame, const Inputs& in) {
        {
            std::lock_guard guard(lock_);
            Board& b = boards_[board];
            if (b.known && frame < b.next) return;
            if (!b.known) b.next = frame; // (the first: frames before it are never read)
            while (b.next < frame) settle(b, b.frames.empty() ? Inputs{} : b.frames.back()); // (gaps: the last held)
            settle(b, in);
        }
        changed_.notify_all();
    }

    // The inputs set at the end of `frame`, if they have been.
    std::optional<Inputs> get(std::size_t board, uint64_t frame) const {
        std::lock_guard guard(lock_);
        return find(boards_[board], frame);
    }

    // Waits until they have been (or the table is closed: nothing then).
    std::optional<Inputs> wait(std::size_t board, uint64_t frame) {
        std::unique_lock guard(lock_);
        wait_said(guard, "inputs", board, frame, [&] { return closed_ || find(boards_[board], frame); });
        return find(boards_[board], frame);
    }
    // Rollback (tools/rollback.hpp): the inputs set at the end of `frame`; or, not set yet and fewer than `ahead`
    // frames past the last set, a guess, remembered (`guessed` true): what this board's player held last (a cabinet
    // held: as held). Set later to something else, it was guessed wrong (wrong_from). Further ahead: waited for, as
    // wait() (nothing: the table closed).
    // `ahead_quiet`: how far for a board whose player's machine has gone quiet (set_quiet): the long window, so the
    // game runs on with them standing still (as the drop will have them) rather than waiting for the drop.
    std::optional<Inputs> guess(std::size_t board, uint64_t frame, uint64_t ahead, bool& guessed, uint64_t ahead_quiet = 0) {
        std::unique_lock guard(lock_);
        Board& b = boards_[board];
        wait_said(guard, "inputs (rollback's window)", board, frame, [&] {
            return closed_ || find(b, frame) || !b.known || frame < b.next + (b.quiet ? std::max(ahead, ahead_quiet) : ahead);
        });
        guessed = false;
        if (const auto in = find(b, frame)) return in;
        if (closed_) return std::nullopt;
        // (guessed before: that guess again, until it is set or gone back over. A new one, from inputs come since, was
        // what the frame was then compared with: one board here reads a frame's again in later frames (its side runs),
        // and a frame run on 00 then guessed 1000 was never found wrong once 1000 came (2026-11-08, --rollback-sim 10))
        if (const auto g = b.guesses.find(frame); g != b.guesses.end()) {
            guessed = true;
            return g->second;
        }
        // (held for kGuessHeld frames past the last in; further: none, a player gone quiet as the drop will have it)
        const Inputs g = b.known && !b.frames.empty() && frame < b.next + kGuessHeld ? b.frames.back() : Inputs{};
        b.guesses[frame] = g;
        guessed = true;
        return g;
    }
    // Rollback's lazy snapshots (tools::rollback::Linked::wants): nothing guessed and not settled yet, no wrong guess
    // still to go back for, and `frame`'s inputs in for every board but those this machine fills itself (`local`: its
    // own, and the empty cabinets when it's the authority: never guessed). Then the frame before `frame` needn't be
    // kept: nothing will go back to it.
    bool settled_but(uint64_t frame, std::size_t boards, const std::vector<bool>& local) const { // (the first `boards`)
        std::lock_guard guard(lock_);
        if (wrong_ != ~0ull) return false;
        for (std::size_t i = 0; i < boards && i < boards_.size(); ++i) {
            if (!boards_[i].guesses.empty()) return false;
            if (!(i < local.size() && local[i]) && !find(boards_[i], frame)) return false;
        }
        return true;
    }
    // Whether any of the first `boards` boards' player's machine is quiet now (set_quiet).
    bool any_quiet(std::size_t boards) const {
        std::lock_guard guard(lock_);
        for (std::size_t i = 0; i < boards && i < boards_.size(); ++i)
            if (boards_[i].quiet) return true;
        return false;
    }
    // Board `board`'s player's machine quiet (nothing heard from it for a while, the session says) or heard again.
    void set_quiet(std::size_t board, bool on) {
        {
            std::lock_guard guard(lock_);
            if (board >= boards_.size()) return;
            boards_[board].quiet = on;
        }
        changed_.notify_all(); // (a guess waiting for it may go on)
    }
    // The first frame guessed wrong since the last asked (~0: none).
    uint64_t take_wrong() {
        std::lock_guard guard(lock_);
        guessed_ = again_ = ~0ull;
        return std::exchange(wrong_, ~0ull);
    }
    uint64_t wrong_from() const {
        std::lock_guard guard(lock_);
        return wrong_;
    }
    // Every board to run again from `frame` on, as if a guess there had been wrong (one board a PC: a shadow's state
    // come after its frame, loaded there: tools::one_board).
    // `exact`: back to the very frame before `frame` (a late shadow's, kept and pinned for it: again_only); else as a
    // guess found wrong there (the node check's correction, a made packet's frame).
    void run_again_from(uint64_t frame, bool exact = false) {
        std::lock_guard guard(lock_);
        if (std::getenv("ROLLBACK_LOG")) std::printf("rollback: run again from frame %llu (a shadow's state late)\n", static_cast<unsigned long long>(frame));
        if (exact) wrong_ = std::min(wrong_, frame), again_ = std::min(again_, frame);
        else found_wrong(frame, "run again (the node check)");
    }
    // Whether the first frame to run again (wrong_from) is there only for run_again_from, no guess wrong at or before
    // it: going back is then to exactly the frame before it (a late shadow's frame, kept for it), not one more for a
    // cabinet made a frame ahead, which only a wrong guess needs (tools::rollback::Linked::between).
    bool again_only() const {
        std::lock_guard guard(lock_);
        return again_ != ~0ull && again_ == wrong_ && again_ < guessed_;
    }
    // Going back to the end of `frame`: the guesses after it made again as the frames run again, and the wrong ones
    // after it so dealt with. One found wrong at or before `frame` meanwhile (another board's inputs come in while the
    // boards were put back: with three players or more, one's inputs behind another's) is kept, to go back for next:
    // cleared with the rest, that machine stayed out of step for good (2026-11-06, bots pressing all the time).
    void forget_guesses_after(uint64_t frame) {
        std::lock_guard guard(lock_);
        for (Board& b : boards_) b.guesses.erase(b.guesses.upper_bound(frame), b.guesses.end());
        if (wrong_ != ~0ull && wrong_ > frame) wrong_ = ~0ull;
        if (guessed_ != ~0ull && guessed_ > frame) guessed_ = ~0ull;
        if (again_ != ~0ull && again_ > frame) again_ = ~0ull;
    }
    // Every board's inputs up to `frame` set (none guessed or still to be).
    bool all_set(uint64_t frame, std::size_t boards, std::size_t but = ~std::size_t{0}) const { // (the first `boards`: those
                                                                                           // in the game; `but`: ours)
        std::lock_guard guard(lock_);
        if (packet_guessed_through(frame)) return false;
        // (and no guess of a frame before it still to be confirmed: a held board (a player stepped aside, dropped) is
        // "set" from its hold on at once, while its player's last frames before it may still be guesses here (a slow
        // player's come late). Taken as settled, its hash went out, those frames' real inputs came, were run again, and
        // a second, different hash followed: the others called it a desync and put every board back from the host's
        // state, the room held ~1.7 s (net-cases -Players 4 g22je, 2026-12-03: the final RAM the same on every machine))
        for (std::size_t i = 0; i < boards && i < boards_.size(); ++i)
            if (i != but && (!find(boards_[i], frame) ||
                             (!boards_[i].guesses.empty() && boards_[i].guesses.begin()->first <= frame)))
                return false;
        return true;
    }
    // Whether any of the first `boards` boards' inputs of `frame` have been let go (forget_before; a held frame's never
    // are): never all_set then, however long waited.
    bool let_go(uint64_t frame, std::size_t boards) const {
        std::lock_guard guard(lock_);
        for (std::size_t i = 0; i < boards && i < boards_.size(); ++i) {
            const Board& b = boards_[i];
            const bool held = b.hold_from && frame >= *b.hold_from && (!b.hold_until || frame < *b.hold_until);
            if (b.known && frame < b.first && !held) return true;
        }
        return false;
    }
    // Packets guessed too (tools::NodeCheck: a cabinet out of the team spoken for, its packet guessed until its real one
    // comes, docs/slow-players.md step 5): a frame with one guessed and not yet confirmed (right or wrong) isn't settled
    // either, as a frame with a guessed input isn't. Without, a switch (a shadow loaded, pinned) came on a frame
    // thought settled, a guess before it then found wrong, and rollback went back past the switch to a frame with no
    // save of that board ("save state: expected spikeout save state 1", the board's thread gone, the room stood still,
    // 2026-11-27).
    // (not waited for, ever: a guess is confirmed by the other machine's board running on, which may itself be waiting
    // the same way (wait_all did: every pair of machines stood still at once, 2026-11-27); those who need a settled
    // frame ask this and try again later)
    bool packets_unconfirmed_through(uint64_t frame) const {
        std::lock_guard guard(lock_);
        return packet_guessed_through(frame);
    }
    void packet_guessed(uint64_t frame) {
        std::lock_guard guard(lock_);
        packets_guessed_.insert(frame);
    }
    void packet_confirmed(uint64_t frame) {
        {
            std::lock_guard guard(lock_);
            if (const auto it = packets_guessed_.find(frame); it != packets_guessed_.end()) packets_guessed_.erase(it);
        }
        changed_.notify_all();
    }
    // And waited for (nothing: the table closed).
    bool wait_all(uint64_t frame, std::size_t boards, std::size_t but = ~std::size_t{0}) { // (`but`: this machine's own, set after)
        std::unique_lock guard(lock_);
        wait_said(guard, "every board's inputs", ~std::size_t{0}, frame, [&] {
            if (closed_) return true;
            for (std::size_t i = 0; i < boards && i < boards_.size(); ++i)
                if (i != but && !find(boards_[i], frame)) return false;
            return true;
        });
        return !closed_;
    }

    // Rollback, for the overlay: how often a board's inputs were guessed wrong (runs of frames one after another
    // counted once: each run, most likely, once gone back for) since `frame` (kept 20 s).
    std::size_t wrongs_since(std::size_t board, uint64_t frame) const {
        std::lock_guard guard(lock_);
        if (board >= boards_.size()) return 0;
        std::size_t n = 0;
        for (const Board::Wrong& w : boards_[board].wrong) n += w.last >= frame;
        return n;
    }
    // The first frame still kept (forget_before).
    uint64_t first(std::size_t board) const {
        std::lock_guard guard(lock_);
        return boards_[board].first;
    }
    // The first frame not yet set (0: none).
    uint64_t next(std::size_t board) const {
        std::lock_guard guard(lock_);
        return boards_[board].next;
    }

    // Frames before `frame` won't be read again: let them go.
    void forget_before(std::size_t board, uint64_t frame) {
        std::lock_guard guard(lock_);
        Board& b = boards_[board];
        while (!b.frames.empty() && b.first < frame && b.first + 1 < b.next) {
            b.frames.pop_front();
            ++b.first;
        }
    }

    // From `frame` on, every frame's inputs are `in` (a player who has
    // dropped: none held, the character standing idle). `last_frames`: the
    // first that many the input of the frame before `frame` instead (a
    // player vanished: what it held, as guess() has it, net::kDropHeld; then
    // none), taken once that frame's is in.
    void hold_from(std::size_t board, uint64_t frame, const Inputs& in, uint64_t last_frames = 0) {
        {
            std::lock_guard guard(lock_);
            Board& b = boards_[board];
            b.hold_from = frame;
            b.hold_until.reset();
            b.held = in;
            b.held_read_to = 0;
            b.hold_last_until = frame + last_frames;
            b.held_last = last_frames ? raw(b, frame - 1) : std::nullopt; // (kept here: the frames it's read from are let go)
            for (auto it = b.guesses.lower_bound(frame); it != b.guesses.end();) { // (guessed: held now)
                const auto want = held_at(b, it->first);
                if (!want) { ++it; continue; } // (the input before the hold not in yet: checked when it comes, settle)
                if (!same(it->second, *want)) found_wrong(it->first, "a guess held now (hold_from)");
                it = b.guesses.erase(it);
            }
        }
        changed_.notify_all();
    }
    // And up to `frame` only (a player taking the cabinet from there: theirs, as they are set). Frames from there already
    // read as held (the cabinet's taking heard after this machine ran past its frame: the "taken" message behind others
    // on the reliable channel, 0.34 s, past the 16 frames' lead) were run on the held inputs, settled: the player's own,
    // when they came, were never compared, nothing went back, and this machine's board of that cabinet stayed out of
    // step until a whole state put it back (2026-11-14, issue 24's tests: 1 run in 8). Now those frames are guesses of
    // the held inputs, checked as the player's come (gone back for if they differ), and any already set that differ
    // from what was read, wrong at once.
    void hold_until(std::size_t board, uint64_t frame) {
        std::lock_guard guard(lock_);
        Board& b = boards_[board];
        if (!b.hold_from) return;
        b.hold_until = frame;
        if (b.held_read_to >= frame) // (the case below: said, for the logs)
            std::printf("inputs: board %zu's hold cut at frame %llu, frames to %llu already read as held\n", board + 1,
                        static_cast<unsigned long long>(frame), static_cast<unsigned long long>(b.held_read_to));
        static const bool old = std::getenv("INPUTS_HOLD_OLD") != nullptr; // (tests: as before, those frames unchecked)
        if (old) return;
        for (uint64_t f = std::max(frame, *b.hold_from); f <= b.held_read_to; ++f) {
            const auto was = held_at(b, f); // (what was read for it, held)
            if (!was) continue;
            if (b.known && f >= b.first && f < b.next) {
                if (!same(b.frames[static_cast<std::size_t>(f - b.first)], *was)) found_wrong(f, "read as held, the hold cut (hold_until)");
            } else if (!b.known || f >= b.next) {
                b.guesses.emplace(f, *was);
            }
        }
    }

    // Every board's frames let go, and open again after a close (a run
    // starting again from a state, its boards stopped).
    void reset() {
        std::lock_guard guard(lock_);
        for (Board& b : boards_) b = Board{};
        closed_ = false;
        wrong_ = guessed_ = again_ = ~0ull;
    }
    // A guess found wrong at `frame` (~0: none): the first frame to go back for.
    void found_wrong(uint64_t frame, const char* why) {
        static const bool log = std::getenv("ROLLBACK_LOG") != nullptr; // (tests: each wrong frame, and what found it)
        if (log && frame != ~0ull) std::printf("rollback: frame %llu wrong: %s\n", static_cast<unsigned long long>(frame), why);
        wrong_ = std::min(wrong_, frame);
        guessed_ = std::min(guessed_, frame);
    }

    // Wakes every wait (a session ending).
    void close() {
        {
            std::lock_guard guard(lock_);
            closed_ = true;
        }
        changed_.notify_all();
    }

    // A wait of a second or more for inputs, the latest (a hang's problem bundle: which player's inputs a room stood
    // still for, and how far each board's went): kept apart from any table, so read safely from any thread at any time.
    // "" if none in the last `within` seconds.
    static std::string last_long_wait(int within = 15) {
        LongWait& l = long_wait();
        std::lock_guard guard(l.lock);
        if (l.text.empty() || std::chrono::steady_clock::now() - l.at > std::chrono::seconds(within)) return {};
        return l.text;
    }

private:
    struct LongWait {
        std::mutex lock;
        std::string text;
        std::chrono::steady_clock::time_point at;
    };
    static LongWait& long_wait() {
        static LongWait* l = new LongWait; // (never destroyed: a waiting thread may still write at exit)
        return *l;
    }
    // changed_.wait, with each second waited said in long_wait (the lock held: the boards read as they are).
    template <class Ready>
    void wait_said(std::unique_lock<std::mutex>& guard, const char* what, std::size_t board, uint64_t frame, Ready ready) {
        const auto since = std::chrono::steady_clock::now();
        while (!changed_.wait_for(guard, std::chrono::seconds(1), ready)) {
            std::string text = std::string("waited ") +
                               std::to_string(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - since).count()) +
                               " s for " + what + (board == ~std::size_t{0} ? std::string() : ", board " + std::to_string(board + 1)) + ", frame " + std::to_string(frame) +
                               "; each board's inputs set up to:";
            for (std::size_t i = 0; i < boards_.size(); ++i)
                text += " " + (boards_[i].known ? std::to_string(boards_[i].next) : std::string("none")) + (boards_[i].quiet ? " (quiet)" : "");
            // (said every 5 s past the first 5: a stand-still stopped from outside left no line saying what it waited for,
            // 2026-11-24, a one-board room standing after a hand-back)
            const auto secs = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - since).count();
            if (secs >= 5 && secs % 5 == 0) std::printf("input table: %s\n", text.c_str()), std::fflush(stdout);
            LongWait& l = long_wait();
            std::lock_guard g(l.lock);
            l.text = std::move(text), l.at = std::chrono::steady_clock::now();
        }
    }
    struct Board {
        std::deque<Inputs> frames; // frames first .. next - 1
        uint64_t first = 0, next = 0;
        bool known = false; // any set yet
        std::optional<uint64_t> hold_from, hold_until;
        Inputs held;
        uint64_t hold_last_until = 0; // (hold_from's last_frames: to there, the input before the hold)
        std::optional<Inputs> held_last; // (that input, once in)
        uint64_t wrong_pending = ~0ull; // (push's: a wrong guess found there, taken into wrong_ by settle)
        mutable uint64_t held_read_to = 0; // (the furthest frame read as held: hold_until's guesses)
        std::map<uint64_t, Inputs> guesses; // (rollback: frames read before they were set, as guessed)
        bool quiet = false; // (its player's machine not heard from for a while: guessed as far as the long window)
        struct Wrong {
            uint64_t first, last; // (a run of frames guessed wrong, one after another: one going back, most likely)
        };
        std::deque<Wrong> wrong; // (wrongs_since)
    };
    static constexpr uint64_t kWrongKept = 1200; // (frames: 20 s)
    static bool same(const Inputs& a, const Inputs& b) {
        return a.bank0 == b.bank0 && a.bank1 == b.bank1 && a.controls == b.controls && a.controls2 == b.controls2;
    }
    // A frame set: a guess of it checked (the lock held).
    void settle(Board& b, const Inputs& in) {
        if (const auto it = b.guesses.find(b.next); it != b.guesses.end()) {
            const bool held = b.hold_from && b.next >= *b.hold_from && (!b.hold_until || b.next < *b.hold_until);
            if (!held && !same(it->second, in)) {
                found_wrong(b.next, "a guess");
                // (tests, ROLLBACK_LOG: whose guess was wrong, and how far past it the game had guessed then)
                static const bool log = std::getenv("ROLLBACK_LOG") != nullptr;
                if (log)
                    std::printf("rollback: board %zu's frame %llu guessed wrong, guessed to %llu\n", static_cast<std::size_t>(&b - boards_.data()) + 1,
                                static_cast<unsigned long long>(b.next), static_cast<unsigned long long>(b.guesses.rbegin()->first));
                if (b.wrong.empty() || b.wrong.back().last + 1 != b.next) b.wrong.push_back({b.next, b.next});
                else b.wrong.back().last = b.next;
                while (b.wrong.size() > 1 && b.wrong.front().last + kWrongKept < b.next) b.wrong.pop_front();
            }
            b.guesses.erase(it);
        }
        push(b, in);
        found_wrong(std::exchange(b.wrong_pending, ~0ull), "a last-held frame (push)"); // (push's finding, a last-held frame guessed wrong)
    }
    static void push(Board& b, const Inputs& in) {
        if (!b.known) b.first = b.next;
        b.known = true;
        b.frames.push_back(in);
        ++b.next;
        // (the input before a hold's last-held frames come now: what was guessed for those frames checked against it)
        if (b.hold_from && b.next == *b.hold_from && b.hold_last_until > *b.hold_from) {
            b.held_last = in;
            for (auto it = b.guesses.lower_bound(*b.hold_from); it != b.guesses.end() && it->first < b.hold_last_until;) {
                if (!same(it->second, in)) b.wrong_pending = std::min(b.wrong_pending, it->first);
                it = b.guesses.erase(it);
            }
        }
    }
    // A held frame's inputs (`frame` in the hold): the input before the hold for its last-held frames (nothing while that
    // isn't in), else the held ones. (Kept as it was set or came, held_last: read from the frames at each read, it was gone
    // once the table let old frames go, and a vanished host's board waited for good, spectate-tests migrate, 2026-11-29)
    static std::optional<Inputs> held_at(const Board& b, uint64_t frame) {
        if (frame < b.hold_last_until) return b.held_last;
        return b.held;
    }
    static std::optional<Inputs> raw(const Board& b, uint64_t frame) {
        if (!b.known || frame >= b.next || frame < b.first) return std::nullopt;
        return b.frames[static_cast<std::size_t>(frame - b.first)];
    }
    static std::optional<Inputs> find(const Board& b, uint64_t frame) {
        if (b.hold_from && frame >= *b.hold_from && (!b.hold_until || frame < *b.hold_until)) {
            const auto in = held_at(b, frame);
            if (in) b.held_read_to = std::max(b.held_read_to, frame);
            return in;
        }
        return raw(b, frame);
    }

    mutable std::mutex lock_;
    std::condition_variable changed_;
    std::vector<Board> boards_;
    bool closed_ = false;
    uint64_t wrong_ = ~0ull; // (rollback: the first frame guessed wrong, or asked to run again)
    uint64_t guessed_ = ~0ull, again_ = ~0ull; // (of those: the first by a guess found wrong, and by run_again_from)
    std::multiset<uint64_t> packets_guessed_; // (packet_guessed: the frames of packets guessed, not yet confirmed)
    bool packet_guessed_through(uint64_t frame) const { return !packets_guessed_.empty() && *packets_guessed_.begin() <= frame; }
};

} // namespace tools
