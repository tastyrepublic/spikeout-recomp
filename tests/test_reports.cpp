// What the problem reports keep: how many bundles a run (tools/problem_limits.hpp), and a network game's history
// (tools/game_history.hpp).
#include "test.hpp"

#include "../tools/game_history.hpp"
#include "../tools/problem_limits.hpp"
#include "../tools/solo_report.hpp"

#include <string>

using namespace tools;
using history::History;
using history::Sample;
using std::chrono::seconds;

TEST_CASE("reports_places_kept_for_the_problems_that_say_most") {
    problems::Limits l;
    auto now = std::chrono::steady_clock::now();
    auto take = [&](const char* kind) {
        now += seconds(61);
        return l.take(kind, now);
    };
    // (packet checks and slow minutes, an hour of them: two each)
    int kept = 0;
    for (int i = 0; i < 20; ++i) kept += take("node") + take("slow") + take("stall") + take("join") + take("capture");
    CHECK_EQ(kept, problems::kMaxOrdinary);
    CHECK_EQ(l.dropped().at("node"), 18);
    // (and these still kept after them)
    CHECK(take("watching"));
    CHECK(take("watching-stuck"));
    CHECK(take("hang"));
    CHECK(take("desync"));
    // (one kind not twice within a minute)
    CHECK(!l.take("desync", now + seconds(5)));
    for (int i = 0; i < 20; ++i) kept += take("hang") + take("desync") + take("crash") + take("comm-error");
    CHECK_EQ(kept + 4, problems::kMaxRun);
}

TEST_CASE("reports_a_long_games_bundle_fits")
{
    std::string events = "# first\n";
    while (events.size() < 20000) events += "an event\n";
    events += "# last\n";
    std::vector<std::pair<std::string, std::string>> files{{"a.state", std::string(5000, 'x')}, {"a.events", events}};
    problems::fit(files, 30000, 500, 2000); // (fits: as it is)
    CHECK_EQ(files[1].second.size(), events.size());
    problems::fit(files, 12000, 500, 2000);
    CHECK(files[0].second.size() + files[1].second.size() < 12000);
    CHECK(files[1].second.size() > 5500);
    CHECK_EQ(files[1].second.rfind("# first\n", 0), std::size_t{0});
    CHECK(files[1].second.ends_with("# last\n"));
    CHECK_EQ(files[0].second.size(), std::size_t{5000});
}

TEST_CASE("reports_a_bundle_still_too_big_loses_its_largest_extras") {
    std::vector<std::pair<std::string, std::string>> files{{"problem.txt", "what"}, {"log.txt", std::string(3000, 'l')}, {"game.inputs", std::string(4000, 'i')},
                                                           {"game.state", std::string(9000, 's')}, {"join-state-5.state", std::string(6000, 'j')}};
    auto all = files;
    problems::fit(files, 15000); // (the larger state goes, the other stays to replay from)
    CHECK_EQ(files.size(), std::size_t{4});
    CHECK_EQ(files[3].first, std::string("join-state-5.state"));
    CHECK(files[0].second.find("left out, too big to send: game.state") != std::string::npos);
    files = all;
    problems::fit(files, 8000); // (both; the log and the inputs stay)
    CHECK_EQ(files.size(), std::size_t{3});
    CHECK_EQ(files[2].first, std::string("game.inputs"));
    files = all;
    problems::fit(files, 1000);
    CHECK_EQ(files.size(), std::size_t{1});
}

TEST_CASE("reports_who_is_slow") {
    CHECK_EQ(history::why_slow(1.0, 9, 1, 100), std::string("full speed"));
    CHECK_EQ(history::why_slow(0.57, 30, -1, 0), std::string("this PC is too slow"));
    CHECK_EQ(history::why_slow(0.57, 9, 1, 80), std::string("waiting for seat 2")); // (a fast PC held by another)
    CHECK_EQ(history::why_slow(0.57, 9, 1, 10), std::string("not this PC's work, the cause not known"));
}

TEST_CASE("reports_history_of_a_game_slow_then_watching") {
    History h;
    auto t = std::chrono::steady_clock::now();
    Sample s;
    h.game_began("abc", s, t);
    bool went = false, stuck = false;
    int went_at = 0, stuck_at = 0;
    for (int i = 1; i <= 200; ++i) {
        t += seconds(1);
        s.frame += i < 60 ? 57 : 33; // (slow from a minute on)
        s.behind_seat = i >= 60 ? 1 : -1;
        s.got += 40 << 10;
        s.watching = i >= 100 && i < 120; // (its watching stops being said while its boards come again: still away)
        s.catching_up = i >= 100 && i < 150;
        if (i == 50) s.one_board = true;
        const auto f = h.sample(s, t);
        if (f.went_watching) {
            CHECK(!went);
            went = true, went_at = i;
        }
        if (f.stuck_watching) {
            CHECK(!stuck);
            stuck = true, stuck_at = i;
        }
    }
    CHECK_EQ(went_at, 100);
    CHECK_EQ(stuck_at, 130);
    const std::string text = h.text();
    CHECK(text.find("one board from here") != std::string::npos);
    CHECK(text.find("playing again after watching 50 s") != std::string::npos);
    CHECK(text.find("got 40 KB/s") != std::string::npos);
    CHECK(text.find("seat 2 behind 100%") != std::string::npos);
    CHECK_EQ(h.lately(3).rfind("waiting for seat 2", 0), std::size_t{0});
    h.game_ended("left", t);
    const std::string j = h.summary_json();
    CHECK(j.find("\"ended\":\"left\",\"watching\":{\"times\":1,\"seconds\":50,\"longest\":50,\"at_end\":false}") != std::string::npos);
    CHECK(j.find("\"waiting for seat 2\":90") != std::string::npos);
    // (the next game in the same room says this one)
    h.game_began("abc", s, t + seconds(5));
    CHECK(h.summary_json().find("\"same_room\":true,\"room\":\"abc\",\"ended\":\"left\",\"seconds\":200") != std::string::npos);
}

