// A network game's history, for the reports (tools/problem_report.hpp): a line every ten seconds (its speed, this PC's
// work, who it waits for, the links) and every change of how it runs, with why. What a player's "it got slow and wouldn't
// let me back" needs, and no bundle had (a 0.2.0-alpha report, 2026-12-10). In every bundle as history.txt, whole; and
// with each game's numbers, as a line of its own (kMostText bytes at most: the lobby takes 8192).
//
// About this PC only, seats by number, no names. Nothing is sent to the other players and nothing here changes how the
// game runs. A frame adds to three counters; the window's thread takes a sample a second; the PC's condition and the file
// are a thread of its own's.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace tools {

// How this PC is doing (tools/pc_condition.hpp); -1: not known.
struct PcCondition {
    int cpu = -1;    // the whole processor's use, percent (every program)
    int own = -1;    // this program's part of it, percent of the whole processor
    int clock = -1;  // its speed, percent of its base speed (Windows) or of its top speed (Linux); low under load: held down
    int saving = -1; // power saving on (1), off (0)
    int heat = -1;   // held down by heat: 0 not, 1 and up more and more (macOS)
};

} // namespace tools

namespace tools::history {

constexpr std::size_t kSeats = 4;
constexpr double kEvery = 10;               // (seconds a line)
constexpr double kStuckWatching = 30;       // (seconds watching, the seat wanted back: said once)
constexpr std::size_t kMostText = 7000;     // (bytes of a game's history sent)
constexpr double kHz = 57.524;              // (the arcade's frames a second)
constexpr double kFrameMs = 1000.0 / kHz;

// The game's frames, added up by its thread (the shown board's), taken every kEvery seconds.
struct FrameSums {
    std::atomic<uint64_t> work_us{0}, draw_us{0}, frames{0};
    void add(double work_ms, double draw_ms) {
        work_us.fetch_add(static_cast<uint64_t>(std::max(0.0, work_ms) * 1000), std::memory_order_relaxed);
        draw_us.fetch_add(static_cast<uint64_t>(std::max(0.0, draw_ms) * 1000), std::memory_order_relaxed);
        frames.fetch_add(1, std::memory_order_relaxed);
    }
};
inline FrameSums& frames() {
    static FrameSums f;
    return f;
}

// What the window sees now, once a second.
struct Sample {
    uint64_t frame = 0;                    // the shown board's
    uint64_t rerun = 0, sent = 0, got = 0; // totals so far: frames run again by rollback, bytes sent and received
    bool one_board = false, catching_up = false, watching = false, frame_skip = false, spectating = false;
    int delay = 0;
    std::array<int, kSeats> ping{-1, -1, -1, -1};
    int behind_seat = -1; // the player furthest behind this PC, if some frames behind (it waits for that one)
    int battery = -1;     // percent left, on battery (-1: plugged in, or none)
};

struct Row {
    double t = 0;                         // seconds into the game
    double speed = 0, work = 0, draw = 0; // of the arcade's; ms a frame
    std::string mode;
    int delay = 0, rerun = 0, sent = 0, got = 0; // (KB a second)
    std::array<int, kSeats> ping{-1, -1, -1, -1};
    int waits = -1, waits_share = 0; // the seat most waited for, and how much of the time (percent)
    int battery = -1;
    PcCondition pc;
};

// Why a game ran slow, in words: this PC's own work, the player it waits for, or not known. `waits` a seat from 0.
inline std::string why_slow(double speed, double work, int waits, int share) {
    if (speed >= 0.95) return "full speed";
    if (work >= kFrameMs) return "this PC is too slow";
    if (waits >= 0 && share >= 50) return "waiting for seat " + std::to_string(waits + 1);
    return "not this PC's work, the cause not known";
}

// A game as it ended (last-game.txt): the next one says it, the same room or not.
struct Last {
    std::string room, ended;
    int64_t began = 0, seconds = 0;
    bool watching = false;
};
inline std::string last_text(const Last& l) {
    return "room=" + l.room + "\nbegan=" + std::to_string(l.began) + "\nseconds=" + std::to_string(l.seconds) +
           "\nwatching=" + (l.watching ? "1" : "0") + "\nended=" + l.ended + "\n";
}
inline std::optional<Last> last_from(const std::string& text) {
    Last l;
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t nl = std::min(text.find('\n', at), text.size());
        const std::string line = text.substr(at, nl - at);
        at = nl + 1;
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "room") l.room = v;
        else if (k == "ended") l.ended = v;
        else if (k == "watching") l.watching = v == "1";
        else if (k == "began") l.began = std::strtoll(v.c_str(), nullptr, 10);
        else if (k == "seconds") l.seconds = std::strtoll(v.c_str(), nullptr, 10);
    }
    if (l.room.empty() || !l.began) return std::nullopt;
    return l;
}

