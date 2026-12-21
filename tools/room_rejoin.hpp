// Back to the room after losing it (tools/room_return.hpp): the lobby asked, the room joined again, or listed as ours.
// Shared by the window and gamerun.
#pragma once

#include "net/lobby.hpp"
#include "net/session.hpp"
#include "listing_check.hpp"
#include "netplay.hpp"
#include "room_return.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>

namespace tools {

// The lobby, asked over a connection of its own.
struct RoomAsker {
    uint64_t build = 0, session = 0;
    std::string name, code, url;
    std::unique_ptr<net::LobbyClient> lobby; // (the last ask's: for the join, or to list the room on)
    // (our own room, as its host: Session::Lost::ours)
    bool ours = false;
    uint64_t key = 0;                      // (Session::room_key)
    RoomReturn::Clock::time_point lost_at; // (a copy of the room older than that isn't the one the others went on in)
    bool relay = false;
    std::string country;

    // (an answer waited for in short steps: a player going on alone isn't held by it)
    std::optional<net::Json> answer(const std::string& type, int ms, const RoomReturn::Stop& stop) {
        const auto until = RoomReturn::Clock::now() + std::chrono::milliseconds(ms);
        while (!stop && RoomReturn::Clock::now() < until && !lobby->failed())
            if (auto m = lobby->wait_for(type, 100)) return m;
        return std::nullopt;
    }
    RoomReturn::Ask operator()(const RoomReturn::Stop& stop) {
        using Ask = RoomReturn::Ask;
        lobby = std::make_unique<net::LobbyClient>();
        lobby->connect(hex64(build), name, url);
        const auto welcome = answer("welcome", 10000, stop);
        if (!welcome || (*welcome)["t"].as_string() != "welcome") return Ask::no_lobby;
        relay = (*welcome)["turn"].as_bool(), country = (*welcome)["country"].as_string();
        if (ours) return whose(stop);
        // (a join with no addresses: only whether the room is there and whose it is; the host hears of nobody)
        net::Json m = net::Json::object();
        m.set("t", "join"), m.set("code", code), m.set("port", 0), m.set("candidates", net::Json::array());
        lobby->send(m);
        const auto room = answer("joining", 10000, stop);
        if (!room) return Ask::no_lobby;
        if ((*room)["t"].as_string() != "joining")
            return (*room)["why"].as_string().find("full") != std::string::npos ? Ask::full : Ask::gone;
        // (the code another game's since: ours is gone)
        return std::strtoull((*room)["session"].as_string().c_str(), nullptr, 16) == session ? Ask::here : Ask::gone;
    }
    // Our own room: another machine hosting it since we lost everyone (its code in `code` then, for the join). Only one
    // listed since: a player who lost us long before and went on alone has the same session, and isn't the room.
    RoomReturn::Ask whose(const RoomReturn::Stop& stop) {
        using Ask = RoomReturn::Ask;
        net::Json m = net::Json::object();
        m.set("t", "whose"), m.set("session", hex64(session)), m.set("key", hex64(key));
        lobby->send(m);
        const auto told = answer("whose", 10000, stop);
        if (!told) return Ask::no_lobby;
        if ((*told)["t"].as_string() != "whose") return Ask::ours; // (a lobby that doesn't know the question: as before it)
        const double lost_ms = std::chrono::duration<double, std::milli>(RoomReturn::Clock::now() - lost_at).count();
        double most = 0;
        bool full = false;
        for (const net::Json& r : (*told)["rooms"].items()) {
            if (r["ago"].as_number(1e12) > lost_ms + 6000) continue; // (they may have missed us a little sooner)
            const double taken = r["taken"].as_number(1);
            if (taken > most) most = taken, code = r["code"].as_string(), full = taken >= r["seats"].as_number(2);
        }
        return most == 0 ? Ask::ours : full ? Ask::full : Ask::here;
    }
};

// Into the room found, with a session of its own (made, its cabinet set): until its game has come and can start.
// `started`: a look whether it has (NetPlay::wait_start(0)).
inline RoomReturn::Join join_again(RoomAsker& asker, net::Session& session, const std::function<bool()>& started,
                                   const RoomReturn::Stop& stop, const std::function<void(RoomReturn::Now)>& tell) {
    using Join = RoomReturn::Join;
    using Clock = RoomReturn::Clock;
    session.set_country(asker.country);
    if (!session.listen()) return Join::failed;
    find_addresses(*asker.lobby, session, asker.relay, {});
    if (stop) return Join::failed;
    std::string error;
    if (!lobby_join(*asker.lobby, session, asker.build, asker.code, asker.name, error))
        return error.find("full") != std::string::npos ? Join::full : Join::failed;
    const auto asked = Clock::now();
    auto moved = asked; // (since the game's bytes last came)
    std::size_t had = 0;
    for (; !stop; std::this_thread::sleep_for(std::chrono::milliseconds(20))) {
        const auto now = Clock::now();
        if (started()) return Join::in;
        if (const std::string why = session.refused(); !why.empty()) return why.find("full") != std::string::npos ? Join::full : Join::unanswered;
        if (session.room_closed()) return Join::failed;
        if (!session.greeted()) {
            if (now - asked > std::chrono::seconds(10)) return Join::unanswered;
            if (now - asked > std::chrono::seconds(3)) tell(RoomReturn::Now::not_answering);
            moved = now;
            continue;
        }
        tell(RoomReturn::Now::found);
        if (const std::size_t bytes = session.join_progress().bytes; bytes != had) had = bytes, moved = now;
        if (now - moved > std::chrono::seconds(20)) return Join::failed; // (let in, then nothing: asked again)
    }
    return Join::failed;
}

// The room listed under its code by the machine that hosts it now; a lobby connection gone dead since the join (nothing
// said so, and the room was then on no list: issue 52) made again first.
inline std::optional<std::string> list_again(std::unique_ptr<net::LobbyClient>& lobby, net::Session& session, uint64_t build,
                                             const std::string& name, const std::string& url, uint8_t seats, bool listed,
                                             const std::string& code, bool dead = false) {
    // (`dead`: known gone, nothing more sent on it: an offer arriving there late would take the room from the new one)
    if (!dead && !lobby->failed())
        if (auto again = lobby_offer(*lobby, session, name, seats, listed, code)) return again;
    std::printf("net: the lobby's connection is gone: another made\n");
    lobby = std::make_unique<net::LobbyClient>();
    if (!lobby_hello(*lobby, build, name, url)) return std::nullopt;
    return lobby_offer(*lobby, session, name, seats, listed, code);
}

// The host's entry on the lobby kept while its players stay (ListingCheck): the connection gone, another made beside it on
// a thread of its own and the room listed there under its code; only then put in the old one's place. The game waits for
// nothing, and the old connection stays the caller's meanwhile. Used from one thread.
class ListingKeeper {
public:
    struct Room {
        uint64_t build = 0;
        std::string name, url, code;
        uint8_t seats = 2;
        bool listed = false;
    };
    ~ListingKeeper() { drop(); }
    // Each turn. The room's code once it has been listed again (`lobby` is the new connection then: what's in the room to
    // be told again). `may_start`: false while the room itself is being looked for or listed some other way.
    std::optional<std::string> keep(std::unique_ptr<net::LobbyClient>& lobby, net::Session& session, const Room& room, bool may_start) {
        const auto now = ListingCheck::Clock::now();
        if (job_) {
            if (!job_->done) return std::nullopt;
            job_->thread.join();
            const auto job = std::move(job_);
            const bool ok = !job->code.empty();
            check_.tried(ok, now);
            if (!ok) {
                std::printf("net: the room not listed again (no answer): tried again later\n");
                return std::nullopt;
            }
            lobby = std::move(job->lobby);
            std::printf("net: the room listed again as %s (%s)\n", job->code.c_str(), job->code == room.code ? "its code" : "a new code");
            return job->code;
        }
        if (!may_start || !check_.gone(*lobby, now)) return std::nullopt;
        std::printf("net: the lobby's connection is gone, the game goes on: the room listed again over another\n");
        job_ = std::make_unique<Job>();
        job_->thread = std::thread([j = job_.get(), &session, room] {
            run(*j, session, room);
            j->done = true;
        });
        return std::nullopt;
    }
    // Given up (the room left, or listed some other way): back at once.
    void drop() {
        if (job_) {
            job_->stop = true;
            job_->thread.join();
            job_.reset();
        }
        check_.reset();
    }

private:
    struct Job {
        std::thread thread;
        std::atomic<bool> stop{false}, done{false};
        std::unique_ptr<net::LobbyClient> lobby;
        std::string code;
    };
    static std::optional<net::Json> answer(Job& j, const char* type) {
        const auto until = ListingCheck::Clock::now() + std::chrono::seconds(10);
        while (!j.stop && ListingCheck::Clock::now() < until && !j.lobby->failed())
            if (auto m = j.lobby->wait_for(type, 20)) return (*m)["t"].as_string() == type ? m : std::nullopt;
        return std::nullopt;
    }
    static void run(Job& j, net::Session& session, const Room& room) {
        j.lobby = std::make_unique<net::LobbyClient>();
        j.lobby->connect(hex64(room.build), room.name, room.url);
        if (!answer(j, "welcome")) return;
        j.lobby->send(offer_message(session, room.name, room.seats, room.listed, room.code));
        if (const auto hosted = answer(j, "hosted")) j.code = (*hosted)["code"].as_string();
    }
    ListingCheck check_;
    std::unique_ptr<Job> job_;
};

} // namespace tools
