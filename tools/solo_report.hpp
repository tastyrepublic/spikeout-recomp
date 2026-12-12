// How fast the game runs played alone, for the reports (the owner, 2026-12-12: which iPads run it smoothly; before, only
// network games sent their numbers). One JSON object a run of the program, "kind":"solo": a line a minute played (speed,
// its slowest ten seconds, this device's work and drawing a frame, the frames shown, heat, battery, the render scale),
// kept in saves/outbox/ as it goes (an iPad's app is never closed, only stopped by the system), sent at the next start
// or as the app goes to the background, if the player said yes to it (settings send_reports 3). It may be sent more
// than once, longer each time: the same "session", the longest counts (tools/ipad-reports.ps1).
//
// No names, nothing of what was played. The menu open, fast forward, a state loaded: not counted. Nothing here changes
// how the game runs: a frame adds to three counters, the window's thread takes a sample a second, the device's condition
// and the file are a thread of its own's.
#pragma once

#include "game_history.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace tools::solo {

// The frames' work, added by the game's thread (apart from a network game's: tools/game_history.hpp).
inline history::FrameSums& frames() {
    static history::FrameSums f;
    return f;
}

// What the window sees now, once a second.
struct Sample {
    uint64_t frame = 0;      // the game's
    uint64_t shown = 0;      // the frames the window has shown, in all
    uint64_t pictures = 0;   // smooth motion's pictures drawn, in all (none with it off)
    int hz = 0;              // the display's refresh rate, as the system gives it
    bool playing = false;    // the game running at its pace, alone: no menu, no network game, no fast forward
    bool allowed = false;    // the player said yes
    int scale = 0;           // the 3D's render scale, as drawn
    int battery = -1;        // percent left, on battery (-1: plugged in, or none)
};

class Solo {
public:
    using Clock = std::chrono::steady_clock;
    using Watch = std::function<PcCondition()>;
    static constexpr std::size_t kMostRows = 60;

    Solo() = default;
    ~Solo() { stop(); }
    Solo(const Solo&) = delete;
    Solo& operator=(const Solo&) = delete;

