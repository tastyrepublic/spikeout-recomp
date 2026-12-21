// A simulated network line, for tests only (docs/sending.md, "How to test it"): this machine's upload and download as
// a real home line behaves, so that sending can be judged on one PC by what players would feel.
//
// Each datagram leaving goes through the upload: a router's queue in front of a line of a given speed (bytes wait in
// it; past its depth in milliseconds they're dropped, as a full router drops), then the way (its distance, jitter,
// losses), arriving in bunches if the line bunches (Wi-Fi and 4G deliver every 10-20 ms). Each datagram coming in goes
// through the download the same way. The speed may change over time (a mobile line), another program may be uploading
// at a steady rate (its share of the line taken) or filling the queue as a greedy upload does (a standing queue no
// sender of ours can empty).
//
// Off unless set: Session takes it from the environment (TestLine::from_env) or from Session::set_test_line (the
// bench, tools/netbench.cpp, several sessions with their own lines in one process).
#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace net {

struct TestLine {
    // The upload: bytes a second (0: no limit), the router's queue in front of it (ms of the line's speed), its
    // speed's changes ((seconds from the session's start, bytes a second), in order), another program's upload sharing
    // it (bytes a second, steady), and a standing queue another (greedy) upload keeps in the router (ms).
    double up_rate = 0, up_queue_ms = 1000;
    std::vector<std::pair<double, double>> up_steps;
    double up_cross = 0, up_greedy_ms = 0;
    // The download, the same.
    double down_rate = 0, down_queue_ms = 1000;
    std::vector<std::pair<double, double>> down_steps;
    // The way: ms each way ((seconds from, ms) steps for the way out, as SPIKEOUT_TEST_LATENCY always took), jitter
    // (each datagram 0-N ms more, kept in order) and a stall of spike_ms every spike_every_s seconds, losses (a share
    // lost at random; bursts: a burst starting with that chance, burst_len datagrams lost in a row), bunching (ms).
    std::vector<std::pair<double, double>> latency_out;
    double latency_in_ms = 0;
    double jitter_ms = 0, spike_ms = 0, spike_every_s = 0;
    double loss = 0, burst_loss = 0;
    int burst_len = 0;
    double bunch_ms = 0;
    // A way gone dead: from `from` to `to` (seconds from the session's start) nothing sent to that seat (0-3, at any of
    // its addresses; -1 every one) arrives, or with `route` only what goes the way it was on as the cut began (its other
    // routes as before: Impl::routes), everyone else's as before; and datagrams past `mtu` bytes lost from mtu_from on
    // (a route that takes only small ones).
    struct Cut {
        int seat;
        double from, to;
        bool route = false;
        mutable bool caught = false; // (route: the way, caught at the cut's first send)
        mutable uint32_t at_ip = 0;
        mutable uint16_t at_port = 0;
        mutable bool at_relayed = false;
    };
    std::vector<Cut> cuts;
    double mtu = 0, mtu_from = 0;
    double deaf_from = 0, deaf_to = 0; // (seconds: nothing that comes in is heard; with cut=0, this machine's internet gone)

    bool up_any() const {
        return up_rate > 0 || !up_steps.empty() || up_greedy_ms > 0 || !latency_out.empty() || jitter_ms > 0 || spike_ms > 0 ||
               loss > 0 || burst_loss > 0 || bunch_ms > 0;
    }
    bool down_any() const { return down_rate > 0 || !down_steps.empty() || latency_in_ms > 0; }

