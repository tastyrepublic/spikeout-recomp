// The pace of a reliable channel, kept in step with the line (docs/sending.md, "The design"): the line's speed and
// how long our datagrams wait in its queues, measured many times a frame, the pace kept under the speed so the queue
// stays empty and a player's buttons never wait behind our own transfers.
//
// Measures: every datagram to the other machine carries our clock (on_sent: and how many bytes we'd sent to it by
// then); every one back the newest of ours it had and its own clock when that came (on_echo). From them:
// - the queue: their clock at the arrival less ours at the sending is the clocks' offset plus the way plus the queue;
//   the least over 10 s is the offset plus the way, the rest the queue (no clocks need to agree). The least over the
//   last 30 ms is taken, so jitter and a Wi-Fi line's bunching (some datagrams delayed, the next not) aren't a queue;
// - the line's speed, as it arrives: the bytes sent between two datagrams ~80 ms apart at their end over the time
//   between their arrivals there (their clock: acknowledgements bunching on the way back change nothing). While a queue
//   stands, that is the line's speed itself.
// The pace:
// - start: from `start`, half as much again each round trip while the queue (its newest sample) stays under 4 ms, the
//   bytes arrive as fast as they were sent, and there's more to send than it lets out; then the queue drained at half
//   the line's speed;
// - 90% of the line's speed (a tenth kept for the buttons and others' traffic); the queue past 5 ms (a third of a frame):
//   the line's speed taken as what is arriving now (it has slowed: a mobile line, another upload) and 75% of it until
//   the queue is under 2 ms (half while it's over 10, a quarter while a sample is past 24 ms: the line fell);
// - more to send and no queue (under 1 ms) for a whole round trip: the line's speed taken 3% higher (a line faster than the start
//   found, or one grown faster, climbed to in a second or two; overshooting by 3% of a round trip at most, which the
//   queue's rule then finds). No probes (BBR's 125% for a round trip queued up to a quarter of it: 10 ms and more).
// - a noisy line (jitter delivered in order: Wi-Fi, mobile): a drain whose queue stops falling has found the line's own
//   noise, taken off the queue for 10 s; there the pace climbs while no queue shows past the noise, faster the longer it
//   climbs, and with noise past 10 ms the line's speed is lowered only once the bytes arrive slower than they went
//   (update, trusted).
// - a delay that jumped (another route, a busy Wi-Fi) isn't a queue of ours: no pace drains it. The line's speed is taken
//   from what arrives only where that says something of it (telling): what comes as fast as it went, few buttons or our
//   own drain's pace, is our sending, not the line. A drain whose queue stands still then has found the new way: taken
//   as the least delay at once (not after the 10 s), the start again from a careful speed (restart).
// - a send begun after a rest, this machine's others having grown meanwhile (`others`): the speed known before the rest
//   isn't all free any more: from it less what they took since (a quarter at least), the start again under half (resume).
// - nothing coming back: never faster without a fresh measure (no news read as "no queue", and the pace climbed to its
//   most on a way gone dead: issue 52), and once pieces sent have had no answer at all for a second (four round trips
//   on a far line), kLeast only, enough to find the way back; at its first answer the speed last measured (unanswered).
#pragma once

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <deque>

namespace net {

class LinePace {
public:
    using Clock = std::chrono::steady_clock;
    // (ms: a queue past kQueueHigh acted on, under kQueueLow drained, under kQueueEmpty empty enough to climb; the start
    // stops at kQueueStart's newest sample; past kFlood one sample is enough, more than jitter or bunching give)
    static constexpr double kQueueHigh = 5, kQueueLow = 2, kQueueEmpty = 1, kQueueStart = 4, kFlood = 24;
    static constexpr double kCruise = 0.9, kDrain = 0.75, kDrainHard = 0.5, kDrainFlood = 0.25, kClimb = 1.03;
    static constexpr double kLeast = 16e3; // (bytes a second: never below, a channel must still move)
    static constexpr double kClimbMost = 1.25;
    static constexpr int32_t kFullSpanUs = 300000;
    static constexpr double kFull = 0.9;
    static constexpr double kNoiseMost = 50; // (ms)
    static constexpr double kStartShared = 1.2; // (a round's growth in a start beside others: resume)
    static constexpr double kShare = 0.6; // (of the line's known speed: arriving faster than that, it is the line's)
    static constexpr double kRestartLeast = 256e3, kRestartMost = 500e3; // (bytes a second: the start again after a delay's jump)
    static constexpr int kStuckMs = 1000, kStuckRounds = 4; // (no answer this long, or four round trips: stuck)