    // `head`: the object's first fields ("\"version\":..."); `watch`: as History::start; `save` writes the file.
    void start(std::string head, std::function<Watch()> watch, std::function<void(const std::string&)> save) {
        std::lock_guard guard(lock_);
        if (thread_.joinable()) return;
        head_ = std::move(head), watch_ = std::move(watch), save_ = std::move(save);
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

    void sample(const Sample& s, Clock::time_point now = Clock::now()) {
        const double work = static_cast<double>(frames().work_us.exchange(0)) / 1000, draw = static_cast<double>(frames().draw_us.exchange(0)) / 1000,
                     n = static_cast<double>(frames().frames.exchange(0));
        std::lock_guard guard(lock_);
        const double secs = std::chrono::duration<double>(now - at_).count();
        const Sample was = std::exchange(last_, s);
        at_ = now;
        playing_ = s.playing && s.allowed;
        // (a second played from end to end: not the first after the menu or the background, nor one the frames jumped in,
        // a state loaded)
        if (!playing_ || !was.playing || !was.allowed || secs < 0.5 || secs > 5 || s.frame < was.frame || s.shown < was.shown) return;
        const double ran = static_cast<double>(s.frame - was.frame);
        if (ran > 2 * secs * history::kHz) return;
        ten_.add(secs, ran);
        minute_.secs += secs, minute_.ran += ran, minute_.shown += static_cast<double>(s.shown - was.shown);
        if (s.pictures >= was.pictures) minute_.pictures += static_cast<double>(s.pictures - was.pictures);
        minute_.work += work, minute_.draw += draw, minute_.n += n;
        if (ten_.secs >= 10) {
            const double speed = ten_.ran / ten_.secs / history::kHz;
            minute_.slowest = std::min(minute_.slowest, speed);
            ++tens_, slow_tens_ += speed < 0.95;
            ten_ = {};
        }
        if (minute_.secs >= 60) row();
    }

    double seconds() const {
        std::lock_guard guard(lock_);
        return played_;
    }
    // The minutes so far written now (the app going to the background: its thread may not run again).
    void flush() {
        std::string text;
        std::function<void(const std::string&)> save;
        {
            std::lock_guard guard(lock_);
            if (!changed_) return;
            changed_ = false, text = text_(), save = save_;
        }
        std::lock_guard file_guard(file_lock_);
        if (save) save(text);
    }
    std::string json() const {
        std::lock_guard guard(lock_);
        return text_();
    }

private:
    struct Ten {
        double secs = 0, ran = 0;
        void add(double s, double r) { secs += s, ran += r; }
    };
    struct Minute {
        double secs = 0, ran = 0, shown = 0, pictures = 0, work = 0, draw = 0, n = 0, slowest = 9;
    };
    struct Row {
        // (shown: the game's frames a second the window showed; pictures: smooth motion's, 0 with it off)
        double t = 0, speed = 0, slowest = 0, work = 0, draw = 0, shown = 0, pictures = 0;
        int scale = 0, battery = -1, hz = 0;
        PcCondition pc;
    };

    void row() {
        played_ += minute_.secs;
        Row r;
        r.t = played_, r.speed = minute_.ran / minute_.secs / history::kHz, r.slowest = std::min(minute_.slowest, 9.0);
        if (minute_.n > 0) r.work = minute_.work / minute_.n, r.draw = minute_.draw / minute_.n;
        r.shown = minute_.shown / minute_.secs, r.pictures = minute_.pictures / minute_.secs;
        r.hz = last_.hz, r.scale = last_.scale, r.battery = last_.battery, r.pc = pc_;
        work_most_ = std::max(work_most_, r.work), heat_most_ = std::max(heat_most_, r.pc.heat);
        work_sum_ += minute_.work, work_n_ += minute_.n, ran_ += minute_.ran, shown_ += minute_.shown;
        rows_.push_back(r);
        minute_ = {}, ten_ = {};
        changed_ = true;
        if (rows_.size() > kMostRows) halve();
    }
    // (a long run: its lines two by two, the slower ten seconds and the hotter kept; not two scales put together)
    void halve() {
        std::vector<Row> out;
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            if (i + 1 == rows_.size() || rows_[i].scale != rows_[i + 1].scale) {
                out.push_back(rows_[i]);
                continue;
            }
            const Row& a = rows_[i];
            Row r = rows_[++i];
            r.speed = (a.speed + r.speed) / 2, r.work = (a.work + r.work) / 2, r.draw = (a.draw + r.draw) / 2, r.shown = (a.shown + r.shown) / 2,
            r.pictures = (a.pictures + r.pictures) / 2;
            r.slowest = std::min(a.slowest, r.slowest), r.pc.heat = std::max(a.pc.heat, r.pc.heat);
            out.push_back(r);
        }
        if (out.size() > kMostRows) out.erase(out.begin() + 1); // (the scale changed every minute: the first and the newest)
        rows_ = std::move(out);
    }
    std::string text_() const { // (lock_ held)
        using history::detail::number;
        std::string j = "{\"kind\":\"solo\"," + head_ + ",\"seconds\":" + number(played_, 0) + ",\"speed\":" +
                        number(played_ > 0 ? ran_ / played_ / history::kHz : 0, 3) + ",\"shown\":" + number(played_ > 0 ? shown_ / played_ : 0, 1) +
                        ",\"work_ms\":" + number(work_n_ > 0 ? work_sum_ / work_n_ : 0, 1) + ",\"work_most_ms\":" + number(work_most_, 1) +
                        ",\"tens\":" + std::to_string(tens_) + ",\"slow_tens\":" + std::to_string(slow_tens_) + ",\"heat_most\":" +
                        std::to_string(heat_most_) +
                        ",\"columns\":[\"t\",\"speed\",\"slowest\",\"work\",\"draw\",\"shown\",\"scale\",\"cpu\",\"own\",\"clock\",\"saving\",\"heat\",\"battery\",\"pictures\",\"hz\"],\"rows\":[";
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            const Row& r = rows_[i];
            j += (i ? ",[" : "[") + number(r.t, 0) + "," + number(r.speed, 2) + "," + number(r.slowest, 2) + "," + number(r.work, 1) + "," +
                 number(r.draw, 1) + "," + number(r.shown, 1);
            for (const int v : {r.scale, r.pc.cpu, r.pc.own, r.pc.clock, r.pc.saving, r.pc.heat, r.battery}) j += "," + std::to_string(v);
            j += "," + number(r.pictures, 0) + "," + std::to_string(r.hz) + "]";
        }
        return j + "]}";
    }
    void run() {
        Watch watch; // (made on this thread, once a game is played: opening Windows' counters takes a moment)
        std::unique_lock guard(lock_);
        while (!wake_.wait_for(guard, std::chrono::seconds(10), [&] { return stop_; })) {
            if (playing_) {
                guard.unlock();
                if (!watch) watch = watch_();
                const PcCondition c = watch();
                guard.lock();
                pc_ = c;
            }
            guard.unlock();
            flush();
            guard.lock();
        }
        guard.unlock();
        flush();
    }

    mutable std::mutex lock_;
    std::mutex file_lock_; // (never taken with lock_ held)
    std::condition_variable wake_;
    std::thread thread_;
    std::string head_;
    std::function<Watch()> watch_;
    std::function<void(const std::string&)> save_;
    bool stop_ = false, changed_ = false, playing_ = false;
    Clock::time_point at_{};
    Sample last_;
    Ten ten_;
    Minute minute_;
    std::vector<Row> rows_;
    PcCondition pc_;
    double played_ = 0, ran_ = 0, shown_ = 0, work_sum_ = 0, work_n_ = 0, work_most_ = 0;
    int tens_ = 0, slow_tens_ = 0, heat_most_ = -1;
};

} // namespace tools::solo
