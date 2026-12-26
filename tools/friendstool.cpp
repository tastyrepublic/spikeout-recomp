// The friends list's client (src/net/friends.hpp) driven by typed commands, in place of the menu: for tests
// (lobby/test/friends-client.test.js) and for trying the lobby by hand.
//
// discord (log in with it, or link it; its page is in the view), nodiscord (stop that), createwith NAME PIC, unlink.
//
//   friendstool KEY_FILE [--url ws://127.0.0.1:8787/v1/lobby] [--wait-scale 0.01]
//
// Commands, a line each: create NAME [PIC], enter CODE, find CODE, ask CODE, accept|decline|cancel|remove|block|unblock ID,
// nick ID NAME, report ID WHY(0-2) [block], set NAME VALUE (name, pic, show_country, online, join), doing KIND STAGE
// (KIND - for nothing), recovery, blocked, others, forget, delete, leave, back ID, now (try the connection now), view, quit.
// Out, a line of JSON each: {"view": ...} whenever anything changed, {"answer": ...}, {"notice": ...}. The recovery code is
// shown as it comes; the key never.
#include "net/friends.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using net::FriendsClient;
using net::FriendsList;
using net::Json;

namespace {

int ago(FriendsList::Clock::time_point t) { return static_cast<int>(std::chrono::duration<double>(FriendsList::Clock::now() - t).count() + 0.5); }

Json shown(const FriendsClient::View& v) {
    static constexpr const char* kStates[] = {"no_account", "connecting", "online", "waiting", "resting", "turned_off"};
    Json j = Json::object();
    j.set("state", kStates[static_cast<int>(v.state)]), j.set("logged_out", v.logged_out), j.set("known", v.known);
    Json saved = Json::array();
    for (const auto& s : v.saved) {
        Json o = Json::object();
        o.set("id", s.id), o.set("name", s.name), o.set("pic", s.pic);
        saved.push(o);
    }
    j.set("saved", saved), j.set("page", v.page);
    static constexpr const char* kDiscord[] = {"", "starting", "browser", "finding", "nobody"};
    j.set("discord", kDiscord[static_cast<int>(v.discord)]);
    const auto& me = v.list.me;
    Json m = Json::object();
    m.set("id", me.id), m.set("name", me.name), m.set("pic", me.pic), m.set("code", me.code), m.set("country", me.country);
    m.set("devices", me.devices), m.set("online", me.online), m.set("join", me.join), m.set("show_country", me.show_country);
    m.set("recovery", me.recovery), m.set("renamed", me.renamed), m.set("discord", me.discord);
    j.set("me", m);
    Json friends = Json::array();
    for (const auto& f : v.list.friends) {
        Json o = Json::object();
        o.set("id", f.id), o.set("name", f.name), o.set("nick", f.nick), o.set("pic", f.pic), o.set("tail", f.tail), o.set("online", f.online);
        o.set("kind", f.kind), o.set("stage", f.stage), o.set("join", f.join), o.set("watch", f.watch), o.set("taken", f.taken), o.set("seats", f.seats), o.set("started", f.started), o.set("lan", f.lan), o.set("ms", f.ms), o.set("invited", f.invited), o.set("ago", f.online ? 0 : f.seen_known ? ago(f.seen) : -1);
        friends.push(o);
    }
    j.set("friends", friends);
    for (const auto& [name, list] : {std::pair{"requests", &v.list.requests}, std::pair{"sent", &v.list.sent}}) {
        Json a = Json::array();
        for (const auto& r : *list) {
            Json o = Json::object();
            o.set("id", r.id), o.set("name", r.name), o.set("ago", ago(r.at));
            a.push(o);
        }
        j.set(name, a);
    }
    Json in = Json::array();
    for (const auto& i : v.list.invites) {
        Json o = Json::object();
        o.set("id", i.id), o.set("kind", i.kind), o.set("taken", i.taken), o.set("seats", i.seats), o.set("started", i.started);
        in.push(o);
    }
    j.set("invites", in);
    return j;
}

void say(const char* what, Json j) {
    Json o = Json::object();
    o.set(what, std::move(j));
    std::printf("%s\n", o.dump().c_str());
    std::fflush(stdout);
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) return std::fprintf(stderr, "friendstool KEY_FILE [--url URL] [--wait-scale N]\n"), 2;
    FriendsClient::Options options;
    options.key_file = argv[1];
    for (int i = 2; i + 1 < argc; i += 2) {
        const std::string a = argv[i];
        if (a == "--url") options.url = argv[i + 1];
        else if (a == "--wait-scale") options.wait_scale = std::atof(argv[i + 1]);
    }
    FriendsClient client(options);