namespace detail {
inline std::string quoted(const std::string& s) {
    std::string out = "\"";
    for (const char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        if (static_cast<unsigned char>(c) >= 0x20) out += c;
    }
    return out + "\"";
}
inline std::string number(double v, int digits) {
    char b[48];
    std::snprintf(b, sizeof b, "%.*f", digits, v);
    return b;
}
inline int64_t unix_now() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}
} // namespace detail

class History {
public:
    using Clock = std::chrono::steady_clock;
    static History& get() {
        static History* h = new History; // (never destroyed: a thread may still say something at the end; stop() ends its own)
        return *h;
    }
    History() = default;
    ~History() { stop(); }
    History(const History&) = delete;
    History& operator=(const History&) = delete;

    // The window's, once: `file` where the last game is kept (last-game.txt); `watch` starts a watch of this PC
    // (PcWatch, tools/pc_condition.hpp: its system headers kept out of here), on the history's own thread.
    using Watch = std::function<PcCondition()>;
    void start(const std::filesystem::path& file, std::function<Watch()> watch) {
        std::lock_guard guard(lock_);
        if (thread_.joinable()) return;
        file_ = file, watch_ = std::move(watch);
        std::ifstream in(file_, std::ios::binary);
        last_ = last_from({std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()});
        if (last_ && last_->ended.empty()) last_->ended = "the program stopped in it";
        stop_ = false;
        thread_ = std::thread([this] { run(); });
    }
    void stop() {
        {
            std::lock_guard guard(lock_);
            stop_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable()) thread_.join();
    }

    void game_began(const std::string& room, const Sample& s, Clock::time_point now = Clock::now()) {
        {
            std::lock_guard guard(lock_);
            rows_.clear(), events_.clear();
            on_ = true, began_ = now, frames_at_ = now, began_unix_ = detail::unix_now(), room_ = room, ended_.clear();
            previous_ = now_ = s;
            held_.fill(0), samples_ = 0;
            away_since_.reset(), away_s_ = 0, longest_away_ = 0, aways_ = 0, stuck_said_ = false;
            work_sum_ = 0, work_frames_ = 0, slow_rows_ = 0, slow_why_.clear();
            frames().work_us = 0, frames().draw_us = 0, frames().frames = 0;
            pc_ = {};
            before_ = last_; // (the game before this one, this run's or the run before's)
        }
        wake_.notify_all();
    }

    // Something that happened, with why: seats by number, no names. Any thread.
    void event(std::string text, Clock::time_point now = Clock::now()) {
        std::lock_guard guard(lock_);
        if (on_) add(std::move(text), now);
    }

