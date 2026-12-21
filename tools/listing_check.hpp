// Whether the room's entry on the lobby is still there: it lives as long as its host's connection, and a connection can
// die with nobody told (the lobby restarted, a router forgetting it) while the game goes on with its players: the room
// was then on no list, and its code found nothing, until the host changed (2026-12-20). Only when to ask and to list
// again; the asking and the listing are tools/room_rejoin.hpp's (ListingKeeper).
#pragma once

#include <algorithm>
#include <chrono>
#include <optional>

namespace tools {

class ListingCheck {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::seconds kEvery{15}; // (between two pings; the lobby answers one without waking)
    static constexpr std::chrono::seconds kAnswer{10}; // (no answer to one by then: the connection is dead)
    // (a connection that says itself it is gone: a little later, so that a host whose own internet went has noticed its
    // players gone (3 s) and Session::Lost's way back is on instead)
    static constexpr std::chrono::seconds kSettle{5};
    static constexpr std::chrono::seconds kFirstRetry{10}, kMostRetry{60};

    // Whether the room must be listed again now. `lobby`: failed(), ping(), heard_since(time) (net::LobbyClient).
    template <class Lobby> bool gone(Lobby& lobby, Clock::time_point now) {
        if (retry_at_) return now >= *retry_at_;
        if (lobby.failed()) {
            if (!failed_at_) failed_at_ = now;
            return now - *failed_at_ >= kSettle;
        }
        failed_at_.reset();
        if (!next_) next_ = now + kEvery;
        if (asked_) {
            if (lobby.heard_since(*asked_)) asked_.reset(), next_ = now + kEvery;
            else return now - *asked_ >= kAnswer;
        } else if (now >= *next_)
            lobby.ping(), asked_ = now;
        return false;
    }
    // Tried: `ok`, or tried again later, each time longer.
    void tried(bool ok, Clock::time_point now) {
        const auto wait = wait_;
        reset();
        if (!ok) retry_at_ = now + wait, wait_ = std::min(wait * 2, kMostRetry);
    }
    // (another connection, made by someone else)
    void reset() { *this = ListingCheck(); }

private:
    std::optional<Clock::time_point> next_, asked_, failed_at_, retry_at_;
    std::chrono::seconds wait_ = kFirstRetry;
};

} // namespace tools