    // From the environment:
    // - SPIKEOUT_TEST_LINE=key=value,... with keys up, upqueue, upsteps (KB@S;KB@S...), cross, greedy, down, downqueue,
    //   downsteps, out (ms), outsteps (MS@S;MS@S...), in (ms), jitter, spike (ms@every s), loss (%), burst (% chance, then @length), bunch (ms).
    //   Speeds in KB/s (1024 bytes). cut=SEAT@FROM-TO;... (a seat from 1, 0 every one; seconds), route=SEAT@FROM-TO;... (only the way in use then), mtu=BYTES@FROM,
    //   deaf=FROM-TO (nothing comes in).
    // - The older switches, still taken: SPIKEOUT_TEST_LINK=KB[,LOSS] (the upload, a second's queue), SPIKEOUT_TEST_LATENCY
    //   =MS[,MS@SECONDS...], SPIKEOUT_TEST_LATENCY_IN=MS, SPIKEOUT_TEST_JITTER=MS[,SPIKE_MS@EVERY_S].
    static TestLine from_env() {
        TestLine l;
        if (const char* v = std::getenv("SPIKEOUT_TEST_LINK")) {
            char* end = nullptr;
            l.up_rate = std::strtod(v, &end) * 1024;
            if (*end == ',') l.loss = std::strtod(end + 1, nullptr) / 100;
        }
        if (const char* v = std::getenv("SPIKEOUT_TEST_LATENCY"))
            for (const char* p = v; *p;) {
                char* end = nullptr;
                const double ms = std::strtod(p, &end);
                if (end == p) break;
                double from = 0;
                if (*end == '@') from = std::strtod(end + 1, &end);
                l.latency_out.push_back({from, ms});
                if (*end != ',') break;
                p = end + 1;
            }
        if (const char* v = std::getenv("SPIKEOUT_TEST_LATENCY_IN")) l.latency_in_ms = std::atof(v);
        if (const char* v = std::getenv("SPIKEOUT_TEST_JITTER")) std::sscanf(v, "%lf,%lf@%lf", &l.jitter_ms, &l.spike_ms, &l.spike_every_s);
        if (const char* v = std::getenv("SPIKEOUT_TEST_LINE")) l.parse(v);
        return l;
    }
    // "key=value,..." (SPIKEOUT_TEST_LINE's form; netbench's lines too). False: a key not known (named in `bad`).
    bool parse(const std::string& text, std::string* bad = nullptr) {
        std::size_t at = 0;
        while (at < text.size()) {
            std::size_t end = text.find(',', at);
            if (end == std::string::npos) end = text.size();
            const std::string item = text.substr(at, end - at);
            at = end + 1;
            const std::size_t eq = item.find('=');
            if (eq == std::string::npos) continue;
            const std::string key = item.substr(0, eq), value = item.substr(eq + 1);
            const double x = std::atof(value.c_str());
            const auto steps = [&value] { // ("KB@S;KB@S")
                std::vector<std::pair<double, double>> out;
                std::size_t p = 0;
                while (p < value.size()) {
                    std::size_t e = value.find(';', p);
                    if (e == std::string::npos) e = value.size();
                    const std::string s = value.substr(p, e - p);
                    const std::size_t a = s.find('@');
                    out.push_back({a == std::string::npos ? 0.0 : std::atof(s.c_str() + a + 1), std::atof(s.c_str()) * 1024});
                    p = e + 1;
                }
                std::sort(out.begin(), out.end());
                return out;
            };
            if (key == "up") up_rate = x * 1024;
            else if (key == "upqueue") up_queue_ms = x;
            else if (key == "upsteps") up_steps = steps();
            else if (key == "cross") up_cross = x * 1024;
            else if (key == "greedy") up_greedy_ms = x;
            else if (key == "down") down_rate = x * 1024;
            else if (key == "downqueue") down_queue_ms = x;
            else if (key == "downsteps") down_steps = steps();
            else if (key == "out") latency_out = {{0.0, x}};
            else if (key == "outsteps") { // (MS@S;MS@S: steps() reads speeds, in KB)
                latency_out = steps();
                for (auto& s : latency_out) s.second /= 1024;
            }
            else if (key == "in") latency_in_ms = x;
            else if (key == "jitter") jitter_ms = x;
            else if (key == "spike") std::sscanf(value.c_str(), "%lf@%lf", &spike_ms, &spike_every_s);
            else if (key == "loss") loss = x / 100;
            else if (key == "burst") {
                double p = 0;
                int n = 0;
                std::sscanf(value.c_str(), "%lf@%d", &p, &n);
                burst_loss = p / 100, burst_len = n;
            } else if (key == "bunch") bunch_ms = x;
            else if (key == "mtu") std::sscanf(value.c_str(), "%lf@%lf", &mtu, &mtu_from);
            else if (key == "deaf") std::sscanf(value.c_str(), "%lf-%lf", &deaf_from, &deaf_to);
            else if (key == "cut" || key == "route") {
                for (std::size_t p = 0; p < value.size();) {
                    Cut c{0, 0, 1e9, key == "route"};
                    if (std::sscanf(value.c_str() + p, "%d@%lf-%lf", &c.seat, &c.from, &c.to) >= 2) --c.seat, cuts.push_back(c);
                    const std::size_t e = value.find(';', p);
                    if (e == std::string::npos) break;
                    p = e + 1;
                }
            }
            else {
                if (bad) *bad = key;
                return false;
            }
        }
        return true;
    }
};

