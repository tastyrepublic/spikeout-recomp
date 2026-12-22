// A relay asked for again while an internet room's machine has none (issue 52, 2026-12-22). It was asked once, before the
// room was offered or joined: a lobby or a relay slow to answer just then, or a relay's address run out later (a line down
// for minutes, a login a day old), left the machine without one for as long as the room lasted, and two networks that
// block each other had no way left. Asked on a thread and a lobby connection of its own: the game waits for nothing, and
// the room's own connection is left alone. Shared by the window and gamerun.
#pragma once

#include "net/lobby.hpp"
#include "net/session.hpp"
#include "netplay.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <thread>

namespace tools {

// When to ask: soon at first (a joiner gives up after 45 s), then further and further apart.
class RelayRetry {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::seconds kFirst{3}, kMost{300};
    // Each turn: whether to ask now. `have`: a relay's address in hand.
    bool due(bool have, Clock::time_point now) {
        if (have) {
            wait_ = kFirst, at_.reset();
            return false;
        }
        if (!at_) at_ = now + wait_;
        return now >= *at_;
    }
    // Asked, without one: again later.
    void failed(Clock::time_point now) {
        wait_ = std::min(wait_ * 2, kMost);
        at_ = now + wait_;
    }
    void never() { at_ = Clock::time_point::max(); } // (the lobby has none to offer)

private:
    std::chrono::seconds wait_ = kFirst;
    std::optional<Clock::time_point> at_;
};

class RelayKeeper {
public:
    struct Room {
        uint64_t build = 0;
        std::string name, url;
        std::string code;                      // (joining or watching, not let in yet: the room's; the host is told of our new address)
        bool watch = false;
    };
    ~RelayKeeper() { drop(); }
    // Each turn, on the internet. True once a relay has been got (a host: its addresses to the lobby again).
    // `may_start`: false while the room is being looked for or left.
    bool keep(net::Session& session, const Room& room, bool may_start) {
        const auto now = RelayRetry::Clock::now();
        if (job_) {
            if (!job_->done) return false;
            job_->thread.join();
            const auto job = std::move(job_);
            if (job->got) {
                std::printf("net: a relay at last: others can reach us through it\n"), std::fflush(stdout);
                return true;
            }
            std::printf("net: still no relay (%s)%s\n", job->why.c_str(), job->none ? "" : ": asked again later"), std::fflush(stdout);
            job->none ? retry_.never() : retry_.failed(now);
            return false;
        }
        if (session.relay_asked()) return false; // (the first asking still on, find_addresses': its other ports)
        if (!retry_.due(session.relay_address().has_value(), now) || !may_start) return false;
        const std::string why = session.relay_error();
        std::printf("net: no relay%s: asking the lobby for one\n", why.empty() ? "" : (" (" + why + ")").c_str()), std::fflush(stdout);
        job_ = std::make_unique<Job>();
        job_->thread = std::thread([j = job_.get(), &session, room] {
            run(*j, session, room);
            j->done = true;
        });
        return false;
    }
    void drop() {
        if (job_) {
            job_->stop = true;
            job_->thread.join();
            job_.reset();
        }
        retry_ = RelayRetry();
    }

private:
    struct Job {
        std::thread thread;
        std::atomic<bool> stop{false}, done{false};
        bool got = false, none = false;
        std::string why;
    };
    static std::optional<net::Json> answer(Job& j, net::LobbyClient& lobby, const char* type) {
        const auto until = RelayRetry::Clock::now() + std::chrono::seconds(8);
        while (!j.stop && RelayRetry::Clock::now() < until && !lobby.failed())
            if (auto m = lobby.wait_for(type, 20)) return m;
        return std::nullopt;
    }
    static void run(Job& j, net::Session& session, const Room& room) {
        net::LobbyClient lobby;
        lobby.connect(hex64(room.build), room.name, room.url);
        const auto welcome = answer(j, lobby, "welcome");
        if (!welcome || (*welcome)["t"].as_string() != "welcome") return void(j.why = "the lobby doesn't answer");
        if (!(*welcome)["turn"].as_bool()) return void((j.none = true, j.why = "the lobby has none to offer"));
        lobby.send(turn_message());
        const auto turn = answer(j, lobby, "turn");
        if (!turn) return void(j.why = "the lobby gave no login for it");
        if ((*turn)["t"].as_string() != "turn") return void(j.why = (*turn)["why"].as_string());
        if (j.stop) return;
        if (!use_turn(*turn, session)) return void(j.why = "its address wasn't found");
        // (every port of it in turn, until it has failed: given up sooner, the last ones would never be tried)
        const auto until = RelayRetry::Clock::now() + std::chrono::seconds(60);
        while (!j.stop && session.relay_asked() && RelayRetry::Clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        j.got = session.relay_address().has_value();
        if (!j.got) return void((j.why = session.relay_error(), j.why = j.why.empty() ? "the relay doesn't answer" : j.why));
        // Not let in yet: the lobby tells the host our addresses again (its router and relay opened to the new one), and us
        // the host's as they are now.
        if (room.code.empty() || session.greeted() || j.stop) return;
        net::Json m = net::Json::object();
        m.set("t", "join"), m.set("code", room.code), m.set("port", static_cast<int>(session.port()));
        if (room.watch) m.set("watch", true);
        m.set("candidates", address_list(session.candidates()));
        lobby.send(m);
        const auto joining = answer(j, lobby, "joining");
        // (the code another room's since: not ours to ask)
        if (joining && (*joining)["t"].as_string() == "joining" &&
            std::strtoull((*joining)["session"].as_string().c_str(), nullptr, 16) == session.session_id())
            session.host_at(parse_addresses((*joining)["candidates"]));
    }
    RelayRetry retry_;
    std::unique_ptr<Job> job_;
};

// The host's addresses to the lobby again (a relay come later): the next joiners are given it.
inline void tell_addresses(net::LobbyClient& lobby, net::Session& session, std::size_t taken, bool started) {
    net::Json m = net::Json::object();
    m.set("t", "update"), m.set("taken", static_cast<int>(taken)), m.set("started", started);
    m.set("port", static_cast<int>(session.port())), m.set("candidates", address_list(session.candidates()));
    lobby.send(m);
}

} // namespace tools