    // What a sample found: the bundles the window saves for it.
    struct Found {
        bool went_watching = false, stuck_watching = false;
    };
    Found sample(const Sample& s, Clock::time_point now = Clock::now()) {
        std::lock_guard guard(lock_);
        Found found;
        if (!on_) return found;
        // (how it runs changed: said, whatever changed it)
        if (s.one_board != now_.one_board) add(s.one_board ? "one board from here" : "every board from here", now);
        if (s.frame_skip != now_.frame_skip) add(s.frame_skip ? "frame skip on" : "frame skip off", now);
        if (s.delay != now_.delay) add("input delay " + std::to_string(s.delay), now);
        if (s.catching_up != now_.catching_up && !away_since_ && !s.watching) add(s.catching_up ? "catching up" : "caught up", now);
        // (watching: from stepping aside, or joining too slow, until this PC plays again, whatever starts afresh between)
        if (s.watching && !s.spectating && !away_since_) {
            away_since_ = now, stuck_said_ = false, ++aways_;
            add("watching: this PC couldn't keep up, its seat kept", now);
            found.went_watching = true;
        } else if (away_since_ && !s.watching && !s.catching_up) {
            const double secs = std::chrono::duration<double>(now - *away_since_).count();
            away_s_ += secs, longest_away_ = std::max(longest_away_, secs);
            away_since_.reset();
            add("playing again after watching " + detail::number(secs, 0) + " s", now);
        }
        if (away_since_ && !stuck_said_ && std::chrono::duration<double>(now - *away_since_).count() >= kStuckWatching) {
            stuck_said_ = true, found.stuck_watching = true;
            add("still watching after " + detail::number(kStuckWatching, 0) + " s", now);
        }
        if (s.behind_seat >= 0 && s.behind_seat < static_cast<int>(kSeats)) ++held_[static_cast<std::size_t>(s.behind_seat)];
        ++samples_;
        now_ = s;
        if (std::chrono::duration<double>(now - frames_at_).count() >= kEvery) row(now);
        return found;
    }

    // The game over here: `why` ("left", "closed the game", ...).
    void game_ended(const std::string& why, Clock::time_point now = Clock::now()) {
        Last l;
        {
            std::lock_guard guard(lock_);
            if (!on_) return;
            add("the game ended here: " + why, now);
            ended_ = why;
            if (away_since_) {
                const double secs = std::chrono::duration<double>(now - *away_since_).count();
                away_s_ += secs, longest_away_ = std::max(longest_away_, secs);
            }
            on_ = false;
            l = as_last(now);
            last_ = l;
        }
        std::lock_guard file_guard(file_lock_);
        write(l);
    }

    // The last minute's reason, for a "slow" bundle: this PC's work, its drawing, who it waits for (of its slow lines, if
    // any: a minute half of it at full speed said neither).
    std::string lately(std::size_t lines = 6) const {
        std::lock_guard guard(lock_);
        if (rows_.empty()) return "not measured yet";
        double speed = 0, work = 0, draw = 0;
        std::array<int, kSeats> held{};
        const auto from = rows_.begin() + static_cast<std::ptrdiff_t>(rows_.size() > lines ? rows_.size() - lines : 0);
        const auto slow = [](const Row& r) { return r.speed < 0.95; };
        const bool any = std::any_of(from, rows_.end(), slow);
        std::size_t n = 0;
        for (auto r = from; r != rows_.end(); ++r) {
            if (any && !slow(*r)) continue;
            ++n;
            speed += r->speed, work += r->work, draw += r->draw;
            if (r->waits >= 0) held[static_cast<std::size_t>(r->waits)] += r->waits_share;
        }
        const double d = static_cast<double>(n);
        const auto most = std::max_element(held.begin(), held.end());
        const int seat = *most ? static_cast<int>(most - held.begin()) : -1, share = *most / static_cast<int>(n);
        std::string s = why_slow(speed / d, work / d, seat, share) + "; this PC's work " + detail::number(work / d, 1) +
                        " ms a frame (a frame is " + detail::number(kFrameMs, 1) + "), " + detail::number(draw / d, 1) + " of it drawing";
        if (seat >= 0) s += "; seat " + std::to_string(seat + 1) + " behind " + std::to_string(share) + "% of the time";
        return s;
    }

    // The whole of it (history.txt in a bundle). "" with no game yet.
    std::string text() const {
        std::lock_guard guard(lock_);
        if (began_unix_ == 0) return {};
        std::string out = "room " + room_ + "\n";
        if (before_) out += "the game before: " + before_text() + "\n";
        out += "seconds from this PC's start in the game; speed 1.00 is the arcade's; work and drawing in ms a frame (a frame is " +
               detail::number(kFrameMs, 1) + ")\n\n";
        std::size_t e = 0;
        for (const Row& r : rows_) {
            for (; e < events_.size() && events_[e].first <= r.t; ++e) out += event_line(e);
            out += line(r) + "\n";
        }
        for (; e < events_.size(); ++e) out += event_line(e);
        return out;
    }