// One direction of a simulated line: when each datagram arrives at the far end, or that it never does.
class LineSim {
public:
    using Clock = std::chrono::steady_clock;
    struct Direction {
        double rate = 0, queue_ms = 1000, cross = 0, greedy_ms = 0;
        std::vector<std::pair<double, double>> steps;
        std::vector<std::pair<double, double>> latency; // ((seconds from, ms))
        double jitter_ms = 0, spike_ms = 0, spike_every_s = 0, loss = 0, burst_loss = 0, bunch_ms = 0;
        int burst_len = 0;
        bool any() const {
            return rate > 0 || !steps.empty() || greedy_ms > 0 || !latency.empty() || jitter_ms > 0 || spike_ms > 0 || loss > 0 ||
                   burst_loss > 0 || bunch_ms > 0;
        }
    };
    static Direction up(const TestLine& l) {
        Direction d;
        d.rate = l.up_rate, d.queue_ms = l.up_queue_ms, d.cross = l.up_cross, d.greedy_ms = l.up_greedy_ms, d.steps = l.up_steps;
        d.latency = l.latency_out, d.jitter_ms = l.jitter_ms, d.spike_ms = l.spike_ms, d.spike_every_s = l.spike_every_s;
        d.loss = l.loss, d.burst_loss = l.burst_loss, d.burst_len = l.burst_len, d.bunch_ms = l.bunch_ms;
        return d;
    }
    static Direction down(const TestLine& l) {
        Direction d;
        d.rate = l.down_rate, d.queue_ms = l.down_queue_ms, d.steps = l.down_steps;
        if (l.latency_in_ms > 0) d.latency = {{0.0, l.latency_in_ms}};
        return d;
    }

    LineSim() = default;
    LineSim(Direction d, Clock::time_point epoch, uint32_t seed) : d_(std::move(d)), epoch_(epoch), random_(seed) {}
    bool any() const { return d_.any(); }

    // A datagram of `bytes` (UDP's and IP's 28 added here) handed to the line at `now`: when it comes out at the far
    // end, or nothing (dropped by the full queue, or lost on the way).
    std::optional<Clock::time_point> pass(std::size_t bytes, Clock::time_point now) {
        const double t = std::chrono::duration<double>(now - epoch_).count();
        const double wire = static_cast<double>(bytes + 28);
        Clock::time_point leaves = now;
        const double rate = rate_at(t);
        if (rate > 0) {
            // (the line's share left to us: another program's steady upload takes its own, never all)
            const double ours = std::max(rate * 0.05, rate - d_.cross);
            if (free_ < now) free_ = now;
            // (the router's queue: what's waiting ahead of this one, in time; past its depth, dropped)
            const double waiting_ms = std::chrono::duration<double, std::milli>(free_ - now).count();
            if (waiting_ms > d_.queue_ms) return std::nullopt;
            free_ += std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(wire / ours));
            leaves = free_; // (its last byte out of the router)
        }
        // (another program's greedy upload: a queue of its own kept standing in front of everything)
        leaves += std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(d_.greedy_ms));
        // Lost on the way: at random, or in a burst.
        if (burst_left_ > 0) {
            --burst_left_;
            return std::nullopt;
        }
        if (d_.burst_loss > 0 && uniform() < d_.burst_loss) {
            burst_left_ = std::max(0, d_.burst_len - 1);
            return std::nullopt;
        }
        if (d_.loss > 0 && uniform() < d_.loss) return std::nullopt;
        // The way: after the queue, not alongside it (a far line's queue adds to its distance; the old SPIKEOUT_TEST_LINK
        // with SPIKEOUT_TEST_LATENCY took the larger of the two, so a 70 ms queue on a 75 ms way added nothing).
        Clock::time_point arrives = leaves + ms(latency_at(t));
        if (d_.jitter_ms > 0) arrives += ms(uniform() * d_.jitter_ms);
        if (d_.spike_ms > 0 && d_.spike_every_s > 0) {
            const double phase = std::fmod(t, d_.spike_every_s);
            if (phase < d_.spike_ms / 1000) arrives = std::max(arrives, now + ms(d_.spike_ms - phase * 1000));
        }
        if (d_.bunch_ms > 0) { // (delivered at the next bunch's moment)
            const double at = std::chrono::duration<double, std::milli>(arrives - epoch_).count();
            arrives = epoch_ + ms(std::ceil(at / d_.bunch_ms) * d_.bunch_ms);
        }
        arrives = std::max(arrives, last_); // (in order, as one line delivers)
        last_ = arrives;
        return arrives;
    }

private:
    static Clock::duration ms(double v) { return std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(v)); }
    double uniform() { return std::uniform_real_distribution<double>(0, 1)(random_); }
    double rate_at(double t) const {
        double r = d_.rate;
        for (const auto& [from, v] : d_.steps)
            if (t >= from) r = v;
        return r;
    }
    double latency_at(double t) const {
        double v = 0;
        for (const auto& [from, ms] : d_.latency)
            if (t >= from) v = ms;
        return v;
    }
    Direction d_;
    Clock::time_point epoch_{};
    std::minstd_rand random_{12345};
    Clock::time_point free_{}, last_{};
    int burst_left_ = 0;
};

} // namespace net
