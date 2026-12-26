#include "test.hpp"

#include "net/digest.hpp"
#include "net/direct.hpp"
#include "net/pace.hpp"
#include "net/test_line.hpp"
#include "net/session.hpp"
#include "net/stun.hpp"
#include "net/update.hpp"
#include "../tools/listing_check.hpp"
#include "../tools/relay_keeper.hpp"
#include "../tools/room_return.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

using namespace net;

namespace {

// What a session's callbacks saw, for the test to wait on.
struct Seen {
    std::mutex lock;
    std::condition_variable changed;
    bool started = false;
    StartInfo start;
    std::vector<std::pair<uint64_t, InputBytes>> inputs[kMaxSeats];
    std::optional<uint64_t> idle[kMaxSeats];
    int desyncs = 0;

    Session::Callbacks callbacks() {
        Session::Callbacks cb;
        cb.started = [this](const StartInfo& i) {
            std::lock_guard g(lock);
            started = true, start = i;
            changed.notify_all();
        };
        cb.input = [this](uint8_t seat, uint64_t frame, const InputBytes& in) {
            std::lock_guard g(lock);
            inputs[seat].push_back({frame, in});
            changed.notify_all();
        };
        cb.idle = [this](uint8_t seat, uint64_t frame) {
            std::lock_guard g(lock);
            idle[seat] = frame;
            changed.notify_all();
        };
        cb.desync = [this](uint8_t, uint64_t) {
            std::lock_guard g(lock);
            ++desyncs;
            changed.notify_all();
        };
        return cb;
    }
    template <class F> bool wait(F done, int ms = 5000) {
        std::unique_lock g(lock);
        return changed.wait_for(g, std::chrono::milliseconds(ms), done);
    }
};

} // namespace

namespace {
// A line simulated for net::LinePace: the buttons' datagrams all the time, 4.4 MB sent from `at` seconds, the line's speed
// (KB/s) and one-way delay (ms) changed at 45 s. The seconds the 4.4 MB took to arrive.
double paced(double speed, double speed_then, double way, double way_then, double at, bool old = false) {
    using Clock = std::chrono::steady_clock;
    LinePace pace(256e3, 16e6);
    pace.set_old_jump(old);
    const std::size_t size = 4'400'000;
    const Clock::time_point zero{std::chrono::seconds(1000)};
    std::multimap<double, std::pair<uint32_t, uint32_t>> back;
    std::multimap<double, std::size_t> coming;
    double free_at = 0, last = 0, tokens = 0, start = 0;
    std::size_t left = 0, got = 0;
    for (int64_t us = 0; us < 90'000'000; us += 1000) {
        const double t = static_cast<double>(us) / 1e6;
        const double rate = (t < 45 ? speed : speed_then) * 1e3, trip = (t < 45 ? way : way_then) / 1e3;
        const auto send = [&](std::size_t bytes, bool bulk) {
            free_at = std::max(free_at, t) + static_cast<double>(bytes) / rate;
            last = std::max(last, free_at + trip);
            pace.on_sent(static_cast<uint32_t>(us), bytes);
            back.emplace(last + trip, std::pair{static_cast<uint32_t>(us), static_cast<uint32_t>(static_cast<int64_t>(last * 1e6))});
            if (bulk) coming.emplace(last, bytes);
        };
        if (us % 17'000 == 0) send(560, false);
        // (one at 10 s, so that the line's speed is known)
        if (us == 10'000'000 || us == static_cast<int64_t>(at * 1e6)) left = size, got = 0, start = t, coming.clear();
        tokens = std::min(tokens + pace.rate() / 1e3, std::max(1100.0, pace.rate() * 0.003));
        bool held = false;
        while (left && !held)
            if (tokens < 1100) held = true;
            else {
                const std::size_t n = std::min<std::size_t>(left, 1072);
                tokens -= 1100, left -= n, send(n, true);
            }
        for (auto i = coming.begin(); i != coming.end() && i->first <= t; i = coming.erase(i)) got += i->second;
        if (start > 10 && got >= size) return t - start;
        for (auto i = back.begin(); i != back.end() && i->first <= t; i = back.erase(i))
            pace.on_echo(i->second.first, i->second.second, zero + std::chrono::microseconds(us));
        pace.on_rtt(static_cast<int>(2000 * trip));
        pace.update(zero + std::chrono::microseconds(us), held);
    }
    return 1e9;
}
} // namespace

TEST_CASE("net pace: a delay that jumps isn't a full line") {
    CHECK(paced(20000, 20000, 40, 110, 48, true) > 10); // (as before: at its least for 10 s)
    CHECK(paced(20000, 20000, 40, 110, 48) < 3);        // (as only the buttons go)
    CHECK(paced(20000, 20000, 40, 50, 48) < 2);
    CHECK(paced(4000, 4000, 40, 110, 44.7) < 4);   // (in the middle of a send)
    CHECK(paced(20000, 20000, 40, 110, 45.1) < 4); // (and one begun just after)
}

TEST_CASE("net pace: a line as it was, or fallen, sent to as before") {
    for (const double then : {4000.0, 1000.0})
        CHECK(paced(4000, then, 40, 40, 48) < 1.02 * paced(4000, then, 40, 40, 48, true));
    CHECK(paced(1000, 1000, 40, 40, 48) < 1.02 * paced(1000, 1000, 40, 40, 48, true));
    CHECK(paced(4000, 500, 40, 40, 44.7) < 1.02 * paced(4000, 500, 40, 40, 44.7, true));
}

TEST_CASE("net pace: a send after a rest, the line shared: from its own share, less only what the others grew by") {
    using Clock = std::chrono::steady_clock;
    for (const double grown : {0.0, 150e3, 1e6}) {
        LinePace pace(256e3, 16e6);
        const Clock::time_point zero{std::chrono::seconds(1000)};
        std::multimap<int64_t, std::pair<uint32_t, uint32_t>> back;
        double free_at = 0, tokens = 0, before = 0;
        for (int64_t us = 0; us <= 12'000'000; us += 1000) { // (10 s of sending over 400 KB/s beside others at 600, a rest, a send)
            const bool sending = us < 10'000'000, again = us == 12'000'000;
            tokens = std::min(tokens + pace.rate() / 1e3, 3300.0);
            while (sending && tokens >= 1100) {
                free_at = std::max(free_at, static_cast<double>(us)) + 1100 / 0.4;
                tokens -= 1100, pace.on_sent(static_cast<uint32_t>(us), 1100);
                back.emplace(static_cast<int64_t>(free_at) + 40'000, std::pair{static_cast<uint32_t>(us), static_cast<uint32_t>(free_at + 20'000)});
            }
            for (auto i = back.begin(); i != back.end() && i->first <= us; i = back.erase(i))
                pace.on_echo(i->second.first, i->second.second, zero + std::chrono::microseconds(us));
            pace.on_rtt(40);
            if (again) before = pace.line();
            pace.update(zero + std::chrono::microseconds(us), sending || again, sending ? 600e3 : again ? 600e3 + grown : 0);
        }
        CHECK(before > 300e3);
        if (grown == 0.0) CHECK(pace.line() >= before && pace.line() < 1.05 * before); // (no queue for a round: 3% more)
        else CHECK(pace.line() >= std::max(before / 4, before - grown) && pace.line() < 1.05 * std::max(before / 4, before - grown));
    }
}

TEST_CASE("net digests: SHA-1, HMAC-SHA1 and MD5 as their RFCs' examples") {
    auto hex = [](std::span<const uint8_t> d) {
        std::string s;
        for (uint8_t b : d) s += "0123456789abcdef"[b >> 4], s += "0123456789abcdef"[b & 15];
        return s;
    };
    CHECK_EQ(hex(sha1(bytes_of("abc"))), std::string("a9993e364706816aba3e25717850c26c9cd0d89d"));
    CHECK_EQ(hex(sha1(bytes_of("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"))),
             std::string("84983e441c3bd26ebaae4aa1f95129e5e54670f1"));
    CHECK_EQ(hex(md5(bytes_of(""))), std::string("d41d8cd98f00b204e9800998ecf8427e"));
    CHECK_EQ(hex(md5(bytes_of("message digest"))), std::string("f96b697d7cb7938d525a2f31aaf161d0"));
    CHECK_EQ(hex(hmac_sha1(bytes_of("key"), bytes_of("The quick brown fox jumps over the lazy dog"))),
             std::string("de7c9b85b8b78aa6bc8a7a36f70a90701c9db4d9"));
}

TEST_CASE("net stun: a binding request, and an answer's address read back") {
    const auto id = stun::new_transaction();
    const auto request = stun::binding_request(id);
    CHECK(stun::is_stun(request));
    // An answer: 203.0.113.9:40000, XOR-MAPPED-ADDRESS as RFC 5389 has it.
    std::vector<uint8_t> answer = {0x01, 0x01, 0x00, 0x0C, 0x21, 0x12, 0xA4, 0x42};
    answer.insert(answer.end(), id.begin(), id.end());
    const uint16_t port = 40000 ^ 0x2112;
    const uint32_t ip = (203u << 24 | 0u << 16 | 113u << 8 | 9u) ^ 0x2112A442u;
    const uint8_t attribute[] = {0x00, 0x20, 0x00, 0x08, 0x00, 0x01, static_cast<uint8_t>(port >> 8), static_cast<uint8_t>(port),
                                 static_cast<uint8_t>(ip >> 24), static_cast<uint8_t>(ip >> 16), static_cast<uint8_t>(ip >> 8),
                                 static_cast<uint8_t>(ip)};
    answer.insert(answer.end(), std::begin(attribute), std::end(attribute));
    const auto m = stun::parse(answer);
    CHECK(m.has_value());
    CHECK_EQ(m->type, stun::kBindingSuccess);
    CHECK(m->id == id);
    const auto a = m->xor_address(stun::kXorMappedAddress);
    CHECK(a.has_value());
    CHECK_EQ(a->str(), std::string("203.0.113.9:40000"));
    CHECK(!stun::is_stun(std::vector<uint8_t>{'S', 'K', 1, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}));
    CHECK_EQ(parse_address("10.1.2.3:47000")->str(), std::string("10.1.2.3:47000"));
    CHECK(!parse_address("10.1.2:47000"));
}