    // With the game's numbers: the summary's fields, starting with a comma.
    std::string summary_json() const {
        std::lock_guard guard(lock_);
        std::string j = ",\"ended\":" + detail::quoted(ended_) + ",\"watching\":{\"times\":" + std::to_string(aways_) + ",\"seconds\":" +
                        detail::number(away_s_, 0) + ",\"longest\":" + detail::number(longest_away_, 0) + ",\"at_end\":" +
                        (away_since_ ? "true" : "false") + "}";
        j += ",\"work_ms\":" + detail::number(work_frames_ > 0 ? work_sum_ / work_frames_ : 0, 1) + ",\"slow_seconds\":" +
             std::to_string(slow_rows_ * static_cast<int>(kEvery)) + ",\"slow_why\":{";
        bool first = true;
        for (const auto& [why, n] : slow_why_) {
            j += (first ? "" : ",") + detail::quoted(why) + ":" + std::to_string(n * static_cast<int>(kEvery));
            first = false;
        }
        j += "}";
        if (before_)
            j += ",\"before\":{\"same_room\":" + std::string(before_->room == room_ ? "true" : "false") + ",\"room\":" +
                 detail::quoted(before_->room) + ",\"ended\":" + detail::quoted(before_->ended) + ",\"seconds\":" +
                 std::to_string(before_->seconds) + ",\"watching\":" + (before_->watching ? "true" : "false") + ",\"ago\":" +
                 std::to_string(ago()) + "}";
        return j;
    }

