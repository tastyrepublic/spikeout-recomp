// Back to the room after losing it (issue 52; docs/netplay.md, "Losing everyone at once"): a player of an internet game
// who lost every other player at the same moment, with no goodbye, can't tell the host gone from its own connection
// gone. The game stands still (net::Session::held) while this asks the lobby, over a connection of its own (the old one
// may be as dead as the rest), whether the room is still there:
//   - it is: the player goes back in as a new one would (the window: another session, joined while the old game stands
//     there untouched; gamerun: itself started again);
//   - it isn't, or its host doesn't answer: the game goes on here, this machine its host, as after any host gone;
//   - no lobby: this computer's internet is down; asked again until it's back, or the player goes on alone.
// The room's own host asks the same when its last players go silent (Session::Lost::ours): its game goes on meanwhile,
// and stands still only once stand_still() (no answer in 2 s, or another machine hosts the room now, to go into).
// Shared by the window and gamerun. Here: what is done with each answer; the lobby and the session: tools/room_rejoin.hpp.
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <thread>
#include <utility>

namespace tools {

class RoomReturn {
public:
    using Clock = std::chrono::steady_clock;
    using Ms = std::chrono::milliseconds;
    using Stop = std::atomic<bool>;
    enum class Now { asking, no_internet, found, not_answering, full, ours }; // (for the screen)
    enum class End { none, back, gone, unanswered, full, ours };              // (back: in the room again, or it's there to go into)
    enum class Ask { here, full, gone, no_lobby, ours };                      // (ours: our own room, nobody else its host)
    enum class Join { in, unanswered, full, failed };
    struct Steps {
        std::function<Ask(const Stop&)> ask;
        std::function<Join(const Stop&, const std::function<void(Now)>&)> join; // (none: finding the room is the end)
        Ms again{2000};      // between two asks
        Ms full_for{10000};  // a room full (the host may not have let our own seat go yet): asked again this long
        Ms ours_for{0};      // our own room: asked again until this long after the loss (the others' next host not listed yet)
    };

    explicit RoomReturn(Steps steps) : steps_(std::move(steps)), since_(Clock::now()), thread_([this] { run(); }) {}
    ~RoomReturn() {
        cancel();
        thread_.join();
    }
    RoomReturn(const RoomReturn&) = delete;
    RoomReturn& operator=(const RoomReturn&) = delete;

    Now now() const { return now_; }
    End end() const { return end_; } // (none: still at it; once set, the thread touches nothing more)
    int seconds() const { return static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - since_).count()); }
    // Our own room's search: whether the game is to stand still for it (a lone player's connection gone, the lobby says
    // so within a second: never).
    bool stand_still() const {
        const Now n = now_;
        if (n == Now::ours) return false;
        return (n != Now::asking && n != Now::no_internet) || Clock::now() - since_ >= Ms(2000);
    }
    void cancel() { stop_ = true; } // (no wait: the thread ends soon)

    static void sleep(const Stop& stop, Ms ms) {
        for (const auto until = Clock::now() + ms; !stop && Clock::now() < until;) std::this_thread::sleep_for(Ms(20));
    }

private:
    void finish(End e) {
        if (!stop_) end_ = e;
    }
    void run() {
        std::optional<Clock::time_point> full_since;
        bool unanswered = false; // (the last try: the room listed, its host silent)
        while (!stop_) {
            const Ask a = steps_.ask(stop_);
            if (stop_) return;
            if (a == Ask::gone) return finish(End::gone);
            if (a == Ask::no_lobby) { // (a host silent because our own internet had gone again: not its fault)
                unanswered = false;
                now_ = Now::no_internet;
                sleep(stop_, steps_.again);
                continue;
            }
            if (a == Ask::ours) {
                now_ = Now::ours;
                if (Clock::now() - since_ >= steps_.ours_for) return finish(End::ours);
                unanswered = false;
                sleep(stop_, std::min(steps_.again, Ms(1000)));
                continue;
            }
            if (unanswered) return finish(End::unanswered); // (the lobby answers us, the host doesn't)
            Join j = Join::full;
            if (a == Ask::here) {
                now_ = Now::found;
                if (!steps_.join) return finish(End::back);
                j = steps_.join(stop_, [this](Now n) { now_ = n; });
                if (stop_) return;
            }
            if (j == Join::in) return finish(End::back);
            if (j == Join::unanswered) {
                unanswered = true;
                continue;
            }
            if (j == Join::full) {
                now_ = Now::full;
                if (!full_since) full_since = Clock::now();
                else if (Clock::now() - *full_since >= steps_.full_for) return finish(End::full);
                sleep(stop_, std::min(steps_.again, Ms(1000)));
                continue;
            }
            sleep(stop_, steps_.again);
        }
    }

    Steps steps_;
    Stop stop_{false};
    std::atomic<Now> now_{Now::asking};
    std::atomic<End> end_{End::none};
    Clock::time_point since_;
    std::thread thread_; // (last: what it uses is there)
};

} // namespace tools
