#include "test.hpp"

#include "net/voice_link.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

using net::VoiceLink;

namespace {

using Clock = VoiceLink::Clock;

// Two machines' links in the same room, their hellos exchanged.
struct Pair {
    VoiceLink a, b;
    Clock::time_point now = Clock::now();
    Pair(bool a_on = true, bool b_on = true) {
        a.reset(0x1122334455667788ull, 0);
        b.reset(0x1122334455667788ull, 2);
        const auto ha = a.hello(a_on, now), hb = b.hello(b_on, now);
        CHECK(!b.receive(0, ha, now));
        CHECK(!a.receive(2, hb, now));
    }
};

const std::vector<uint8_t> kOpus = {0x78, 1, 2, 3, 4, 5, 6, 7, 8, 9};

} // namespace

TEST_CASE("voice link: a frame goes through, locked, and comes out the same") {
    Pair p;
    CHECK(p.a.peer_on(2, p.now));
    CHECK(p.b.peer_on(0, p.now));
    const auto out = p.a.frame(2, 7, kOpus);
    CHECK(!out.empty());
    // (the voice isn't in it as it was)
    CHECK(std::search(out.begin(), out.end(), kOpus.begin() + 1, kOpus.end()) == out.end());
    const auto got = p.b.receive(0, out, p.now);
    CHECK(got.has_value());
    if (got) {
        CHECK_EQ(int(got->seat), 0);
        CHECK_EQ(got->seq, 7u);
        CHECK(got->opus == kOpus);
    }
}

TEST_CASE("voice link: a frame had twice, changed, or for another seat is refused") {
    Pair p;
    const auto out = p.a.frame(2, 1, kOpus);
    CHECK(p.b.receive(0, out, p.now).has_value());
    CHECK(!p.b.receive(0, out, p.now).has_value()); // (played twice)
    auto changed = p.a.frame(2, 2, kOpus);
    changed.back() ^= 1;
    CHECK(!p.b.receive(0, changed, p.now).has_value());
    // (from seat 0 to seat 2, said to come from seat 1: another nonce, refused)
    CHECK(!p.b.receive(1, p.a.frame(2, 3, kOpus), p.now).has_value());
    // (late but not had: taken; too old for the window: refused)
    CHECK(p.b.receive(0, p.a.frame(2, 100, kOpus), p.now).has_value());
    CHECK(p.b.receive(0, p.a.frame(2, 90, kOpus), p.now).has_value());
    CHECK(!p.b.receive(0, p.a.frame(2, 30, kOpus), p.now).has_value());
}

TEST_CASE("voice link: nothing to or from a seat whose voice is off, or gone quiet") {
    Pair p(true, false);
    CHECK(!p.a.peer_on(2, p.now));
    CHECK(p.a.peer_has_voice(2, p.now));
    CHECK(p.a.frame(2, 1, kOpus).empty());
    // (b turns its voice on: a's frames go to it from then)
    CHECK(!p.a.receive(2, p.b.hello(true, p.now), p.now));
    CHECK(!p.a.frame(2, 1, kOpus).empty());
    // (no hello for longer than kPeerQuiet: gone)
    const auto later = p.now + VoiceLink::kPeerQuiet + std::chrono::seconds(1);
    CHECK(!p.a.peer_on(2, later));
    CHECK(!p.a.peer_has_voice(2, later));
}

TEST_CASE("voice link: another room's frames, or a new player in the seat, don't unlock") {
    Pair p;
    VoiceLink other;
    other.reset(0x99, 0);
    const auto h = other.hello(true, p.now);
    // (a new player in seat 0 with another key: its hello replaces the old key; the old player's frames fail)
    const auto old_frame = p.a.frame(2, 5, kOpus);
    CHECK(!p.b.receive(0, h, p.now));
    CHECK(!p.b.receive(0, old_frame, p.now).has_value());
    // (hellos only once a second, or at once when on/off changes)
    VoiceLink c;
    c.reset(1, 1);
    CHECK(!c.hello(true, p.now).empty());
    CHECK(c.hello(true, p.now + std::chrono::milliseconds(500)).empty());
    CHECK(!c.hello(false, p.now + std::chrono::milliseconds(600)).empty());
    CHECK(!c.hello(false, p.now + std::chrono::milliseconds(1700)).empty());
}