    // The lines and events as one JSON object, `head` its first fields ("\"version\":..."), at most kMostText bytes: a
    // long game's lines put together two by two until they fit, and of its events the first and the last kept.
    std::string json(const std::string& head) const {
        std::lock_guard guard(lock_);
        std::vector<Row> rows(rows_.begin(), rows_.end());
        std::vector<std::pair<double, std::string>> ev = events_;
        for (;;) {
            std::string j = "{\"kind\":\"history\"," + head +
                            ",\"columns\":[\"t\",\"speed\",\"work\",\"draw\",\"mode\",\"delay\",\"rerun\",\"sent\",\"got\",\"ping\","
                            "\"waits\",\"share\",\"cpu\",\"own\",\"clock\",\"saving\",\"heat\",\"battery\"],\"rows\":[";
            for (std::size_t i = 0; i < rows.size(); ++i) {
                const Row& r = rows[i];
                std::string ping;
                for (const int p : r.ping) ping += (ping.empty() ? "" : "/") + (p < 0 ? std::string("-") : std::to_string(p));
                j += (i ? ",[" : "[") + detail::number(r.t, 0) + "," + detail::number(r.speed, 2) + "," + detail::number(r.work, 1) + "," +
                     detail::number(r.draw, 1) + "," + detail::quoted(r.mode);
                for (const int v : {r.delay, r.rerun, r.sent, r.got}) j += "," + std::to_string(v);
                j += "," + detail::quoted(ping);
                for (const int v : {r.waits + 1, r.waits_share, r.pc.cpu, r.pc.own, r.pc.clock, r.pc.saving, r.pc.heat, r.battery})
                    j += "," + std::to_string(v);
                j += "]";
            }
            j += "],\"events\":[";
            for (std::size_t i = 0; i < ev.size(); ++i)
                j += (i ? ",[" : "[") + detail::number(ev[i].first, 0) + "," + detail::quoted(ev[i].second) + "]";
            j += "]}";
            if (j.size() <= kMostText) return j;
            std::size_t ev_bytes = 0;
            for (const auto& e : ev) ev_bytes += e.second.size() + 10;
            if ((ev_bytes > kMostText * 2 / 5 || rows.size() < 2) && !ev.empty())
                ev.erase(ev.begin() + static_cast<std::ptrdiff_t>(ev.size() / 4)); // (the first quarter's kept, and the last's)
            else if (rows.size() >= 2) halve(rows);
            else return j;
        }
    }

private:
    void add(std::string text, Clock::time_point now) {
        if (events_.size() >= 400) events_.erase(events_.begin() + 100); // (the first hundred, and the newest)
        events_.emplace_back(std::chrono::duration<double>(now - began_).count(), std::move(text));
    }
    void row(Clock::time_point now) {
        const double secs = std::chrono::duration<double>(now - frames_at_).count();
        const double work_us = static_cast<double>(frames().work_us.exchange(0)), draw_us = static_cast<double>(frames().draw_us.exchange(0)),
                     n = static_cast<double>(frames().frames.exchange(0));
        auto kb = [&](uint64_t to, uint64_t from) { return static_cast<int>(static_cast<double>(to >= from ? to - from : 0) / secs / 1024); };
        Row r;
        r.t = std::chrono::duration<double>(now - began_).count();
        // (a game put back to an earlier frame: no speed to say)
        r.speed = now_.frame >= previous_.frame ? static_cast<double>(now_.frame - previous_.frame) / secs / kHz : 0;
        if (n > 0) r.work = work_us / 1000 / n, r.draw = draw_us / 1000 / n;
        r.mode = now_.one_board ? "one" : "all";
        if (now_.spectating) r.mode += "+spectator";
        else if (now_.watching || away_since_) r.mode += "+watching";
        else if (now_.catching_up) r.mode += "+catching up";
        if (now_.frame_skip) r.mode += "+skip";
        r.delay = now_.delay, r.ping = now_.ping, r.battery = now_.battery, r.pc = pc_;
        r.rerun = static_cast<int>(now_.rerun >= previous_.rerun ? now_.rerun - previous_.rerun : now_.rerun); // (counted afresh: a new start)
        r.sent = kb(now_.sent, previous_.sent), r.got = kb(now_.got, previous_.got);
        const auto most = std::max_element(held_.begin(), held_.end());
        if (*most && samples_) r.waits = static_cast<int>(most - held_.begin()), r.waits_share = *most * 100 / samples_;
        work_sum_ += work_us / 1000, work_frames_ += n;
        if (r.speed < 0.95 && !now_.catching_up && !now_.spectating) ++slow_rows_, ++slow_why_[why_slow(r.speed, r.work, r.waits, r.waits_share)];
        if (rows_.size() >= 4000) rows_.pop_front(); // (11 hours)
        rows_.push_back(std::move(r));
        previous_ = now_, frames_at_ = now, held_.fill(0), samples_ = 0;
    }
    static void halve(std::vector<Row>& rows) {
        std::vector<Row> out;
        for (std::size_t i = 0; i < rows.size(); i += 2) {
            if (i + 1 == rows.size()) {
                out.push_back(rows[i]);
                break;
            }
            const Row &a = rows[i], &b = rows[i + 1];
            Row r = b;
            r.speed = (a.speed + b.speed) / 2, r.work = (a.work + b.work) / 2, r.draw = (a.draw + b.draw) / 2;
            r.rerun = a.rerun + b.rerun, r.sent = (a.sent + b.sent) / 2, r.got = std::max(a.got, b.got);
            if (a.waits_share > b.waits_share) r.waits = a.waits, r.waits_share = a.waits_share;
            r.pc.cpu = std::max(a.pc.cpu, b.pc.cpu);
            out.push_back(std::move(r));
        }
        rows = std::move(out);
    }
    static std::string line(const Row& r) {
        std::string s = detail::number(r.t, 0) + " s: speed " + detail::number(r.speed, 2) + ", work " + detail::number(r.work, 1) + " (drawing " +
                        detail::number(r.draw, 1) + "), boards " + r.mode + ", delay " + std::to_string(r.delay) + ", run again " +
                        std::to_string(r.rerun) + ", sent " + std::to_string(r.sent) + " KB/s, got " + std::to_string(r.got) + " KB/s, ping";
        for (const int p : r.ping) s += p < 0 ? std::string(" -") : " " + std::to_string(p);
        if (r.waits >= 0) s += ", seat " + std::to_string(r.waits + 1) + " behind " + std::to_string(r.waits_share) + "%";
        auto some = [&](const char* what, int v) {
            if (v >= 0) s += std::string(", ") + what + " " + std::to_string(v) + "%";
        };
        some("processor", r.pc.cpu), some("this game", r.pc.own), some("clock", r.pc.clock);
        if (r.pc.saving == 1) s += ", POWER SAVING";
        if (r.pc.heat > 0) s += ", HOT (" + std::to_string(r.pc.heat) + ")";
        some("ON BATTERY", r.battery);
        return s;
    }
    std::string event_line(std::size_t e) const { return "    " + detail::number(events_[e].first, 0) + " s: " + events_[e].second + "\n"; }
    int64_t ago() const { return std::max<int64_t>(0, began_unix_ - before_->began - before_->seconds); } // (before_ there)
    std::string before_text() const {
        return (before_->room == room_ ? std::string("this same room") : "another room (" + before_->room + ")") + ", " +
               std::to_string(before_->seconds) + " s of it" + (before_->watching ? ", watching at its end" : "") + ", ended: " +
               before_->ended + ", " + std::to_string(ago()) + " s before this one";
    }
    Last as_last(Clock::time_point now) const {
        return Last{room_, ended_, began_unix_, std::chrono::duration_cast<std::chrono::seconds>(now - began_).count(), away_since_.has_value()};
    }
    void write(const Last& l) const { // (file_lock_ held, lock_ not: the window's thread never waits on the disk)
        if (file_.empty()) return;
        std::ofstream out(file_, std::ios::binary | std::ios::trunc);
        out << last_text(l);
    }
    void run() {
        Watch watch; // (made on this thread as a game begins: opening Windows' counters takes a moment)
        std::unique_lock guard(lock_);
        for (;;) {
            if (!on_) {
                wake_.wait(guard, [&] { return stop_ || on_; });
                watch = nullptr; // (measured afresh)
            }
            if (stop_) return;
            guard.unlock();
            if (!watch) watch = watch_();
            const PcCondition c = watch();
            {
                std::lock_guard file_guard(file_lock_);
                std::optional<Last> l;
                {
                    std::lock_guard g(lock_);
                    if (on_) pc_ = c, l = as_last(Clock::now()); // (a game the program is ended in: how far it had got)
                }
                if (l) write(*l);
            }
            guard.lock();
            wake_.wait_for(guard, std::chrono::seconds(static_cast<int>(kEvery)), [&] { return stop_; });
        }
    }