    LinePace() = default;
    LinePace(double start, double most) : rate_(start), most_(most) {}
    // (tests: a delay's jump taken for a full line, as before 2026-12-13)
    void set_old_jump(bool on) { old_jump_ = on; }

    // A datagram to it: our clock written in it, and its size.
    void on_sent(uint32_t stamp, std::size_t bytes) {
        sent_bytes_ += bytes + 28;
        sent_.push_back({stamp, sent_bytes_});
        while (sent_.size() > 4096) sent_.pop_front();
    }
    // One of ours (`stamp`) came at `arrival` (their clock, microseconds).
    void on_echo(uint32_t stamp, uint32_t arrival, Clock::time_point now) {
        delay(arrival - stamp, now);
        // (the bytes we'd sent by then: ours written in order, so found from the back)
        uint64_t by = 0;
        bool found = false;
        for (auto it = sent_.rbegin(); it != sent_.rend(); ++it)
            if (it->first == stamp) {
                by = it->second, found = true;
                break;
            } else if (static_cast<int32_t>(it->first - stamp) < 0)
                break;
        if (!found) return;
        arrivals_.push_back({arrival, stamp, by});
        long_.push_back({arrival, stamp, by}); // (the oldest kept at least kFullSpanUs back)
        while (long_.size() > 2 && static_cast<int32_t>(arrival - long_[1].arrival) >= kFullSpanUs) long_.pop_front();
        while (arrivals_.size() > 1 && static_cast<int32_t>(arrival - arrivals_[1].arrival) >= 80000) arrivals_.pop_front();
        const Arrival& then = arrivals_.front();
        const int32_t us = static_cast<int32_t>(arrival - then.arrival), sent_us = static_cast<int32_t>(stamp - then.stamp);
        if (us >= 60000 && by > then.by) {
            // (and how fast those same bytes were sent: more sent than arrives, the line is full)
            arriving_ = static_cast<double>(by - then.by) * 1e6 / us, arriving_at_ = now;
            sending_ = sent_us > 0 ? static_cast<double>(by - then.by) * 1e6 / sent_us : arriving_;
            line_ = std::max(line_, arriving_);
        }
    }
    void on_rtt(int ms) {
        if (ms > 0) rtt_ms_ = ms;
    }
    // Before each turn: whether pieces sent wait for their acknowledgement, none come since the last turn. (Its own call,
    // not update's: a bool there beside `others`, a double, is taken for the other with no word from the compiler.)
    void unanswered(bool none) { unanswered_ = none; }
    // Each turn: `wanted` (more waited to go than the pace let out since the last turn); `others`: what this machine's
    // other channels with something to send are paced at together (bytes a second; the same uplink carries them).
    void update(Clock::time_point now, bool wanted, double others = 0) {
        if (phase_at_ == Clock::time_point{}) round_at_ = phase_at_ = now;
        if (wanted && idle_ && others > others_then_ && !old_jump_) resume(others - others_then_, now);
        if (!unanswered_ || answered_at_ == Clock::time_point{}) answered_at_ = now;
        unanswered_ = false; // (said again before each turn)
        stuck_ = now - answered_at_ >= std::chrono::milliseconds(std::max(kStuckMs, kStuckRounds * rtt_ms_));
        wanted_ = wanted_ || wanted;
        if (wanted) wanted_at_ = now, others_then_ = others;
        const bool fresh = delay_at_ != Clock::time_point{} && now - delay_at_ < std::chrono::milliseconds(250);
        // (growth needs a fresh measure, but for a channel's first moments, before any has come: held back there too, a far
        // player's (250 ms) transfers began a round trip's growth lower, 2.4 s for a board in place of 2.1)
        const bool may_grow = !stuck_ && (fresh || delay_at_ == Clock::time_point{});
        const auto round = std::chrono::milliseconds(std::max(20, rtt_ms_));
        // (the line's own noise taken off: a jittery line delivering in order (Wi-Fi, mobile) holds each datagram behind
        // a late one, which reads as a queue that no pace drains: the pace stayed under the line, each drain taking its own
        // pace for the line's speed (a 1.6 MB state at 55 KB/s on an 8 MB/s Wi-Fi with 30 ms of jitter, the room stood
        // 30 s: net-cases g35o/g36o, 2026-12-05). Learned only where a drain stops draining: our queue falls all through a
        // drain (at a quarter of the line or more), so a queue whose least is flat for two round trips (100 ms at least) in
        // a drain of four (200 ms at least), and never past 50 ms (a line that fell: rate-drop's queue rose to 265 ms), is
        // the line's own: taken off up to where it reaches less the threshold, so the queue counts once past the noise. A
        // clean line's drains always empty its queue: nothing learned, the pace as before. Kept 10 s, as the way's least. Tried before: WebRTC's adaptive threshold (half the
        // samples' spread, or the queue measured while idle): our own pacing spreads them too, and on clean lines a
        // standing queue of 8-10 ms came back; the noise learned from every drain: clean lines' queues hidden, 2026-12-05)
        if (noise_ > 0 && now - noise_at_ > std::chrono::seconds(10)) noise_ = 0;
        idle_ = wanted_at_ == Clock::time_point{} || now - wanted_at_ > std::max(2 * round, std::chrono::milliseconds(300));
        const double q = fresh ? std::max(0.0, queue_ms_ - noise_) : 0.0;
        // (the newest sample alone: in the start, where the pace grows each round, and past 24 ms anywhere, more than
        // jitter or a Wi-Fi line's bunching give, acted on without the 30 ms's wait)
        const double raw = fresh ? std::max(0.0, raw_queue_ms_ - noise_) : 0.0;
        const bool flooded = raw > kFlood;
        const bool measured = arriving_at_ != Clock::time_point{} && now - arriving_at_ < std::chrono::milliseconds(250);
        const bool round_over = now - round_at_ >= round;
        if (round_over) wanted_round_ = wanted_, wanted_ = false, round_at_ = now;
        switch (phase_) {
        case Phase::start:
            // (out once our datagrams queue, or less arrives than we send: the line's speed reached)
            // (less arriving judged at each round's end, two rounds running: a Wi-Fi line's bunched arrivals can look
            // slow for one, and the start stopped at a quarter of a 2 MB/s line)
            if (round_over) short_rounds_ = measured && arriving_ < 0.8 * sending_ ? short_rounds_ + 1 : 0;
            if (line_ > 0 && (raw >= kQueueStart || short_rounds_ >= 2)) {
                enter(Phase::drain, now);
                if (measured && telling()) line_ = arriving_;
            } else if (round_over && wanted_round_ && may_grow)
                rate_ = std::min(most_, rate_ * (shared_ ? kStartShared : 1.5));
            break;
        case Phase::drain:
            unsure_ = !old_jump_ && (!measured || !telling());
            if (fresh && q < drain_least_ - 1) drain_least_ = drain_most_ = q, drain_least_at_ = now;
            else if (fresh) drain_most_ = std::max(drain_most_, q);
            // (a drain's queue neither falling nor growing, and nothing of ours in it: the way itself is longer now)
            if (fresh) {
                flat_least_ = std::min(flat_least_, q), flat_most_ = std::max(flat_most_, q);
                if (flat_most_ - flat_least_ > kQueueHigh) flat_least_ = flat_most_ = q, flat_at_ = now;
            }
            if (!old_jump_ && q >= kQueueLow && fresh && now - phase_at_ >= std::max(4 * round, std::chrono::milliseconds(200)) &&
                (now - flat_at_ >= std::max(2 * round, std::chrono::milliseconds(100)) ||
                 (now - drain_least_at_ >= std::max(2 * round, std::chrono::milliseconds(100)) && drain_most_ > kNoiseMost &&
                  drain_most_ - drain_least_ <= kNoiseMost))) {
                restart(now);
                break;
            }
            if (q >= kQueueLow && fresh && now - phase_at_ >= std::max(4 * round, std::chrono::milliseconds(200)) &&
                now - drain_least_at_ >= std::max(2 * round, std::chrono::milliseconds(100)) && drain_most_ <= kNoiseMost) {
                noise_ = std::min(kNoiseMost, noise_ + std::max(drain_least_, drain_most_ - kQueueHigh)), noise_at_ = now;
                enter(Phase::cruise, now);
            } else if (q < kQueueLow)
                enter(Phase::cruise, now);
            else if (measured && (q > kQueueHigh || flooded) && trusted() && telling()) line_ = std::min(line_, arriving_); // (the queue standing: what arrives is the line)
            break;
        case Phase::cruise:
            if (q > kQueueHigh || flooded) {
                enter(Phase::drain, now);
                if (measured && trusted() && telling()) line_ = std::min(line_, arriving_);
            } else if (round_over && wanted_round_ && may_grow && q < (noise_ > 0 ? kQueueHigh : kQueueEmpty)) {
                // (more to send, no queue for a round: the line may carry more; 3% a round. On a noisy line, no queue past
                // its noise, and a little more each four rounds running, a quarter at most: its start stopped at the
                // noise, far under the line, which is reached in a second or so, not in six)
                line_ = std::min(most_, line_ * (noise_ > 0 ? std::min(kClimbMost, std::pow(kClimb, 1 + climbs_ / 4.0)) : kClimb));
                ++climbs_;
            } else if (round_over)
                climbs_ = 0;
            break;
        }
        if (phase_ != Phase::start && line_ > 0) {
            const double gain = phase_ == Phase::drain ? (flooded ? kDrainFlood : q > 2 * kQueueHigh || drain_hard_ ? kDrainHard : kDrain)
                                                       : kCruise;
            rate_ = std::clamp(gain * line_, kLeast, most_);
            if (phase_ == Phase::drain && unsure_) rate_ = std::min(rate_, restart_rate());
        }
    }
    double rate() const { return stuck_ ? std::min(rate_, kLeast) : rate_; }
    bool stuck() const { return stuck_; }
    // (something waited to go within the last two round trips, 300 ms at least)
    bool busy() const { return !idle_; }
    double line() const { return line_; }
    double queue_ms() const { return queue_ms_; }
    double noise_ms() const { return noise_; }
    const char* phase() const {
        if (stuck_) return "no answer";
        switch (phase_) {
        case Phase::start: return "start";
        case Phase::drain: return "drain";
        case Phase::cruise: return "cruise";
        }
        return "?";
    }

private:
    enum class Phase { start, drain, cruise };
    static bool less(uint32_t a, uint32_t b) { return static_cast<int32_t>(a - b) < 0; }
    // (what arrives taken for the line's speed while a queue stands: always, but on a line whose noise is past twice the
    // queue's threshold only once the line is full too, the same bytes over the newest kFullSpanUs arriving under kFull of
    // the speed they went at. Its noise rises with the pace, what arrives over 80 ms swings with it, and the queue's level
    // tells little: taken as the line at each drain, the pace fell to a fifth and climbed back, again and again. A
    // queue's growth is what shows there (WebRTC's delay trend, as bytes))
    bool trusted() const {
        if (noise_ < 2 * kQueueHigh) return true;
        if (long_.size() < 2) return false;
        const Arrival& last = long_.back();
        const Arrival& first = long_.front();
        const int32_t us = static_cast<int32_t>(last.arrival - first.arrival), sent_us = static_cast<int32_t>(last.stamp - first.stamp);
        if (us < kFullSpanUs || last.by <= first.by) return false;
        return sent_us <= 0 || static_cast<double>(sent_us) < kFull * us; // (came slower: took longer)
    }
    // (whether what arrives tells the line's speed: slower than it went, the line is full; faster, a queue coming out at
    // the line's own speed. As fast as it went: only how little we send. The game's buttons alone, ~30 KB/s, as the delay
    // rose 70 ms: the line's speed taken as those, the pace at its least for 10 s; the state a one-board machine asked
    // for at a coin then came 190 frames late and the room stood 8-9 s: net-window-matrix one,every, 2026-12-13.
    // Nor anything while nothing has waited to go for two round trips: too little sent to fill a line.)
    bool telling() const {
        if (old_jump_) return true;
        if (idle_) return false;
        return arriving_ > kShare * line_ || arriving_ < kFull * sending_ || arriving_ > 1.15 * sending_;
    }
    double restart_rate() const { return std::clamp(std::max(line_, drain_line_) / 4, kRestartLeast, kRestartMost); }
    void restart(Clock::time_point now) {
        // (the least delay: what this drain came down to, from the newest samples; the older ones were another way)
        uint32_t least = recent_.front().second;
        for (const auto& s : recent_)
            if (less(s.second, least)) least = s.second;
        bins_.assign(1, {least, std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count()});
        queue_ms_ = raw_queue_ms_ = 0, noise_ = 0, short_rounds_ = 0, unsure_ = false;
        rate_ = restart_rate();
        enter(Phase::start, now);
    }
    // (three players on 1 MB/s: one channel rested at 660 KB/s, the other grew to the whole line meanwhile, then both went:
    // half as much again as the line takes, the buttons 50-67 ms late: sending-matrix three, 2026-12-14. Only what they
    // grew by: the line already shared between them, each small backup's send after the first began at a quarter of its
    // share, the board asked for 1.7 s on its way, net-cases g42o, 2026-12-14. And the start only where most of it went: its
    // share known, the start's half as much again at once filled the line, the buttons up to 40 ms late, three again)
    void resume(double grown, Clock::time_point now) {
        if (phase_ == Phase::start || line_ <= 0) return; // (its line not found yet: as it goes)
        const double before = line_;
        line_ = std::max({kLeast, line_ / 4, line_ - grown});
        rate_ = std::min(most_, line_), short_rounds_ = 0;
        const bool most_gone = line_ < before / 2;
        enter(most_gone ? Phase::start : Phase::cruise, now);
        shared_ = most_gone; // (the others fill the line: each step up is all queue until they give way)
    }
    void enter(Phase p, Clock::time_point now) {
        unsure_ = shared_ = false;
        if (p == Phase::drain) drain_line_ = line_, climbs_ = 0, drain_least_ = 1e9, drain_most_ = 0, drain_least_at_ = flat_at_ = now, flat_least_ = 1e9, flat_most_ = 0;
        drain_hard_ = phase_ == Phase::start && p == Phase::drain; // (the start's queue: drained at half)
        phase_ = p, phase_at_ = now;
    }
    void delay(uint32_t raw, Clock::time_point now) {
        // (the least over 10 s: ten 1-second bins)
        const int64_t bin = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
        if (bins_.empty() || bins_.back().second != bin) {
            bins_.push_back({raw, bin});
            while (bins_.size() > 10) bins_.pop_front();
        } else if (less(raw, bins_.back().first))
            bins_.back().first = raw;
        uint32_t base = bins_.front().first;
        for (const auto& b : bins_)
            if (less(b.first, base)) base = b.first;
        recent_.push_back({now, raw});
        while (!recent_.empty() && now - recent_.front().first > std::chrono::milliseconds(30)) recent_.pop_front();
        uint32_t least = recent_.front().second;
        for (const auto& s : recent_)
            if (less(s.second, least)) least = s.second;
        queue_ms_ = std::max(0.0, static_cast<int32_t>(least - base) / 1000.0);

        // (the start's: the least of the last three, so that one late sample (this machine busy a moment) doesn't end it)
        uint32_t last3 = raw;
        for (std::size_t i = recent_.size() >= 3 ? recent_.size() - 3 : 0; i < recent_.size(); ++i)
            if (less(recent_[i].second, last3)) last3 = recent_[i].second;
        raw_queue_ms_ = std::max(0.0, static_cast<int32_t>(last3 - base) / 1000.0);
        delay_at_ = now;
    }

