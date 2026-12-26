// The internet lobby's client: a WebSocket to the lobby Worker (lobby/src/
// index.js, which lists its messages), over TLS through libcurl, on a thread
// of its own. Built with SPIKEOUT_LOBBY (CMake finds libcurl); the address
// is the build's (SPIKEOUT_LOBBY_URL), not the player's to change.
#pragma once

#include "net/json.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace net {

#ifdef SPIKEOUT_LOBBY
constexpr const char* kLobbyUrl = SPIKEOUT_LOBBY_URL;
#else
constexpr const char* kLobbyUrl = "";
#endif

class LobbyClient {
public:
    LobbyClient();
    ~LobbyClient();
    static bool available(); // built with the lobby

    // Connects (in the background) and says hello. `url`: the build's
    // lobby unless a test gives its own.
    // `kind`: "direct" for direct connect's rooms (docs/direct-connect.md), their own list; "" network play's.
    void connect(const std::string& build, const std::string& name, const std::string& url = kLobbyUrl, const std::string& kind = "");
    // The same for another of the lobby's connections (the friends', net/friends.hpp): `first` sent once connected.
    // `poll` (ms): how often what is queued is sent.
    void open(const std::string& url, const std::string& first, int poll);
    // Why the lobby refused the connection, when it did: its X-Friends header ("rest", "off") and Retry-After (s).
    struct Refused {
        std::string said;
        int retry_after = 0;
    };
    Refused refused() const;
    // The lobby refused this player's name (bad words: lobby/src/names.js) and gave the others a plain one instead: true
    // once each time a connection hears it, whichever it was.
    static bool take_name_refused();
    // Show my country is off (the friends list's switch): said in every hello from now on, so the lobby tells nobody this
    // player's country (no flag in rooms and game lists).
    static void hide_country(bool hide);
    bool connected() const { return connected_; }
    bool failed() const { return failed_; }
    std::string error() const;

    void send(const Json& message);
    // Whether the connection still works: ping(), and later whether anything came since (a connection gone dead says
    // nothing for minutes). The lobby answers a ping at once.
    void ping();
    bool heard_since(std::chrono::steady_clock::time_point t) const { return heard_ >= t.time_since_epoch().count(); }
    // The next message from the lobby, waiting up to `ms` for one.
    std::optional<Json> next(int ms = 0);
    // Waits for a message of type `t` (others are kept for next()), or an
    // error message (returned instead), up to `ms`.
    std::optional<Json> wait_for(const std::string& t, int ms);

private:
    void run(std::string url, std::string hello, int poll);

    std::thread thread_;
    std::atomic<bool> stop_{false}, connected_{false}, failed_{false};
    std::atomic<int64_t> heard_{0};
    mutable std::mutex lock_;
    std::condition_variable changed_;
    std::deque<std::string> out_;
    std::deque<Json> in_;
    std::string error_;
    Refused refused_;
};

} // namespace net