    // (static, and the thread left to itself: it may be waiting in getline as the program ends)
    static std::mutex lock;
    static std::vector<std::string> typed;
    std::thread([] {
        for (std::string line; std::getline(std::cin, line);) {
            std::lock_guard guard(lock);
            typed.push_back(line);
        }
        std::lock_guard guard(lock);
        typed.push_back("quit");
    }).detach();

    uint64_t seen = 0;
    for (;;) {
        std::vector<std::string> lines;
        {
            std::lock_guard guard(lock);
            lines.swap(typed);
        }
        for (const std::string& line : lines) {
            std::istringstream in(line);
            std::string what, a, b, c;
            in >> what >> a >> b >> c;
            if (what == "quit") return 0;
            else if (what == "create") client.create(a, std::atoi(b.c_str()));
            else if (what == "enter") client.enter(a);
            else if (what == "discord") client.discord();
            else if (what == "nodiscord") client.stop_discord();
            else if (what == "createwith") client.create(a, std::atoi(b.c_str()), true);
            else if (what == "unlink") client.unlink_discord();
            else if (what == "find") client.find(a);
            else if (what == "ask") client.ask(a);
            else if (what == "accept") client.accept(a);
            else if (what == "decline") client.decline(a);
            else if (what == "cancel") client.cancel(a);
            else if (what == "remove") client.remove(a);
            else if (what == "block") client.block(a);
            else if (what == "unblock") client.unblock(a);
            else if (what == "blocked") client.blocked();
            else if (what == "nick") client.nick(a, b);
            else if (what == "report") client.report(a, std::atoi(b.c_str()), c == "block");
            else if (what == "set") {
                Json m = Json::object();
                m.set(a, a == "name" ? Json(b) : a == "pic" ? Json(std::atoi(b.c_str())) : Json(b == "1"));
                client.set(m);
            } else if (what == "doing") {
                std::string taken, seats, started; // (doing KIND STAGE [ROOM TAKEN SEATS STARTED]; ROOM lan: a room on this network)
                in >> taken >> seats >> started;
                client.doing({.kind = a == "-" ? "" : a, .stage = std::atoi(b.c_str()), .room = c == "lan" ? "" : c, .taken = std::atoi(taken.c_str()), .seats = std::atoi(seats.c_str()), .started = started == "1", .lan = c == "lan"});
            } else if (what == "join") client.join(a, false);
            else if (what == "watch") client.join(a, true);
            else if (what == "invite") client.invite(a);
            else if (what == "uninvite") client.uninvite(a);
            else if (what == "yes") client.answer_invite(a, true);
            else if (what == "no") client.answer_invite(a, false);
            else if (what == "recovery") client.recovery();
            else if (what == "others") client.log_out_others();
            else if (what == "forget") client.forget_device();
            else if (what == "delete") client.delete_account();
            else if (what == "leave") client.leave();
            else if (what == "back") client.back(a);
            else if (what == "now") client.try_now();
            else if (what == "view") seen = 0;
            else if (!what.empty()) std::fprintf(stderr, "no such command: %s\n", what.c_str());
        }
        while (const auto n = client.next_notice()) {
            Json o = Json::object();
            o.set("kind", n->kind == FriendsList::Notice::Kind::request ? "request" : n->kind == FriendsList::Notice::Kind::invite ? "invite" : "new_friend"), o.set("id", n->id), o.set("name", n->name);
            say("notice", o);
        }
        if (const uint64_t v = client.version(); v != seen) seen = v, say("view", shown(client.view()));
        while (const auto a = client.next_answer()) {
            Json o = Json::object();
            o.set("to", a->to), o.set("why", a->why), o.set("wait", a->wait), o.set("code", a->code), o.set("name", a->name), o.set("pic", a->pic), o.set("kind", a->kind), o.set("watch", a->watch);
            o.set("players", static_cast<int>(a->players.size()));
            say("answer", o);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}