namespace {
// A pace on a made-up line, a turn a millisecond: pieces of 1200 bytes sent as its rate lets them, each answered
// `rtt` ms later while `alive`.
struct PaceBench {
    net::LinePace pace{256e3, 16e6};
    net::LinePace::Clock::time_point now{std::chrono::seconds(1000)};
    uint32_t us = 0;
    double tokens = 0;
    int rtt = 40;
    bool unanswered = false; // (the oldest piece without its answer)
    std::deque<std::pair<uint32_t, uint32_t>> going; // (when its answer comes, its stamp)
    double sent = 0;
    void run(int ms, bool alive) {
        pace.on_rtt(rtt);
        for (int i = 0; i < ms; ++i) {
            now += std::chrono::milliseconds(1), us += 1000;
            bool answered = false;
            while (alive && !going.empty() && going.front().first <= us) {
                pace.on_echo(going.front().second, going.front().second + static_cast<uint32_t>(rtt) * 500, now);
                going.pop_front(), answered = true;
            }
            pace.unanswered(unanswered && !answered);
            pace.update(now, true);
            tokens = std::min(tokens + pace.rate() / 1000, std::max(2400.0, pace.rate() * 0.003));
            for (; tokens >= 1200; tokens -= 1200) {
                pace.on_sent(us, 1200), sent += 1200, unanswered = true;
                if (alive) going.push_back({us + static_cast<uint32_t>(rtt) * 1000, us});
            }
        }
    }
};
} // namespace

TEST_CASE("net pace: nothing acknowledged, it never speeds up, then only a trickle; at the first answer as before") {
    PaceBench b;
    b.run(5000, true);
    const double healthy = b.pace.rate();
    CHECK(healthy > 256e3);
    CHECK(!b.pace.stuck());
    b.going.clear();
    for (int i = 0; i < 9; ++i) { // (a short cut: no faster (the measures before it good for 250 ms more), not yet held)
        b.run(100, false);
        CHECK(b.pace.rate() <= healthy * 1.3);
        CHECK(!b.pace.stuck());
    }
    b.run(200, false);
    CHECK(b.pace.stuck());
    b.sent = 0;
    b.run(60000, false); // (a minute dead: 14 MB/s before, issue 52)
    CHECK(b.sent <= 61 * net::LinePace::kLeast);
    CHECK(b.sent >= 59 * net::LinePace::kLeast * 0.9); // (and still trying)
    b.run(200, true);
    CHECK(!b.pace.stuck());
    CHECK(b.pace.rate() >= healthy * 0.7);
}

TEST_CASE("net pace: a far player's answers, 400 ms away, never taken for none") {
    PaceBench b;
    b.rtt = 400;
    for (int i = 0; i < 100; ++i) {
        b.run(100, true);
        CHECK(!b.pace.stuck());
    }
    CHECK(b.pace.rate() > 256e3);
}

