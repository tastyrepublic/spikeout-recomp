// The friends list as the lobby's messages make it (src/net/friends.hpp, FriendsList). The connection itself is tested
// against the lobby's own code (lobby/test/friends-client.test.js).
#include "net/friends.hpp"
#include "test.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

using net::FriendsClient;
using net::FriendsList;
using namespace std::chrono_literals;

namespace {

struct Fed {
    FriendsList list;
    std::vector<FriendsList::Notice> notices;
    FriendsList::Clock::time_point now = FriendsList::Clock::now();
    bool operator()(const char* text) {
        const auto j = net::Json::parse(text);
        CHECK(j.has_value());
        return j && list.apply(*j, now, notices);
    }
};

constexpr const char* kState =
    R"({"t":"state","ping":30,"me":{"id":"ME","name":"ANN","pic":3,"code":"ABCDEFGH","country":"GB","show_country":true,"online":true,"join":false,"devices":2,"recovery":true},)"
    R"("friends":[{"id":"B","name":"BO","pic":4,"tail":"WXYZ","country":"JP","online":true,"kind":"room","stage":2,"join":true,"ago":0,"nick":"","since":1,"fresh":false},)"
    R"({"id":"C","name":"CY","pic":0,"online":false,"kind":"","stage":0,"join":false,"ago":7200,"nick":"MATE","since":1,"fresh":true},)"
    R"({"id":"D","name":"DI","online":false,"ago":-1}],)"
    R"("requests":[{"id":"E","name":"ED","pic":1,"ago":60}],"sent":[{"id":"F","name":"FAY","pic":1,"ago":5}]})";

} // namespace

TEST_CASE("friends: the state told at the start") {
    Fed fed;
    CHECK(fed(kState));
    const FriendsList& l = fed.list;
    CHECK_EQ(l.me.name, std::string("ANN"));
    CHECK(l.me.country == "gb" && l.friends[0].country == "jp"); // (as the flags are named)
    CHECK_EQ(l.me.devices, 2);
    CHECK(l.me.online && !l.me.join && l.me.recovery);
    CHECK_EQ(l.friends.size(), std::size_t{3});
    CHECK(l.friends[0].online && l.friends[0].kind == "room" && l.friends[0].stage == 2);
    CHECK_EQ(l.friends[1].shown(), std::string("MATE"));
    CHECK(l.friends[1].seen_known && fed.now - l.friends[1].seen == 7200s);
    CHECK(!l.friends[2].seen_known);
    CHECK_EQ(l.requests.size(), std::size_t{1});
    CHECK(fed.now - l.requests[0].at == 60s);
    CHECK_EQ(l.sent.size(), std::size_t{1});
    CHECK_EQ(fed.notices.size(), std::size_t{1}); // (CY accepted while this player was away)
    CHECK(fed.notices[0].kind == FriendsList::Notice::Kind::new_friend && fed.notices[0].id == "C");
    CHECK(fed(kState)); // (connected again: put in place of the old, not added)
    CHECK_EQ(fed.list.friends.size(), std::size_t{3});
}

TEST_CASE("friends: changes keep what they don't mention") {
    Fed fed;
    fed(kState), fed.notices.clear();
    CHECK(fed(R"({"t":"friend","id":"C","name":"CYD","pic":9,"online":true,"kind":"alone","stage":5,"join":true,"ago":0})"));
    CHECK_EQ(fed.list.friends[1].nick, std::string("MATE")); // (never told to the friend, so never in what comes of them)
    CHECK(fed.list.friends[1].online && fed.list.friends[1].stage == 5 && fed.list.friends[1].name == "CYD");
    CHECK(fed(R"({"t":"friend","id":"C","nick":"PAL"})"));
    CHECK(fed.list.friends[1].online && fed.list.friends[1].shown() == "PAL" && fed.list.friends[1].name == "CYD");
    CHECK(!fed(R"({"t":"friend","id":"X","name":"XI","online":true})")); // (no friend of ours: removed a moment ago)
    CHECK(fed(R"({"t":"unfriend","id":"B"})"));
    CHECK(!fed(R"({"t":"unfriend","id":"B"})"));
    CHECK_EQ(fed.list.friends.size(), std::size_t{2});
    CHECK(fed.notices.empty());
}

TEST_CASE("friends: requests both ways, and who is told of a new friend") {
    Fed fed;
    fed(kState), fed.notices.clear();
    CHECK(fed(R"({"t":"request","id":"G","name":"GUS","pic":1,"ago":0})"));
    CHECK(fed(R"({"t":"request","id":"G","name":"GUS","pic":2,"ago":0})")); // (sent again: one row, told once)
    CHECK_EQ(fed.list.requests.size(), std::size_t{2});
    CHECK_EQ(fed.list.requests[0].pic, 2); // (the newest first)
    CHECK_EQ(fed.notices.size(), std::size_t{1});
    // Ours to FAY accepted: told. ED's, accepted here: not.
    CHECK(fed(R"({"t":"friend","id":"F","name":"FAY","online":true,"since":5,"fresh":true})"));
    CHECK(fed(R"({"t":"friend","id":"E","name":"ED","online":true,"since":5,"fresh":true})"));
    CHECK_EQ(fed.notices.size(), std::size_t{2});
    CHECK_EQ(fed.notices[1].id, std::string("F"));
    CHECK(fed.list.sent.empty());
    CHECK(fed(R"({"t":"norequest","id":"G"})"));
    CHECK(fed.list.requests.empty());
    CHECK_EQ(fed.list.friends.size(), std::size_t{5});
}