    double rate_ = 256e3, most_ = 16e6, line_ = 0;
    int rtt_ms_ = 100;
    Phase phase_ = Phase::start;
    bool drain_hard_ = false;
    bool unsure_ = false;   // (this drain's queue may be no queue: what arrives says nothing of the line)
    bool idle_ = true;      // (nothing has waited to go for two round trips)
    bool shared_ = false;   // (this start is beside others' sending: resume)
    bool old_jump_ = false;
    double others_then_ = 0; // (update's `others` as this channel last had something waiting: what the line was shared with)
    bool stuck_ = false, unanswered_ = false;
    Clock::time_point answered_at_{};

    int short_rounds_ = 0;
    Clock::time_point phase_at_{}, round_at_{}, delay_at_{}, arriving_at_{}, wanted_at_{};
    bool wanted_ = false, wanted_round_ = false;
    std::deque<std::pair<uint32_t, int64_t>> bins_;
    std::deque<std::pair<Clock::time_point, uint32_t>> recent_;
    double queue_ms_ = 0, raw_queue_ms_ = 0;
    // (our clock in each datagram sent, and the bytes sent by then; their arrivals at the other end)
    uint64_t sent_bytes_ = 0;
    std::deque<std::pair<uint32_t, uint64_t>> sent_;
    struct Arrival {
        uint32_t arrival, stamp;
        uint64_t by;
    };
    std::deque<Arrival> arrivals_;
    std::deque<Arrival> long_; // (the newest 300 ms's and one more: trusted)
    // (the line's own noise in the queue, ms, and when learned; this drain's least queue and when it was set)
    double noise_ = 0, drain_least_ = 1e9, drain_most_ = 0;
    double flat_least_ = 1e9, flat_most_ = 0; // (since flat_at_, within kQueueHigh of each other)
    double drain_line_ = 0; // (the line's speed as this drain began)
    Clock::time_point noise_at_{}, drain_least_at_{}, flat_at_{};
    int climbs_ = 0;
    double arriving_ = 0, sending_ = 0;
};

// One way's timing on a channel: the newest clock of theirs we've had and when it came (our clock), sent back with
// ours on every datagram; the last of ours they sent back (each taken once).
struct OneWay {
    uint32_t their_stamp = 0, their_arrival = 0;
    bool have = false;
    uint32_t last_echo = 0;
    bool echoed = false;
};

} // namespace net