    mutable std::mutex lock_;
    std::mutex file_lock_; // (taken before lock_)
    std::condition_variable wake_;
    std::thread thread_;
    std::filesystem::path file_;
    std::function<Watch()> watch_;
    bool stop_ = false, on_ = false;
    Clock::time_point began_{}, frames_at_{};
    int64_t began_unix_ = 0;
    std::string room_, ended_;
    Sample previous_, now_;
    std::deque<Row> rows_;
    std::vector<std::pair<double, std::string>> events_;
    std::array<int, kSeats> held_{};
    int samples_ = 0;
    PcCondition pc_;
    std::optional<Clock::time_point> away_since_;
    double away_s_ = 0, longest_away_ = 0;
    int aways_ = 0;
    bool stuck_said_ = false;
    double work_sum_ = 0, work_frames_ = 0;
    int slow_rows_ = 0;
    std::map<std::string, int> slow_why_;
    std::optional<Last> last_, before_;
};

// Something that happened, said as printf does: no names.
#if defined(__MINGW32__) && !defined(__clang__)
__attribute__((format(gnu_printf, 1, 2))) // (as one_board::say)
#elif defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 1, 2)))
#endif
inline void say(const char* format, ...) {
    char text[300];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof text, format, args);
    va_end(args);
    History::get().event(text);
}

} // namespace tools::history