TEST_CASE("net session: a host alone, a player joining the game in progress and taking the empty cabinet") {
    Seen host_seen, guest_seen;
    std::atomic<bool> wanted{false};
    auto host_cb = host_seen.callbacks();
    host_cb.state_wanted = [&] { wanted = true; };
    uint64_t taken_at = 0;
    auto guest_cb = guest_seen.callbacks();
    guest_cb.taken = [&](uint8_t seat, uint64_t frame) {
        std::lock_guard g(guest_seen.lock);
        if (seat == 1) taken_at = frame;
        guest_seen.changed.notify_all();
    };
    Session host(std::move(host_cb), 42);
    CHECK(host.host("host", 2));
    host.start(StartInfo{}); // alone: seat 2 empty
    CHECK(host_seen.wait([&] { return host_seen.started; }));
    for (uint64_t f = 1; f <= 100; ++f) host.local_input(f, {static_cast<uint8_t>(f), 0xFF, 0xFF, 0xFF});
    // (none for the empty cabinet, made by the host: 8 frames past its own, kOpenAhead)
    CHECK(host_seen.wait([&] { return host_seen.inputs[1].size() == 108; }));
    CHECK(host_seen.inputs[1].back().second == (InputBytes{0xFF, 0xFF, 0xFF, 0xFF}));

    GameInfo game{host.session_id(), 42, "host", 2, 1, true, Address{0x7F000001u, host.port()}, {}};
    Session guest(std::move(guest_cb), 42);
    CHECK(guest.join(game, "guest"));
    for (int i = 0; i < 300 && !wanted; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(wanted.load());
    host.send_state(60, std::vector<uint8_t>(5000, 0x77));
    CHECK(guest_seen.wait([&] { return guest_seen.started; }));
    CHECK_EQ(guest_seen.start.my_seat, 1);
    CHECK(guest_seen.start.state_frame.has_value() && *guest_seen.start.state_frame == 60u);
    CHECK(guest_seen.start.state == std::vector<uint8_t>(5000, 0x77));
    // Every input from the state's frame on comes to it (issue 22: never the game's whole history, frame 1 on): the
    // host's to 100, and none for its cabinet, 8 past the host's.
    CHECK(guest_seen.wait([&] { return guest_seen.inputs[0].size() == 41 && guest_seen.inputs[1].size() == 49; }));
    CHECK_EQ(guest_seen.inputs[0].front().first, 60u);
    CHECK_EQ(guest_seen.inputs[1].front().first, 60u);
    guest.local_input(101, {0x00, 0x00, 0x00, 0x00}); // (not its cabinet yet: dropped)
    guest.take_seat();
    CHECK(guest_seen.wait([&] { return taken_at != 0; }));
    // the host's next frame for it (8 past its own) and a margin, 117, then the next multiple of 32 (a seat is taken from
    // one: rollback keeps those frames, session.cpp kSeatFrameEvery)
    CHECK_EQ(taken_at, 128u);
    for (uint64_t f = 101; f <= 130; ++f) {
        host.local_input(f, {static_cast<uint8_t>(f), 0xFF, 0xFF, 0xFF});
        guest.local_input(f, {0x10, 0xFF, 0xFE, 0xFF});
    }
    CHECK(host_seen.wait([&] { return host_seen.inputs[1].size() == 130; }));
    bool right = true;
    for (const auto& [f, in] : host_seen.inputs[1])
        right = right && (f < taken_at ? in == InputBytes{0xFF, 0xFF, 0xFF, 0xFF} : in == InputBytes{0x10, 0xFF, 0xFE, 0xFF});
    CHECK(right); // none up to the hand-over, the player's from it
}

// A joiner still catching up asks for its cabinet from where it will meet the others (0.1.0-preview5.1): the host hands
// it over from that frame, never before its own choice (its next frame for it and a margin), at most a minute ahead.
static uint64_t taken_when_asked(uint64_t asked, uint64_t at = 0, double rate = 0) {
    Seen host_seen, guest_seen;
    std::atomic<bool> wanted{false};
    auto host_cb = host_seen.callbacks();
    host_cb.state_wanted = [&] { wanted = true; };
    uint64_t taken_at = 0;
    auto guest_cb = guest_seen.callbacks();
    guest_cb.taken = [&](uint8_t seat, uint64_t frame) {
        std::lock_guard g(guest_seen.lock);
        if (seat == 1) taken_at = frame;
        guest_seen.changed.notify_all();
    };
    Session host(std::move(host_cb), 42);
    CHECK(host.host("host", 2));
    host.start(StartInfo{});
    CHECK(host_seen.wait([&] { return host_seen.started; }));
    for (uint64_t f = 1; f <= 100; ++f) host.local_input(f, {static_cast<uint8_t>(f), 0xFF, 0xFF, 0xFF});
    GameInfo game{host.session_id(), 42, "host", 2, 1, true, Address{0x7F000001u, host.port()}, {}};
    Session guest(std::move(guest_cb), 42);
    CHECK(guest.join(game, "guest"));
    for (int i = 0; i < 300 && !wanted; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    host.send_state(90, std::vector<uint8_t>(1000, 0x11));
    CHECK(guest_seen.wait([&] { return guest_seen.started; }));
    guest.take_seat(asked, at, rate);
    CHECK(guest_seen.wait([&] { return taken_at != 0; }));
    return taken_at;
}

// (a seat is taken from a multiple of 32: rollback keeps those frames, session.cpp kSeatFrameEvery)
static constexpr uint64_t seat_frame(uint64_t f) { return (f + 31) / 32 * 32; }

TEST_CASE("net session: a joiner catching up asks for its cabinet from a later frame") {
    CHECK_EQ(taken_when_asked(0), seat_frame(117));            // (none asked: the host's own choice, 109 + 8)
    CHECK_EQ(taken_when_asked(2000), seat_frame(2000));        // (where it will have caught up)
    CHECK_EQ(taken_when_asked(50), seat_frame(117));           // (never before the host's own choice)
    CHECK_EQ(taken_when_asked(99999), seat_frame(117 + 3600)); // (a minute ahead at most)
}

TEST_CASE("net session: the meeting worked out where the room really is, from the joiner's frame and speed") {
    // (the host at 101; a joiner at 50 running twice the game's speed: 51 frames to gain at 57.52 a second, 0.89 s,
    // half again and a second's margin: 101 + 134. Its own guess (120) was too early: the room would have waited)
    CHECK_EQ(taken_when_asked(120, 50, 2 * 57.52), seat_frame(235));
    CHECK_EQ(taken_when_asked(2000, 50, 2 * 57.52), seat_frame(2000));        // (its own guess later: that one)
    CHECK_EQ(taken_when_asked(120, 50, 1.02 * 57.52), seat_frame(117 + 3600)); // (not gaining on the room: as late as allowed)
}

TEST_CASE("net session: two machines on this one, inputs each frame, a hash, a goodbye") {
    Seen host_seen, guest_seen;
    Session host(host_seen.callbacks(), 42);
    CHECK(host.host("host", 2));
    GameInfo game{host.session_id(), 42, "host", 2, 1, false, Address{0x7F000001u, host.port()}, {}};
    {
        Session wrong(Seen{}.callbacks(), 43);
        CHECK(!wrong.join(game, "other build"));
    }
    // Each player's own cabinet: the host's, and the guest's (sent once it
    // has its seat; backup RAM in many fragments).
    std::vector<uint8_t> host_backup(128 * 1024), guest_backup(128 * 1024);
    for (std::size_t i = 0; i < host_backup.size(); ++i)
        host_backup[i] = static_cast<uint8_t>(i * 7), guest_backup[i] = static_cast<uint8_t>(i * 3 + 1);
    host.set_cabinet(std::vector<uint8_t>(128, 0x5A), host_backup);
    auto guest = std::make_unique<Session>(guest_seen.callbacks(), 42);
    guest->set_cabinet(std::vector<uint8_t>(128, 0xA5), guest_backup);
    CHECK(guest->join(game, "guest"));
    for (int i = 0; i < 300 && !host.all_seats_taken(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(host.all_seats_taken());
    CHECK_EQ(host.ready_players(), 2u);
    CHECK(host.players() == std::vector<std::string>({"host", "guest"}));

    StartInfo info;
    info.clock = 123456;
    host.start(info);
    CHECK(guest_seen.wait([&] { return guest_seen.started; }));
    CHECK_EQ(guest_seen.start.my_seat, 1);
    CHECK_EQ(guest_seen.start.seats, 2);
    CHECK_EQ(guest_seen.start.clock, 123456);
    CHECK(guest_seen.start.eeprom.size() == 2 && guest_seen.start.eeprom[0] == std::vector<uint8_t>(128, 0x5A) &&
          guest_seen.start.eeprom[1] == std::vector<uint8_t>(128, 0xA5));
    CHECK(guest_seen.start.backup.size() == 2 && guest_seen.start.backup[0] == host_backup &&
          guest_seen.start.backup[1] == guest_backup);
    CHECK(host_seen.wait([&] { return host_seen.started; }));
    CHECK(host_seen.start.backup.size() == 2 && host_seen.start.backup[1] == guest_backup);
    CHECK(guest_seen.start.names == std::vector<std::string>({"host", "guest"}));

    // Inputs: frames 10-209 from each, a frame skipped now and then (held).
    for (uint64_t f = 10; f < 210; ++f) {
        if (f % 37 == 0) continue;
        host.local_input(f, {static_cast<uint8_t>(f), 1, 2, 3});
        guest->local_input(f, {static_cast<uint8_t>(f + 100), 4, 5, 6});
    }
    CHECK(guest_seen.wait([&] { return guest_seen.inputs[0].size() == 200; }));
    CHECK(host_seen.wait([&] { return host_seen.inputs[1].size() == 200; }));
    bool in_order = true;
    for (std::size_t k = 0; k < 200; ++k) {
        const uint64_t f = 10 + k, held = f % 37 == 0 ? f - 1 : f;
        in_order = in_order && guest_seen.inputs[0][k].first == f && guest_seen.inputs[0][k].second[0] == static_cast<uint8_t>(held) &&
                   host_seen.inputs[1][k].first == f && host_seen.inputs[1][k].second[0] == static_cast<uint8_t>(held + 100);
    }
    CHECK(in_order);
    // How each reaches the other: this PC's address, so the same network; no link for itself.
    using Link = Session::SeatView::Link;
    CHECK(host.seats()[1].link == Link::lan);
    CHECK(guest->seats()[0].link == Link::lan);
    CHECK(host.seats()[0].link == Link::none);

    host.report_hash(120, 0xABC);
    guest->report_hash(120, 0xABD); // (different)
    CHECK(host_seen.wait([&] { return host_seen.desyncs > 0; }));
    CHECK(guest_seen.wait([&] { return guest_seen.desyncs > 0; }));

    // The guest leaves: its seat idle from the frame after its last.
    guest.reset();
    CHECK(host_seen.wait([&] { return host_seen.idle[1].has_value(); }));
    CHECK_EQ(*host_seen.idle[1], 210u);
}

// A way gone dead in play while another of the player's addresses still works (issue 52's second problem: the same way
// kept for the rest of the game): its others tested, the game moved to one that answers, inputs going both ways again
// well inside the 3 s a silent player is let go in. One way only too: ours to it dead, its to us not.
static void route_lost_case(bool both_ways) {
    Seen host_seen, guest_seen;
    std::mutex said_lock;
    std::vector<std::string> said; // (both machines' log file lines)
    auto with_detail = [&](Seen& s) {
        Session::Callbacks cb = s.callbacks();
        cb.detail = [&](const std::string& line) {
            std::lock_guard g(said_lock);
            said.push_back(line);
        };
        return cb;
    };
    Session host(with_detail(host_seen), 42);
    CHECK(host.host("host", 2));
    const std::vector<Address> others = host.candidates(); // (this PC's own networks: the routes besides loopback)
    if (others.empty()) return; // (a machine on no network: no other route to try)
    GameInfo game{host.session_id(), 42, "host", 2, 1, false, Address{0x7F000001u, host.port()}, others};
    Session guest(with_detail(guest_seen), 42);
    CHECK(guest.join(game, "guest"));
    for (int i = 0; i < 300 && !host.all_seats_taken(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(host.all_seats_taken());
    if (!host.all_seats_taken()) return;
    host.start(StartInfo{});
    CHECK(guest_seen.wait([&] { return guest_seen.started; }));
    uint64_t f = 10;
    const auto play = [&](std::chrono::milliseconds how_long) { // (both pressing, a frame each 17 ms)
        const auto until = std::chrono::steady_clock::now() + how_long;
        while (std::chrono::steady_clock::now() < until) {
            host.local_input(f, {static_cast<uint8_t>(f), 1, 2, 3});
            guest.local_input(f, {static_cast<uint8_t>(f + 100), 4, 5, 6});
            ++f;
            std::this_thread::sleep_for(std::chrono::milliseconds(17));
        }
    };
    play(std::chrono::milliseconds(1500));
    // The guest's way to the host dead from now on (the way it is on: loopback); the host's to it too, or not.
    TestLine to_host, to_guest;
    to_host.cuts.push_back({0, 0, 1e9, true});
    to_guest.cuts.push_back({1, 0, 1e9, true});
    guest.set_test_line(to_host);
    if (both_ways) host.set_test_line(to_guest);
    const uint64_t cut_at = f;
    play(std::chrono::milliseconds(4000));
    const uint64_t end = f;
    // Every frame from the cut on came both ways, nobody let go.
    const auto has = [&](Seen& s, uint8_t seat, uint64_t frame) { // (s.lock held: in its wait, or taken here)
        return std::any_of(s.inputs[seat].begin(), s.inputs[seat].end(), [&](const auto& in) { return in.first == frame; });
    };
    CHECK(host_seen.wait([&] { return has(host_seen, 1, end - 1); }));
    CHECK(guest_seen.wait([&] { return has(guest_seen, 0, end - 1); }));
    {
        std::lock_guard g(host_seen.lock);
        CHECK(has(host_seen, 1, cut_at + 10));
        CHECK(!host_seen.idle[1].has_value());
    }
    {
        std::lock_guard g(guest_seen.lock);
        CHECK(!guest_seen.idle[0].has_value());
    }
    std::lock_guard g(said_lock);
    const auto said_it = [&](const std::string& what) {
        return std::any_of(said.begin(), said.end(), [&](const std::string& s) { return s.find(what) != std::string::npos; });
    };
    // (dead both ways, both look for another at once: the first to move is followed by the other, which then says no move
    // of its own; either's will do. macOS's CI failed now and then on the guest's alone, 2026-12-18 to 21)
    CHECK(said_it("its route moved from 127.0.0.1:" + std::to_string(host.port())) ||
          (both_ways && said_it("its route moved from 127.0.0.1:" + std::to_string(guest.port()))));
}

TEST_CASE("net session: a way gone dead in play, another of the player's addresses tested and taken") {
    route_lost_case(true);
}
TEST_CASE("net session: a way dead one way only (ours to it), another taken; its own to us kept") {
    route_lost_case(false);
}

// A relay (TURN) on this machine, for one player: its allocation given at once, what comes to the relayed address passed
// on to the player, the player's Send indications passed on from there. (Permissions granted and not checked.)
class LocalRelay {
public:
    LocalRelay() {
        ok_ = server_.open(0) && outside_.open(0);
        thread_ = std::thread([this] {
            while (!stop_) {
                while (auto d = server_.receive()) from_player(*d);
                while (auto d = outside_.receive()) {
                    ++in_;
                    std::vector<uint8_t> m = header(0x0017, stun::new_transaction());
                    attribute(m, 0x0012, coded(d->from)), attribute(m, 0x0013, d->data);
                    server_.send_to(player_, closed(m));
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
    }
    ~LocalRelay() { stop_ = true, thread_.join(); }
    bool ok() const { return ok_; }
    Address server() const { return {0x7F000001u, server_.port()}; }
    int asked() const { return asked_; } // (datagrams the player sent through it)
    int in() const { return in_; }       // (and got through it)
    int logins() const { return logins_; } // (addresses given)
    std::atomic<int> refuse_refresh{0};    // (an error code for keeping the address; -1: no answer)

private:
    static std::vector<uint8_t> header(uint16_t type, const std::array<uint8_t, 12>& id) {
        // (made big enough at once: grown by its attributes, GCC 13 on Linux at -O3 warned falsely, array-bounds)
        std::vector<uint8_t> m;
        m.reserve(2048);
        for (const int b : {type >> 8, type & 0xFF, 0, 0, 0x21, 0x12, 0xA4, 0x42}) m.push_back(static_cast<uint8_t>(b));
        m.insert(m.end(), id.begin(), id.end());
        return m;
    }
    static void attribute(std::vector<uint8_t>& m, uint16_t type, const std::vector<uint8_t>& v) {
        for (const std::size_t x : {std::size_t{type} >> 8, std::size_t{type} & 0xFF, v.size() >> 8, v.size() & 0xFF}) m.push_back(static_cast<uint8_t>(x));
        m.insert(m.end(), v.begin(), v.end());
        while (m.size() % 4) m.push_back(0);
    }
    static std::vector<uint8_t> closed(std::vector<uint8_t> m) {
        m[2] = static_cast<uint8_t>((m.size() - 20) >> 8), m[3] = static_cast<uint8_t>(m.size() - 20);
        return m;
    }
    static std::vector<uint8_t> coded(const Address& a) { // (XOR-PEER-ADDRESS and XOR-RELAYED-ADDRESS)
        const uint32_t ip = a.ip ^ 0x2112A442u;
        const uint16_t port = static_cast<uint16_t>(a.port ^ 0x2112u);
        return {0, 1, static_cast<uint8_t>(port >> 8), static_cast<uint8_t>(port), static_cast<uint8_t>(ip >> 24),
                static_cast<uint8_t>(ip >> 16), static_cast<uint8_t>(ip >> 8), static_cast<uint8_t>(ip)};
    }
    void from_player(const UdpSocket::Datagram& d) {
        const auto m = stun::parse(d.data);
        if (!m) return;
        player_ = d.from;
        if (m->type == 0x0016) { // (Send)
            const auto to = m->xor_address(0x0012);
            const auto* data = m->find(0x0013);
            if (to && data) ++asked_, outside_.send_to(*to, *data);
            return;
        }
        if (const int code = refuse_refresh; m->type == 0x0004 && code != 0) {
            if (code < 0) return;
            std::vector<uint8_t> no = header(0x0114, m->id);
            attribute(no, 0x0009, {0, 0, static_cast<uint8_t>(code / 100), static_cast<uint8_t>(code % 100)});
            server_.send_to(d.from, closed(no));
            return;
        }
        if (m->type == 0x0003) ++logins_;
        std::vector<uint8_t> answer = header(static_cast<uint16_t>(m->type | 0x0100), m->id); // (each request granted)
        if (m->type == 0x0003) attribute(answer, 0x0016, coded({0x7F000001u, outside_.port()})), attribute(answer, 0x000D, {0, 0, 2, 0x58});
        server_.send_to(d.from, closed(answer));
    }
    UdpSocket server_, outside_;
    Address player_{};
    bool ok_ = false;
    std::atomic<bool> stop_{false};
    std::atomic<int> asked_{0}, in_{0}, logins_{0};
    std::thread thread_;
};
static bool within(int ms, const std::function<bool()>& done) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (!done())
        if (std::chrono::steady_clock::now() > until) return false;
        else std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return true;
}

// Issue 52's join and watch without an answer: both routers strict, the host with no relay. The address the lobby has of
// the host leads nowhere (here a socket nobody reads: its router uses another port for each it sends to), and only the
// joiner's relay hears the host's punches: the one way in is back through that relay.
TEST_CASE("net session: a join let in through our own relay, the host's addresses not reached") {
    Seen host_seen, guest_seen;
    LocalRelay relay;
    UdpSocket nowhere;
    CHECK(relay.ok() && nowhere.open(0));
    Session host(host_seen.callbacks(), 42), guest(guest_seen.callbacks(), 42);
    CHECK(host.host("host", 2));
    CHECK(guest.listen());
    guest.use_relay({relay.server()}, "user", "password");
    CHECK(within(3000, [&] { return guest.relay_address().has_value(); }));
    if (!guest.relay_address()) return;
    host.expect({*guest.relay_address()});
    const GameInfo game{host.session_id(), 42, "host", 2, 1, false, Address{}, {Address{0x7F000001u, nowhere.port()}}};
    CHECK(guest.join(game, "guest"));
    CHECK(within(8000, [&] { return guest.greeted(); }));
    CHECK(within(3000, [&] { return host.all_seats_taken(); })); // (its cabinet's settings come after the welcome)
    if (!guest.greeted()) return;
    // (both say so: the host too, told by the guest's status, sees only an address on the internet)
    Session::Status status;
    status.platform = Session::Status::Platform::windows;
    guest.set_status(status);
    host.start(StartInfo{});
    CHECK(guest_seen.wait([&] { return guest_seen.started; }));
    CHECK(within(5000, [&] { return (host.seats()[1].status.relayed & 1) != 0; }));
}

// The same, watching a room whose first host has left: the host is seat 2 then, and a spectator not yet let in took a
// welcome only from an address the lobby gave.
TEST_CASE("net session: watching let in through our own relay after the room's host changed") {
    Seen first_seen, second_seen, watcher_seen;
    LocalRelay relay;
    UdpSocket nowhere;
    CHECK(relay.ok() && nowhere.open(0));
    auto first = std::make_unique<Session>(first_seen.callbacks(), 42);
    CHECK(first->host("first", 2));
    const uint64_t id = first->session_id();
    Session second(second_seen.callbacks(), 42);
    CHECK(second.join({id, 42, "first", 2, 1, false, Address{0x7F000001u, first->port()}, {}}, "second"));
    CHECK(within(3000, [&] { return first->all_seats_taken(); }));
    first->start(StartInfo{});
    CHECK(second_seen.wait([&] { return second_seen.started; }));
    for (uint64_t f = 10; f < 40; ++f) first->local_input(f, {0, 1, 2, 3}), second.local_input(f, {4, 5, 6, 7}), std::this_thread::sleep_for(std::chrono::milliseconds(5));
    first->leave();
    CHECK(within(6000, [&] { return second.hosting(); }));
    first.reset();
    if (!second.hosting()) return;
    Session watcher(watcher_seen.callbacks(), 42);
    CHECK(watcher.listen());
    watcher.use_relay({relay.server()}, "user", "password");
    CHECK(within(3000, [&] { return watcher.relay_address().has_value(); }));
    if (!watcher.relay_address()) return;
    second.expect({*watcher.relay_address()});
    CHECK(watcher.watch({id, 42, "second", 2, 1, true, Address{}, {Address{0x7F000001u, nowhere.port()}}}, "watcher"));
    CHECK(within(8000, [&] { return watcher.greeted(); }));
}

// A relay come only after the join was first asked (none from the lobby then): used at once, with the host's addresses as
// the lobby has them now.
TEST_CASE("net session: a join let in through a relay that came while waiting") {
    Seen host_seen, guest_seen;
    LocalRelay relay;
    UdpSocket nowhere;
    CHECK(relay.ok() && nowhere.open(0));
    Session host(host_seen.callbacks(), 42), guest(guest_seen.callbacks(), 42);
    CHECK(host.host("host", 2));
    CHECK(guest.listen());
    CHECK(guest.join({host.session_id(), 42, "host", 2, 1, false, Address{}, {Address{0x7F000001u, nowhere.port()}}}, "guest"));
    CHECK(!within(2500, [&] { return guest.greeted(); }));
    guest.use_relay({relay.server()}, "user", "password");
    CHECK(within(3000, [&] { return guest.relay_address().has_value(); }));
    if (!guest.relay_address()) return;
    host.expect({*guest.relay_address()}); // (the lobby's word of the new address, tools/relay_keeper.hpp)
    CHECK(within(8000, [&] { return guest.greeted(); }));
}
TEST_CASE("net session: a join let in at the host's addresses asked of the lobby again") {
    Seen host_seen, guest_seen;
    UdpSocket nowhere;
    CHECK(nowhere.open(0));
    Session host(host_seen.callbacks(), 42), guest(guest_seen.callbacks(), 42);
    CHECK(host.host("host", 2));
    CHECK(guest.join({host.session_id(), 42, "host", 2, 1, false, Address{}, {Address{0x7F000001u, nowhere.port()}}}, "guest"));
    CHECK(!within(1000, [&] { return guest.greeted(); }));
    guest.host_at({Address{0x7F000001u, host.port()}});
    CHECK(within(3000, [&] { return guest.greeted(); }));
}

// A relay come to a player already in: the others told (its status), so that their routes have that way too.
TEST_CASE("net session: a relay that comes to a player in the room is told to the others") {
    Seen host_seen, guest_seen;
    LocalRelay relay;
    CHECK(relay.ok());
    std::atomic<int> told{0};
    auto cb = host_seen.callbacks();
    cb.detail = [&](const std::string& line) { told += line.find("can be reached through its relay") != std::string::npos; };
    Session host(std::move(cb), 42), guest(guest_seen.callbacks(), 42);
    CHECK(host.host("host", 2));
    CHECK(guest.join({host.session_id(), 42, "host", 2, 1, false, Address{0x7F000001u, host.port()}, {}}, "guest"));
    CHECK(within(3000, [&] { return host.all_seats_taken(); }));
    Session::Status status;
    status.platform = Session::Status::Platform::windows;
    guest.set_status(status);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK_EQ(told.load(), 0);
    guest.use_relay({relay.server()}, "user", "password");
    CHECK(within(6000, [&] { return told > 0; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(2500)); // (the next status: said once)
    CHECK_EQ(told.load(), 1);
}

// Two players whose routers let nothing in, each with a relay: the game through one relay both ways, half of it to a
// player (what the relay bills). In 0.2.2 each took the other's relay for a straight way and sent there: all of it
// billed, the link shown DIRECT, a really straight way never tried again. One opening later is still found.
TEST_CASE("net session: a joiner's country said by the lobby after they came in: their flag everywhere all the same") {
    Seen host_seen, first_seen, second_seen;
    Session host(host_seen.callbacks(), 42), first(first_seen.callbacks(), 42), second(second_seen.callbacks(), 42);
    CHECK(host.host("host", 3));
    CHECK(first.listen());
    CHECK(second.listen());
    CHECK(first.join({host.session_id(), 42, "host", 3, 1, false, Address{}, host.candidates()}, "first"));
    CHECK(within(5000, [&] { return host.seats()[1].name == "first"; }));
    CHECK(second.join({host.session_id(), 42, "host", 3, 2, false, Address{}, host.candidates()}, "second"));
    CHECK(within(5000, [&] { return host.seats()[2].name == "second" && first.seats()[2].name == "second"; }));
    CHECK(host.seats()[2].country.empty());
    host.expect(second.candidates(), "GB");
    CHECK(host.seats()[2].country == "gb");
    CHECK(host.seats()[1].country.empty()); // (only the one it was said of)
    CHECK(within(3000, [&] { return first.seats()[2].country == "gb"; }));
}

TEST_CASE("net session: the other player's relay is no straight way; a straight one is still found later") {
    Seen host_seen, guest_seen;
    LocalRelay host_relay, guest_relay;
    CHECK(host_relay.ok() && guest_relay.ok());
    Session host(host_seen.callbacks(), 42), guest(guest_seen.callbacks(), 42);
    CHECK(host.host("host", 2));
    CHECK(guest.listen());
    host.use_relay({host_relay.server()}, "user", "password");
    guest.use_relay({guest_relay.server()}, "user", "password");
    CHECK(within(3000, [&] { return host.relay_address().has_value() && guest.relay_address().has_value(); }));
    if (!host.relay_address() || !guest.relay_address()) return;
    TestLine to_host, to_guest;
    to_host.shut.push_back(host.port()), to_guest.shut.push_back(guest.port());
    guest.set_test_line(to_host), host.set_test_line(to_guest);
    host.expect(guest.candidates());
    CHECK(guest.join({host.session_id(), 42, "host", 2, 1, false, Address{}, host.candidates()}, "guest"));
    CHECK(within(8000, [&] { return host.all_seats_taken(); }));
    if (!host.all_seats_taken()) return;
    Session::Status status;
    status.platform = Session::Status::Platform::windows;
    host.set_status(status), guest.set_status(status);
    host.start(StartInfo{});
    CHECK(guest_seen.wait([&] { return guest_seen.started; }));
    uint64_t f = 10;
    const auto play = [&](int ms, const std::function<bool()>& done) {
        return within(ms, [&] {
            host.local_input(f, {static_cast<uint8_t>(f), 1, 2, 3}), guest.local_input(f, {static_cast<uint8_t>(f + 100), 4, 5, 6});
            ++f, std::this_thread::sleep_for(std::chrono::milliseconds(12));
            return done();
        });
    };
    using Link = Session::SeatView::Link;
    play(7000, [] { return false; }); // (past a second round of straight ways tried: every 5 s)
    CHECK(host.seats()[1].link == Link::relay);
    CHECK(guest.seats()[0].link == Link::relay);
    const int billed = host_relay.in() + guest_relay.in(), sent = host_relay.asked() + guest_relay.asked();
    play(2000, [] { return false; });
    const int more_billed = host_relay.in() + guest_relay.in() - billed, more_sent = host_relay.asked() + guest_relay.asked() - sent;
    CHECK(more_billed > 50);
    CHECK(more_sent * 2 > more_billed); // (about as many; none of them in 0.2.2)
    // The routers let them through: found, and the relays left.
    guest.set_test_line(TestLine{}), host.set_test_line(TestLine{});
    CHECK(play(12000, [&] { return host.seats()[1].link != Link::relay && guest.seats()[0].link != Link::relay; }));
    std::lock_guard g(host_seen.lock);
    CHECK(!host_seen.idle[1].has_value());
}

// A relay's address no longer kept: known gone (it was held for good before), so that another is asked for. A refusal of
// another kind, or no answer, only once it has run out.
TEST_CASE("turn: an address the relay no longer has is given up; an unanswered one once it runs out") {
    using std::chrono::milliseconds;
    for (const int code : {0, 437, 500, -1}) {
        LocalRelay relay;
        UdpSocket socket;
        CHECK(relay.ok() && socket.open(0));
        TurnClient turn({relay.server()}, "user", "password");
        turn.set_times(milliseconds(200), milliseconds(1500));
        const TurnClient::Send send = [&](const Address& to, std::span<const uint8_t> d) { socket.send_to(to, d); };
        const auto run = [&](int ms, const std::function<bool()>& done) {
            return within(ms, [&] {
                turn.tick(send);
                while (auto d = socket.receive()) turn.received(d->data, send);
                return done();
            });
        };
        CHECK(run(2000, [&] { return turn.relayed().has_value(); }));
        relay.refuse_refresh = code;
        if (code == 0) CHECK(!run(2500, [&] { return turn.failed(); }));         // (kept)
        else if (code == 437) CHECK(run(1000, [&] { return turn.failed(); }));   // (at once)
        else {
            CHECK(!run(1000, [&] { return turn.failed(); }));
            CHECK(run(2000, [&] { return turn.failed(); }));
        }
        CHECK_EQ(turn.relayed().has_value(), code == 0);
    }
}

TEST_CASE("relay keeper: asked soon, then further apart; from the start again once there was one") {
    using namespace std::chrono_literals;
    tools::RelayRetry r;
    const auto t = tools::RelayRetry::Clock::now();
    CHECK(!r.due(true, t));
    CHECK(!r.due(false, t));
    CHECK(!r.due(false, t + 2s));
    CHECK(r.due(false, t + 3s));
    r.failed(t + 3s);
    CHECK(!r.due(false, t + 8s));
    CHECK(r.due(false, t + 9s));
    auto now = t + 9s;
    for (int i = 0; i < 12; ++i) r.failed(now);
    CHECK(!r.due(false, now + 299s));
    CHECK(r.due(false, now + 300s));
    CHECK(!r.due(true, now + 300s));
    CHECK(!r.due(false, now + 301s));
    CHECK(r.due(false, now + 304s));
    r.never();
    CHECK(!r.due(false, now + 24h));
}

TEST_CASE("net session: a join answered straight never asks through our relay") {
    Seen host_seen, guest_seen;
    LocalRelay relay;
    CHECK(relay.ok());
    Session host(host_seen.callbacks(), 42), guest(guest_seen.callbacks(), 42);
    CHECK(host.host("host", 2));
    CHECK(guest.listen());
    guest.use_relay({relay.server()}, "user", "password");
    CHECK(within(3000, [&] { return guest.relay_address().has_value(); }));
    if (!guest.relay_address()) return;
    host.expect({*guest.relay_address()});
    CHECK(guest.join({host.session_id(), 42, "host", 2, 1, false, Address{0x7F000001u, host.port()}, {}}, "guest"));
    CHECK(within(1500, [&] { return guest.greeted(); }));
    CHECK(within(3000, [&] { return relay.in() > 0; })); // (the host's punches do come through it)
    CHECK_EQ(relay.asked(), 0);
}

TEST_CASE("net session: the host closing the room before the game starts takes the others out") {
    Session host(Seen{}.callbacks(), 42);
    CHECK(host.host("host", 2));
    Seen guest_seen;
    Session guest(guest_seen.callbacks(), 42);
    GameInfo game{host.session_id(), 42, "host", 2, 1, false, Address{0x7F000001u, host.port()}, {}};
    CHECK(guest.join(game, "guest"));
    for (int i = 0; i < 300 && host.ready_players() < 2; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK_EQ(host.ready_players(), 2u);
    CHECK(!guest.room_closed());
    host.leave(); // (its goodbye)
    bool closed = false;
    for (int i = 0; i < 300 && !closed; ++i) {
        closed = guest.room_closed();
        if (!closed) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(closed);
    CHECK(!guest.running());
}

// The host removing a player before the start (the owner's to-do, 2026-12-15): told why (removed(), the room closed for
// it), a join again refused, its seat free for someone else whom the others reach (not the address of the one before).
TEST_CASE("net session: the host removes a player before the start, someone else takes the seat") {
    auto wait = [](auto done) {
        for (int i = 0; i < 300 && !done(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return done();
    };
    using State = Session::SeatView::State;
    Session host(Seen{}.callbacks(), 42), a(Seen{}.callbacks(), 42), c(Seen{}.callbacks(), 42);
    auto b = std::make_unique<Session>(Seen{}.callbacks(), 42);
    CHECK(host.host("host", 3));
    GameInfo game{host.session_id(), 42, "host", 3, 1, false, Address{0x7F000001u, host.port()}, {}};
    CHECK(a.join(game, "alex"));
    CHECK(wait([&] { return host.ready_players() == 2; }));
    CHECK(b->join(game, "sam"));
    CHECK(wait([&] { return host.ready_players() == 3 && a.seats()[2].state == State::playing; }));
    const auto shown = host.seats()[2];
    CHECK(shown.name == "sam");
    CHECK(shown.player != 0);
    CHECK(!a.remove(2, a.seats()[2].player));     // (only the host)
    CHECK(!host.remove(2, shown.player + 1));     // (someone else than the one shown)
    CHECK(!host.remove(0, shown.player));         // (never the host)
    CHECK(host.remove(2, shown.player));
    CHECK(host.seats()[2].state == State::open);
    CHECK(wait([&] { return b->room_closed(); }));
    CHECK(b->removed());
    CHECK(!a.room_closed());
    CHECK(!a.removed());
    CHECK(wait([&] { return a.seats()[2].state == State::open; }));
    CHECK(!host.remove(2, shown.player)); // (gone already)
    b.reset(); // (its goodbye, to a room that has let it go)
    CHECK(c.join(game, "kim"));
    CHECK(wait([&] { return host.seats()[2].state == State::playing && a.seats()[2].name == "kim"; }));
    CHECK(wait([&] { return a.seats()[2].round_trip >= 0; })); // (a reaches kim: not the address of the one removed)
    CHECK(!host.running());
}

TEST_CASE("net session: a late joiner asking for its cabinet as the host leaves gets it from the new host") {
    Seen host_seen, a_seen, b_seen;
    std::atomic<bool> host_wanted{false};
    auto host_cb = host_seen.callbacks();
    host_cb.state_wanted = [&] { host_wanted = true; };
    uint64_t b_taken = 0;
    auto b_cb = b_seen.callbacks();
    b_cb.taken = [&](uint8_t seat, uint64_t frame) {
        std::lock_guard g(b_seen.lock);
        if (seat == 2) b_taken = frame;
        b_seen.changed.notify_all();
    };
    auto host = std::make_unique<Session>(std::move(host_cb), 42);
    CHECK(host->host("host", 3));
    Session a(a_seen.callbacks(), 42);
    GameInfo game{host->session_id(), 42, "host", 3, 1, false, Address{0x7F000001u, host->port()}, {}};
    CHECK(a.join(game, "a"));
    for (int i = 0; i < 300 && host->ready_players() < 2; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    host->start(StartInfo{}); // (seat 3 empty)
    CHECK(a_seen.wait([&] { return a_seen.started; }));
    for (uint64_t f = 1; f <= 50; ++f) {
        host->local_input(f, {static_cast<uint8_t>(f), 0xFF, 0xFF, 0xFF});
        a.local_input(f, {0x22, 0xFF, 0xFF, 0xFF});
    }
    CHECK(a_seen.wait([&] { return a_seen.inputs[0].size() == 50 && a_seen.inputs[2].size() == 58; })); // (the empty one 8 ahead)

    // b joins the game in progress through the host and runs on from its state.
    Session b(std::move(b_cb), 42);
    GameInfo running{host->session_id(), 42, "host", 3, 2, true, Address{0x7F000001u, host->port()}, {}};
    CHECK(b.join(running, "b"));
    for (int i = 0; i < 300 && !host_wanted; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(host_wanted.load());
    host->send_state(40, std::vector<uint8_t>(3000, 0x55));
    CHECK(b_seen.wait([&] { return b_seen.started; }));
    CHECK_EQ(b_seen.start.my_seat, 2);

    // The host's machine goes as b asks it for its cabinet (no goodbye: b's
    // request is never answered); once it's dropped, b asks a, the room's
    // host then.
    host->vanish();
    b.take_seat();
    uint64_t fed = 50; // (a's own inputs go on: the frames it hands b's cabinet over from follow them)
    for (int i = 0; i < 750; ++i) {
        a.local_input(++fed, {0x22, 0xFF, 0xFF, 0xFF});
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        std::lock_guard g(b_seen.lock);
        if (b_taken) break;
    }
    CHECK(b_seen.wait([&] { return b_taken != 0; }, 1000));
    // and a takes b's inputs from then on
    const uint64_t first = b_taken;
    for (uint64_t f = 1; f <= first + 20; ++f) b.local_input(f, {0x44, 0xFF, 0xFF, 0xFF});
    while (fed < first + 20) a.local_input(++fed, {0x22, 0xFF, 0xFF, 0xFF});
    CHECK(a_seen.wait([&] {
        for (const auto& [f, in] : a_seen.inputs[2])
            if (f >= first && in == InputBytes{0x44, 0xFF, 0xFF, 0xFF}) return true;
        return false;
    }));
}

TEST_CASE("net session: the host leaving a game in progress, the room goes on: a player joins it through the new host") {
    Seen host_seen, a_seen, b_seen;
    std::atomic<bool> a_wanted{false};
    auto a_cb = a_seen.callbacks();
    a_cb.state_wanted = [&] { a_wanted = true; };
    uint64_t b_taken = 0;
    auto b_cb = b_seen.callbacks();
    b_cb.taken = [&](uint8_t seat, uint64_t frame) {
        std::lock_guard g(b_seen.lock);
        if (seat == 0) b_taken = frame;
        b_seen.changed.notify_all();
    };
    auto host = std::make_unique<Session>(host_seen.callbacks(), 42);
    CHECK(host->host("host", 2));
    Session a(std::move(a_cb), 42);
    GameInfo game{host->session_id(), 42, "host", 2, 1, false, Address{0x7F000001u, host->port()}, {}};
    CHECK(a.join(game, "a"));
    for (int i = 0; i < 300 && host->ready_players() < 2; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    host->start(StartInfo{});
    CHECK(a_seen.wait([&] { return a_seen.started; }));
    CHECK(!a.hosting());
    for (uint64_t f = 1; f <= 50; ++f) {
        host->local_input(f, {static_cast<uint8_t>(f), 0xFF, 0xFF, 0xFF});
        a.local_input(f, {0x22, 0xFF, 0xFF, 0xFF});
    }
    CHECK(a_seen.wait([&] { return a_seen.inputs[0].size() == 50; }));

    host.reset(); // the host leaves (its goodbye): seat 1 idle, and a hosts the room now
    CHECK(a_seen.wait([&] { return a_seen.idle[0].has_value(); }));
    CHECK_EQ(*a_seen.idle[0], 51u);
    bool hosting = false;
    for (int i = 0; i < 100 && !hosting; ++i) {
        hosting = a.hosting();
        if (!hosting) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(hosting);
    for (uint64_t f = 51; f <= 80; ++f) a.local_input(f, {0x22, 0xFF, 0xFF, 0xFF}); // (seat 1: none, made by a)

    // b finds the room at a (as its beacons or the lobby would say) and takes the old host's cabinet.
    Session b(std::move(b_cb), 42);
    GameInfo moved{a.session_id(), 42, "host", 2, 1, true, Address{0x7F000001u, a.port()}, {}};
    CHECK(b.join(moved, "b"));
    for (int i = 0; i < 300 && !a_wanted; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(a_wanted.load()); // (b waits for every board's state, from a)
    a.send_state(70, std::vector<uint8_t>(3000, 0x33));
    CHECK(b_seen.wait([&] { return b_seen.started; }));
    CHECK_EQ(b_seen.start.my_seat, 0); // the old host's cabinet
    CHECK(b_seen.start.state_frame.has_value() && *b_seen.start.state_frame == 70u);
    // (from the state's frame, 70: a's to 80, and the old host's cabinet, none, filled by a 8 past its own)
    CHECK(b_seen.wait([&] { return b_seen.inputs[1].size() == 11 && b_seen.inputs[0].size() >= 11; }));
    CHECK_EQ(b_seen.inputs[1].front().first, 70u);
    b.take_seat();
    CHECK(b_seen.wait([&] { return b_taken != 0; }));
    for (uint64_t f = 81; f <= 120; ++f) {
        a.local_input(f, {0x22, 0xFF, 0xFF, 0xFF});
        b.local_input(f, {0x44, 0xFF, 0xFF, 0xFF});
    }
    CHECK(a_seen.wait([&] { return a_seen.inputs[0].size() >= 120; }));
    // seat 1 on a: the host's; its last (frame 50's) held net::kDropHeld frames, as every machine guessed it (a vanish);
    // then none; then b's from the hand-over
    InputBytes last{};
    for (const auto& [f, in] : a_seen.inputs[0])
        if (f == 50) last = in;
    CHECK_EQ(last[0], 50);
    bool right = true;
    for (const auto& [f, in] : a_seen.inputs[0])
        right = right && (f <= 50                ? in[0] == static_cast<uint8_t>(f)
                          : f >= b_taken         ? in == InputBytes{0x44, 0xFF, 0xFF, 0xFF}
                          : f < 51 + kDropHeld   ? in == last
                                                 : in == InputBytes{0xFF, 0xFF, 0xFF, 0xFF});
    CHECK(right);
}

// Every other player lost at once (issue 52: Session::held). `how`: 0 the host vanishes; 1 it says goodbye; 2 it
// vanishes, the hold not asked for (a LAN game's, gamerun without a lobby).
static void lost_alone_case(int how) {
    Seen host_seen, a_seen;
    auto host = std::make_unique<Session>(host_seen.callbacks(), 42);
    CHECK(host->host("host", 2));
    Session a(a_seen.callbacks(), 42);
    GameInfo game{host->session_id(), 42, "host", 2, 1, false, Address{0x7F000001u, host->port()}, {}};
    CHECK(a.join(game, "a"));
    if (how != 2) a.hold_when_alone(true);
    for (int i = 0; i < 300 && host->ready_players() < 2; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    host->start(StartInfo{});
    CHECK(a_seen.wait([&] { return a_seen.started; }));
    for (uint64_t f = 1; f <= 50; ++f) {
        host->local_input(f, {static_cast<uint8_t>(f), 0xFF, 0xFF, 0xFF});
        a.local_input(f, {0x22, 0xFF, 0xFF, 0xFF});
    }
    CHECK(a_seen.wait([&] { return a_seen.inputs[0].size() == 50; }));
    CHECK(!a.held());
    if (how == 1) host->leave();
    else host->vanish();
    CHECK(a_seen.wait([&] { return a_seen.idle[0].has_value(); }, 8000));
    for (int i = 0; i < 100 && !a.hosting(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(a.hosting());
    CHECK_EQ(a.held(), how == 0);
    CHECK_EQ(a.lost().has_value(), how == 0);
    if (how != 0) return;
    CHECK(a.lost()->who == "host");
    CHECK(!a.lost()->several);
    a.go_on();
    CHECK(!a.held());
    CHECK(!a.lost().has_value());
    for (uint64_t f = 51; f <= 80; ++f) a.local_input(f, {0x22, 0xFF, 0xFF, 0xFF}); // (and the game goes on, the host's cabinet idle)
    CHECK(a_seen.wait([&] { return a_seen.inputs[0].size() >= 80; }));
}
TEST_CASE("net session: the only other player gone silent: the game held until it's settled, then on as its host") { lost_alone_case(0); }
TEST_CASE("net session: the only other player leaving with a goodbye: never held") { lost_alone_case(1); }
TEST_CASE("net session: the only other player gone silent, no room to look up: hosted at once as ever") { lost_alone_case(2); }

TEST_CASE("net session: the host gone silent with another player still here: never held, the room goes on") {
    Seen host_seen, a_seen, b_seen;
    auto host = std::make_unique<Session>(host_seen.callbacks(), 42);
    CHECK(host->host("host", 3));
    Session a(a_seen.callbacks(), 42), b(b_seen.callbacks(), 42);
    GameInfo game{host->session_id(), 42, "host", 3, 1, false, Address{0x7F000001u, host->port()}, {}};
    CHECK(a.join(game, "a"));
    for (int i = 0; i < 300 && host->ready_players() < 2; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(b.join(game, "b"));
    a.hold_when_alone(true), b.hold_when_alone(true);
    for (int i = 0; i < 300 && host->ready_players() < 3; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    host->start(StartInfo{});
    CHECK(a_seen.wait([&] { return a_seen.started; }));
    CHECK(b_seen.wait([&] { return b_seen.started; }));
    for (uint64_t f = 1; f <= 50; ++f) {
        host->local_input(f, {static_cast<uint8_t>(f), 0xFF, 0xFF, 0xFF});
        a.local_input(f, {0x22, 0xFF, 0xFF, 0xFF}), b.local_input(f, {0x33, 0xFF, 0xFF, 0xFF});
    }
    CHECK(b_seen.wait([&] { return b_seen.inputs[0].size() == 50 && b_seen.inputs[1].size() == 50; }));
    host->vanish();
    CHECK(a_seen.wait([&] { return a_seen.idle[0].has_value(); }, 8000));
    CHECK(b_seen.wait([&] { return b_seen.idle[0].has_value(); }, 8000));
    CHECK(!a.held());
    CHECK(!b.held());
}

// The room's own host, its last player gone (issue 52's other side). `how`: 0 silent: asked about, the game not held
// until told to be; 1 a goodbye: nothing; 2 silent, and a player joins meanwhile: settled by itself.
static void host_alone_case(int how) {
    Seen host_seen, a_seen, b_seen;
    Session host(host_seen.callbacks(), 42);
    CHECK(host.host("host", 2));
    auto a = std::make_unique<Session>(a_seen.callbacks(), 42);
    GameInfo game{host.session_id(), 42, "host", 2, 1, false, Address{0x7F000001u, host.port()}, {}};
    CHECK(a->join(game, "a"));
    host.hold_when_alone(true), a->hold_when_alone(true);
    for (int i = 0; i < 300 && host.ready_players() < 2; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    host.start(StartInfo{});
    CHECK(a_seen.wait([&] { return a_seen.started; }));
    for (uint64_t f = 1; f <= 50; ++f) {
        host.local_input(f, {static_cast<uint8_t>(f), 0xFF, 0xFF, 0xFF});
        a->local_input(f, {0x22, 0xFF, 0xFF, 0xFF});
    }
    CHECK(host_seen.wait([&] { return host_seen.inputs[1].size() >= 50; }));
    CHECK(!host.lost_everyone());
    if (how == 1) a->leave();
    else a->vanish();
    CHECK(host_seen.wait([&] { return host_seen.idle[1].has_value(); }, 8000));
    for (int i = 0; i < 20 && !host.lost_everyone(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK_EQ(host.lost_everyone(), how != 1);
    CHECK(!host.held());
    CHECK(host.hosting());
    if (how == 1) return;
    CHECK(host.lost()->ours);
    CHECK(host.lost()->who == "a");
    CHECK(!host.lost()->several);
    host.stand_still();
    CHECK(host.held());
    if (how == 2) {
        Session b(b_seen.callbacks(), 42);
        GameInfo running{host.session_id(), 42, "host", 2, 1, true, Address{0x7F000001u, host.port()}, {}};
        CHECK(b.join(running, "b"));
        for (int i = 0; i < 500 && host.lost_everyone(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        CHECK(!host.lost_everyone());
        CHECK(!host.held());
        return;
    }
    host.go_on();
    CHECK(!host.held());
    CHECK(!host.lost_everyone());
    for (uint64_t f = 51; f <= 80; ++f) host.local_input(f, {0x11, 0xFF, 0xFF, 0xFF});
    CHECK(host_seen.wait([&] { return host_seen.inputs[1].size() >= 80; })); // (its cabinet idle, the game on)
}
TEST_CASE("net session: the host's only player gone silent: asked about, held only when told") { host_alone_case(0); }
TEST_CASE("net session: the host's only player leaving with a goodbye: nothing asked") { host_alone_case(1); }
TEST_CASE("net session: the host's only player gone silent, a player joining meanwhile: settled by itself") { host_alone_case(2); }

// What the search for a lost room does with each answer (tools/room_return.hpp), the lobby and the host made up.
TEST_CASE("room return: the lobby's and the host's answers, each to its end") {
    using R = tools::RoomReturn;
    auto run = [](std::vector<R::Ask> asks, std::vector<R::Join> joins, bool joining = true) {
        auto n = std::make_shared<std::pair<std::atomic<std::size_t>, std::atomic<std::size_t>>>();
        R::Steps s;
        s.again = std::chrono::milliseconds(20), s.full_for = std::chrono::milliseconds(60);
        s.ask = [=](const R::Stop&) { return asks[std::min<std::size_t>(n->first++, asks.size() - 1)]; };
        if (joining) s.join = [=](const R::Stop&, const std::function<void(R::Now)>&) { return joins[std::min<std::size_t>(n->second++, joins.size() - 1)]; };
        R r(std::move(s));
        for (int i = 0; i < 300 && r.end() == R::End::none; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return r.end();
    };
    using A = R::Ask;
    using J = R::Join;
    using E = R::End;
    CHECK(run({A::here}, {J::in}) == E::back);
    CHECK(run({A::here}, {}, false) == E::back);                                    // (gamerun's: found is enough)
    CHECK(run({A::no_lobby, A::no_lobby, A::here}, {J::in}) == E::back);            // (our internet down, then back)
    CHECK(run({A::gone}, {J::in}) == E::gone);
    CHECK(run({A::here}, {J::unanswered}) == E::unanswered);                        // (listed, its host dead)
    CHECK(run({A::here, A::no_lobby, A::here}, {J::unanswered, J::in}) == E::back); // (silent for our own internet's sake)
    CHECK(run({A::here, A::gone}, {J::unanswered}) == E::gone);
    CHECK(run({A::full}, {J::in}) == E::full);
    CHECK(run({A::full, A::here}, {J::in}) == E::back);                             // (our old seat let go meanwhile)
    CHECK(run({A::here}, {J::full}) == E::full);
    CHECK(run({A::here}, {J::failed, J::in}) == E::back);
    CHECK(run({A::ours}, {J::in}) == E::ours);                                      // (our own room, a player's line gone)
    CHECK(run({A::no_lobby, A::ours}, {J::in}) == E::ours);
    CHECK(run({A::here}, {J::unanswered}) == E::unanswered);
    CHECK(run({A::here, A::ours}, {J::unanswered}) == E::ours);
    { // (several lost: asked again a while, the others' next host listed meanwhile; never held while it's ours)
        R::Steps s;
        auto n = std::make_shared<std::atomic<int>>(0);
        s.again = std::chrono::milliseconds(20), s.ours_for = std::chrono::milliseconds(5000);
        s.ask = [n](const R::Stop&) { return ++*n < 5 ? A::ours : A::here; };
        s.join = [](const R::Stop&, const std::function<void(R::Now)>&) { return J::in; };
        R r(std::move(s));
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        CHECK(!r.stand_still());
        for (int i = 0; i < 300 && r.end() == E::none; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(r.end() == E::back);
        CHECK(r.stand_still());
    }
    { // (no answer: held after 2 s, not before)
        R::Steps s;
        s.ask = [](const R::Stop&) { return A::no_lobby; };
        R r(std::move(s));
        std::this_thread::sleep_for(std::chrono::milliseconds(1000));
        CHECK(!r.stand_still());
        std::this_thread::sleep_for(std::chrono::milliseconds(1200));
        CHECK(r.stand_still());
    }
    { // (given up: nothing decided, its thread let go at once)
        R::Steps s;
        s.ask = [](const R::Stop&) { return A::no_lobby; };
        const auto from = std::chrono::steady_clock::now();
        {
            R r(std::move(s));
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            CHECK(r.now() == R::Now::no_internet);
            r.cancel();
            CHECK(r.end() == E::none);
        }
        CHECK(std::chrono::steady_clock::now() - from < std::chrono::milliseconds(1000));
    }
}

TEST_CASE("net session: a failed send is for the log file only, not the room page") {
    std::mutex lock;
    std::string shown, detail;
    Session::Callbacks cb;
    cb.log = [&](const std::string& s) { std::lock_guard g(lock); shown += s + "\n"; };
    cb.detail = [&](const std::string& s) { std::lock_guard g(lock); detail += s + "\n"; };
    Session s(std::move(cb), 42);
    CHECK(s.join(GameInfo{1, 42, "host", 2, 1, false, Address{0, 0}, {}}, "a")); // (0.0.0.0:0: no system sends to it)
    bool told = false;
    for (int i = 0; i < 300 && !told; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        std::lock_guard g(lock);
        told = detail.find("a send failed") != std::string::npos;
    }
    CHECK(told);
    std::lock_guard g(lock);
    CHECK(shown.find("a send failed") == std::string::npos);
}

TEST_CASE("net lists: a room's beacons getting out to no one is told, one address failing isn't") {
    const Address here{0x7FFFFFFFu, 1}, lan{0xC0A801FFu, 1}, all{0xFFFFFFFFu, 1};
    Announcing a;
    auto round = [&](bool lan_ok, bool all_ok) { a.sent(here, true), a.sent(lan, lan_ok), a.sent(all, all_ok), a.round(true); };
    for (int i = 0; i < 5; ++i) round(true, false); // (an iPad's 255.255.255.255)
    CHECK(!a.failing());
    round(false, false), round(false, false);
    CHECK(!a.failing()); // (a moment's trouble)
    round(false, false);
    CHECK(a.failing());
    round(true, false);
    CHECK(!a.failing());
    for (int i = 0; i < 3; ++i) a.sent(here, true), a.round(false); // (no network but this machine)
    CHECK(a.failing());
}

// The lists of games on this network (Discovery, DirectDiscovery), on real broadcasts. Rooms looked for by their id:
// others on the network, or other tests, may be announcing theirs.
namespace {
template <class List> const typename List::value_type* listed(const List& list, uint64_t session) {
    for (const auto& g : list)
        if (g.session == session) return &g;
    return nullptr;
}
// Whether the room is listed (or not, `there` false) within `ms`, the list read all the time.
template <class D> bool becomes(D& discovery, uint64_t session, bool there, int ms) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    do {
        if ((listed(discovery.poll(), session) != nullptr) == there) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (std::chrono::steady_clock::now() < until);
    return false;
}
} // namespace

TEST_CASE("net lists: a closed game leaves the list at once and stays away, another's stays") {
    Discovery list;
    CHECK(list.open());
    auto host = std::make_unique<Session>(Seen{}.callbacks(), 42);
    Session other(Seen{}.callbacks(), 42);
    CHECK(host->host("host", 2));
    CHECK(other.host("other", 2));
    const uint64_t id = host->session_id(), other_id = other.session_id();
    CHECK(becomes(list, id, true, 3000));
    CHECK(becomes(list, other_id, true, 3000));
    list.closed(other_id, static_cast<uint16_t>(other.port() ^ 1)); // (another port's: not this one)
    CHECK(listed(list.poll(), other_id) != nullptr);
    host->leave(); // (the list hears it: nothing told it here)
    CHECK(becomes(list, id, false, 100));
    CHECK(listed(list.poll(), other_id) != nullptr);
    host.reset();
    CHECK(!becomes(list, id, true, 1500));
    CHECK(listed(list.poll(), other_id) != nullptr);
}

TEST_CASE("net lists: a game whose host left is listed again from its next host") {
    Discovery list;
    CHECK(list.open());
    Seen host_seen, a_seen;
    auto host = std::make_unique<Session>(host_seen.callbacks(), 42);
    CHECK(host->host("host", 2));
    const uint64_t id = host->session_id();
    const uint16_t old_port = host->port();
    Session a(a_seen.callbacks(), 42);
    CHECK(a.join(GameInfo{id, 42, "host", 2, 1, false, Address{0x7F000001u, old_port}, {}}, "a"));
    for (int i = 0; i < 300 && host->ready_players() < 2; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    host->start(StartInfo{});
    CHECK(a_seen.wait([&] { return a_seen.started; }));
    for (uint64_t f = 1; f <= 50; ++f) host->local_input(f, {0x11, 0xFF, 0xFF, 0xFF}), a.local_input(f, {0x22, 0xFF, 0xFF, 0xFF});
    CHECK(becomes(list, id, true, 3000));
    host->leave();
    list.closed(id, old_port); // (as the window's own list is told)
    host.reset();
    CHECK(becomes(list, id, true, 5000));
    const auto games = list.poll();
    const GameInfo* g = listed(games, id);
    CHECK(g && g->host.port == a.port());
}

TEST_CASE("net lists: an arcade link room closed leaves the list at once, another's stays") {
    DirectDiscovery list(42);
    CHECK(list.open());
    auto room = std::make_unique<DirectRoom>(42);
    DirectRoom other(42);
    CHECK(room->host("host", 2));
    CHECK(other.host("other", 2));
    const uint64_t id = room->session();
    CHECK(becomes(list, id, true, 3000));
    CHECK(becomes(list, other.session(), true, 3000));
    room->leave();
    CHECK(becomes(list, id, false, 100));
    room.reset();
    CHECK(!becomes(list, id, true, 1500));
    CHECK(listed(list.poll(), other.session()) != nullptr);
}

// The owner's report (2026-12-13): the list not read while in the room, its own beacons kept until it was, and the room
// just closed shown for 3 s.
TEST_CASE("net lists: an arcade link room closed before the list is read isn't shown") {
    DirectDiscovery list(42);
    CHECK(list.open());
    auto room = std::make_unique<DirectRoom>(42);
    CHECK(room->host("host", 2));
    const uint64_t id = room->session();
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    room->leave();
    room.reset();
    CHECK(listed(list.poll(), id) == nullptr);
    CHECK(!becomes(list, id, true, 500));
}

// The host removing a player before the start (the owner's to-do, 2026-12-15): told why, out of the room, its seat
// free and taken by someone else, the others' copies of the seat (its address) not kept from the one before.
TEST_CASE("net lists: an arcade link room's host removes a player, someone else takes the seat") {
    auto wait = [](auto done) {
        for (int i = 0; i < 300 && !done(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return done();
    };
    DirectRoom host(42), a(42), b(42), c(42);
    CHECK(host.host("host", 3));
    const Address at{0x7F000001u, host.port()};
    CHECK(a.join(at, "alex"));
    CHECK(wait([&] { return a.view().my_seat != 0xFF; }));
    CHECK(b.join(at, "sam"));
    CHECK(wait([&] { return b.view().my_seat != 0xFF && host.view().seat[2].present && a.view().seat[2].present; }));
    const uint8_t seat = b.view().my_seat;
    const auto shown = host.view().seat[seat];
    CHECK(!a.remove(seat, shown.joined));             // (only the host)
    CHECK(!host.remove(seat, shown.joined + 1));      // (someone else than the one shown)
    CHECK(!host.remove(0, host.view().seat[0].joined)); // (never the host)
    CHECK(host.remove(seat, shown.joined));
    CHECK(!host.view().seat[seat].present);
    CHECK(wait([&] { return !b.view().ended.empty(); }));
    CHECK(b.view().ended == "the host removed you from the room");
    CHECK(wait([&] { return !a.view().seat[seat].present; }));
    CHECK(!host.remove(seat, shown.joined)); // (gone already)
    CHECK(c.join(at, "kim"));
    CHECK(wait([&] { return c.view().my_seat == seat && a.view().seat[seat].present && a.view().seat[seat].name == "kim"; }));
    // (the others reach the new player: a link measured to it, not pings going on to the one removed)
    CHECK(wait([&] { return a.view().links[a.view().my_seat][seat].one_way_ms >= 0; }));
    CHECK(!host.view().started);
}

TEST_CASE("net lobby: the room listed again once its connection is gone, not before") {
    using Check = tools::ListingCheck;
    using std::chrono::seconds;
    struct Lobby {
        bool down = false, alive = true;
        int pings = 0;
        Check::Clock::time_point heard{};
        bool failed() const { return down; }
        void ping() { ++pings; }
        bool heard_since(Check::Clock::time_point t) const { return heard >= t; }
    } lobby;
    Check check;
    const auto t0 = Check::Clock::now();
    int s = 0;
    auto second = [&] {
        const auto now = t0 + seconds(++s);
        const int before = lobby.pings;
        const bool gone = check.gone(lobby, now);
        if (lobby.alive && lobby.pings > before) lobby.heard = now;
        return gone;
    };
    for (int i = 0; i < 600; ++i) CHECK(!second()); // (answering: never)
    CHECK(lobby.pings >= 30 && lobby.pings <= 41);
    lobby.alive = false; // (dead, nobody told)
    int took = 0;
    while (!second() && took < 100) ++took;
    CHECK(took <= 27);
    // (no answer from the new one: again later, each time longer, a minute at most)
    for (const int wait : {10, 20, 40, 60, 60}) {
        check.tried(false, t0 + seconds(s));
        for (int i = 1; i < wait; ++i) CHECK(!second());
        CHECK(second());
    }
    check.tried(true, t0 + seconds(s));
    lobby.alive = true;
    for (int i = 0; i < 100; ++i) CHECK(!second());
    // (closed: a few seconds later, the players gone with it noticed first)
    lobby.down = true;
    for (int i = 0; i < 5; ++i) CHECK(!second());
    CHECK(second());
}

TEST_CASE("net update: versions compared as the releases' tags, the newest newer release found in GitHub's list") {
    CHECK(compare_versions("0.1.0", "0.1.0") == 0);
    CHECK(compare_versions("v0.1.0", "0.1.0") == 0);
    CHECK(compare_versions("0.1.0-preview1", "0.1.0-preview2") < 0);
    CHECK(compare_versions("0.1.0-preview9", "0.1.0-preview10") < 0); // (numbers, not letters)
    CHECK(compare_versions("0.1.0-preview2", "0.1.0") < 0);           // (a test build before its release)
    CHECK(compare_versions("0.1.0", "0.1.1-preview1") < 0);
    CHECK(compare_versions("0.10.0", "0.9.3") > 0);
    CHECK(compare_versions("1.0.0", "0.99.99") > 0);
    CHECK(prerelease("0.1.0-preview1"));
    CHECK(!prerelease("0.1.0"));
    CHECK(dev_build("0.1.0-dev"));
    CHECK(!dev_build("0.1.0-preview1"));

    const auto list = Json::parse(R"([
        {"tag_name": "v0.2.0", "draft": true, "prerelease": false, "html_url": "draft"},
        {"tag_name": "v0.1.1-preview1", "draft": false, "prerelease": true, "html_url": "p1"},
        {"tag_name": "v0.1.0", "draft": false, "prerelease": false, "html_url": "r010"},
        {"tag_name": "v0.1.0-preview1", "draft": false, "prerelease": true, "html_url": "p0"}
    ])");
    CHECK(list.has_value());
    const auto a = newer_release(*list, "0.1.0-preview1"); // a test build: offered test builds too
    CHECK(a.has_value() && a->version == "0.1.1-preview1" && a->page == "p1");
    const auto b = newer_release(*list, "0.0.9"); // a release: only releases (never the draft)
    CHECK(b.has_value() && b->version == "0.1.0" && b->page == "r010");
    CHECK(!newer_release(*list, "0.1.0").has_value());
    CHECK(!newer_release(*list, "0.1.1-preview1").has_value());
}