TEST_CASE("reports_history_of_a_long_game_fits") {
    History h;
    auto t = std::chrono::steady_clock::now();
    Sample s;
    h.game_began("abc", s, t);
    for (int i = 1; i <= 3 * 3600; ++i) {
        t += seconds(1);
        s.frame += 57, s.sent += 50000, s.ping = {120, 85, 240, 99};
        h.sample(s, t);
        if (i % 20 == 0) h.event("seat 3's cabinet state loaded (its backup), waited 250 ms for", t);
    }
    h.event("the last \"thing\"", t);
    const std::string j = h.json("\"version\":\"x\"");
    CHECK(j.size() <= history::kMostText);
    CHECK(j.size() > history::kMostText / 3);
    CHECK(j.find("the last \\\"thing\\\"") != std::string::npos);
    CHECK_EQ(j.substr(j.size() - 2), std::string("]}"));
}

TEST_CASE("reports_the_last_game_kept") {
    const history::Last l{"abc", "", 1000, 200, true};
    const auto back = history::last_from(history::last_text(l));
    CHECK(back.has_value());
    CHECK_EQ(back->room, l.room);
    CHECK_EQ(back->seconds, l.seconds);
    CHECK(back->watching && back->ended.empty());
    CHECK(!history::last_from("nothing").has_value());
}

TEST_CASE("reports_a_game_alone_only_what_was_played") {
    solo::Solo s;
    auto t = std::chrono::steady_clock::now();
    solo::Sample at;
    at.playing = at.allowed = true, at.scale = 2, at.hz = 120;
    auto play = [&](int secs, int frames, int shown, double work_ms) {
        for (int i = 0; i < secs; ++i) {
            t += seconds(1), at.frame += static_cast<uint64_t>(frames), at.shown += static_cast<uint64_t>(shown);
            for (int f = 0; f < frames; ++f) solo::frames().add(work_ms, 1);
            s.sample(at, t);
        }
    };
    s.sample(at, t);
    play(60, 58, 58, 6); // (a minute at full speed)
    CHECK(s.seconds() > 59 && s.seconds() < 61);
    at.playing = false;
    play(300, 0, 0, 0); // (the menu open)
    at.playing = true;
    play(1, 58, 58, 6); // (the second it closes in: not counted)
    at.frame += 100000; // (a state loaded)
    play(1, 58, 58, 6);
    CHECK(s.seconds() < 61);
    auto smooth = [&](int secs) { // (a minute at half speed, smooth motion on: its pictures steady all the same)
        for (int i = 0; i < secs; ++i) at.pictures += 60, play(1, 29, 29, 30);
    };
    smooth(60);
    const std::string j = s.json();
    CHECK(s.seconds() > 119 && s.seconds() < 121);
    CHECK(j.find("\"work_most_ms\":30.0") != std::string::npos);
    CHECK(j.find("\"tens\":12,\"slow_tens\":6") != std::string::npos);
    CHECK(j.find("[60,1.01,1.01,6.0,1.0,58.0,2,") != std::string::npos);
    CHECK(j.find("[120,0.50,0.50,30.0,1.0,29.0,2,") != std::string::npos);
    CHECK(j.find(",0,120],[120") != std::string::npos);
    CHECK(j.find(",60,120]]}") != std::string::npos);
}

TEST_CASE("reports_a_game_alone_only_with_a_yes_and_fits") {
    solo::Solo s;
    auto t = std::chrono::steady_clock::now();
    solo::Sample at;
    at.playing = true;
    auto play = [&](int secs) {
        for (int i = 0; i < secs; ++i) t += seconds(1), at.frame += 58, at.shown += 58, s.sample(at, t);
    };
    play(600);
    CHECK_EQ(s.seconds(), 0.0);
    at.allowed = true;
    play(12 * 3600); // (the lobby takes 8192 bytes)
    CHECK(s.seconds() > 11.9 * 3600);
    CHECK(s.json().size() < 7000);
    for (int i = 0; i < 300; ++i) at.scale = 1 + i % 2, play(60);
    CHECK(s.json().size() < 7000);
}