TEST_CASE("browser back: only its own path, and only plain values") {
    const std::string path = "0123456789abcdef0123456789abcdef";
    const auto get = [&](const std::string& what) { return net::brought("GET /" + what + " HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n", path); };
    const auto got = get(path + "?ticket=ab12&no=ended");
    CHECK(got);
    CHECK(got->at("ticket") == "ab12");
    CHECK(got->at("no") == "ended");
    for (const std::string& bad : {path, path + "?", std::string("?ticket=ab"), "x" + path + "?ticket=ab", path + "?ticket", path + "?ticket=a%20b", path + "?ticket=<b>", std::string("favicon.ico")}) CHECK(!get(bad));
    CHECK(!net::brought("POST /" + path + "?ticket=ab HTTP/1.1\r\n\r\n", path));
    CHECK(!net::brought("GET /" + path + "?ticket=ab", path));

    net::BrowserBack back;
    CHECK(back.open());
    CHECK(back.port() >= 1024);
    const std::string first = back.path();
    CHECK(!back.poll());
    CHECK(back.open()); // (again: another way back)
    CHECK(back.path() != first);
    back.close();
    CHECK(!back.is_open());
    CHECK(!back.poll());
}

TEST_CASE("friends: odd messages harm nothing") {
    Fed fed;
    fed(kState);
    for (const char* m : {R"({})", R"([])", R"({"t":5})", R"({"t":"friend"})", R"({"t":"friend","id":7})", R"({"t":"later","id":"B"})"}) CHECK(!fed(m));
    CHECK(fed(R"({"t":"friend","id":"B","stage":1e99,"pic":-5,"ago":1e300,"online":"yes"})"));
    CHECK_EQ(fed.list.friends[0].stage, 15);
    CHECK_EQ(fed.list.friends[0].pic, 0);
    CHECK(fed(R"({"t":"state","friends":[{"name":"NOBODY"},5]})"));
    CHECK(fed.list.friends.empty());
}

// No account, no connection: nothing asks the lobby anything.
TEST_CASE("friends: without an account nothing is done; a damaged key file is set aside") {
    const auto folder = std::filesystem::temp_directory_path() / ("spikeout-friends-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directory(folder);
    const auto file = folder / "account.dat";
    std::ofstream(file) << "spikeout-account-1 not-a-key\n";
    {
        FriendsClient c({.key_file = file.string(), .url = "ws://127.0.0.1:9/v1/lobby"});
        CHECK(c.view().state == FriendsClient::State::no_account);
        c.ask("ABCDEFGH");
        const auto a = c.next_answer();
        CHECK(a && a->to == "ask" && a->why == "connection");
    }
    CHECK(!std::filesystem::exists(file) && std::filesystem::exists(folder / "account.dat.old"));
    std::filesystem::remove_all(folder);
}

TEST_CASE("friends: rooms and invites, until their time is up") {
    Fed fed;
    fed(kState), fed.notices.clear();
    CHECK(fed(R"({"t":"friend","id":"B","kind":"room","taken":2,"seats":4,"started":true,"lan":true,"join":true,"watch":true,"ms":25})"));
    const FriendsList::Friend& bo = fed.list.friends[0];
    CHECK(bo.taken == 2 && bo.seats == 4 && bo.started && bo.lan && bo.join && bo.watch && bo.ms == 25);
    CHECK(!fed(R"({"t":"invite","id":"X","kind":"room","taken":1,"seats":4,"left":120})")); // (no friend of ours)
    CHECK(fed(R"({"t":"invite","id":"C","kind":"direct","taken":1,"seats":2,"started":false,"left":120})"));
    CHECK(fed(R"({"t":"invite","id":"C","kind":"room","taken":1,"seats":4,"started":false,"left":60})")); // (in place of the one before)
    CHECK_EQ(fed.list.invites.size(), std::size_t{1});
    CHECK(fed.list.invites[0].kind == "room" && fed.list.invites[0].seats == 4);
    CHECK_EQ(fed.notices.size(), std::size_t{2});
    CHECK(fed.notices[0].kind == FriendsList::Notice::Kind::invite && fed.notices[0].name == "MATE"); // (by the nickname)
    CHECK(fed(R"({"t":"invited","id":"B","left":120})") && bo.invited);
    CHECK(fed.list.expire(fed.now + 61s) && fed.list.invites.empty() && bo.invited);
    CHECK(!fed.list.expire(fed.now + 100s));
    CHECK(fed.list.expire(fed.now + 121s) && !bo.invited);
    fed(R"({"t":"invited","id":"B","left":120})"), fed(R"({"t":"invite","id":"C","kind":"room","left":60})");
    CHECK(fed(R"({"t":"noinvited","id":"B"})") && !bo.invited);
    CHECK(fed(R"({"t":"noinvite","id":"C"})") && fed.list.invites.empty());
    CHECK(!fed(R"({"t":"noinvite","id":"C"})"));
    fed(R"({"t":"invited","id":"B","left":120})"), fed(R"({"t":"invite","id":"C","kind":"room","left":60})");
    CHECK(fed.list.expire(fed.now, true) && fed.list.invites.empty() && !bo.invited); // (no connection: all of them)
    fed(R"({"t":"invite","id":"C","kind":"room","left":60})");
    CHECK(fed(R"({"t":"unfriend","id":"C"})") && fed.list.invites.empty());
}
