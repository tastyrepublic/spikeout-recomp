// Rollback switched off in play, safely: a player stepping aside (docs/slow-players.md, step 7) or whose cabinet is not
// taken after all watches from there, every frame run on inputs that are in, no history kept (rollback_from ~0). Switched
// off at once, the frames just run on guesses were left as they were: a guess among them found wrong a moment later had
// nothing to go back for it until rollback came on again, its frame long let go by then: "frame 6943 guessed wrong, too
// far back to go (at 7233)", out of step for good (net-cases g38e, 3 players, 2026-12-13). So: no new guesses from a few
// frames on, the history kept and gone back in as before, until every guess made is settled; then off.
// The window and gamerun the same (tools/net_frame.hpp, rollback_ended).
#pragma once

#include <atomic>
#include <cstdint>

namespace tools {

struct RollbackEnd {
    static constexpr uint64_t kNone = ~0ull;
    // (the boards meet after each frame: as this machine's own board ends frame F another may be in F + 1, its inputs
    // read as a guess already. From F + 3 none has: as net_frame::kCatchUpRollbackAhead)
    static constexpr uint64_t kAhead = 3;
    // (a guess never settled (a packet guessed whose machine has gone) doesn't keep this machine from watching for good)
    static constexpr uint64_t kMost = 600;

    enum class Step { none, waiting, done, gave_up };

    void begin(uint64_t frame) {
        if (at_.load() == kNone) at_ = frame + kAhead;
    }
    bool ending() const { return at_.load() != kNone; }
    uint64_t at() const { return at_.load(); }
    // Whether `frame`'s inputs may be guessed still (any board's thread).
    bool may_guess(uint64_t frame) const { return frame < at_.load(); }
    // At the end of this machine's own board's `frame`; `settled`: whether a frame is final here (rollback::Linked::
    // settled: every input of it in, none guessed wrong, not being run again). done, gave_up: once, ended.
    template <class Settled>
    Step frame_end(uint64_t frame, Settled settled) {
        const uint64_t at = at_.load();
        if (at == kNone) return Step::none;
        if (frame < at) return Step::waiting;
        if (settled(at)) {
            at_ = kNone;
            return Step::done;
        }
        if (frame < at + kMost) return Step::waiting;
        at_ = kNone;
        return Step::gave_up;
    }
    void clear() { at_ = kNone; } // (a new game, or run on from another state)

private:
    std::atomic<uint64_t> at_{kNone}; // (the first frame not guessed)
};

} // namespace tools
