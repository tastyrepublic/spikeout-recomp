#include "test.hpp"

#include "voice/voice_engine.hpp"

#include <cmath>
#include <cstdint>
#include <numbers>
#include <vector>

namespace {

// A voice-like frame: a 180 Hz buzz with its harmonics, loud enough to be speech, its pitch wandering with `f`.
voice::Pcm buzz(int f) {
    voice::Pcm p{};
    const double pitch = 180 + 20 * std::sin(f * 0.3);
    for (int i = 0; i < voice::kFrame; ++i) {
        const double t = (f * voice::kFrame + i) / static_cast<double>(voice::kRate);
        double v = 0;
        for (int h = 1; h <= 6; ++h) v += std::sin(2 * std::numbers::pi * pitch * h * t) / h;
        p[static_cast<std::size_t>(i)] = static_cast<int16_t>(4000 * v);
    }
    return p;
}

double energy(const voice::Pcm& p) {
    double e = 0;
    for (const int16_t s : p) e += static_cast<double>(s) * s;
    return e;
}

} // namespace

TEST_CASE("voice engine: nothing coded or sent while push-to-talk is up") {
    voice::Encoder enc;
    int sent = 0;
    for (int f = 0; f < 20; ++f) CHECK(enc.push(buzz(f), false, [&](const std::vector<uint8_t>&) { ++sent; }));
    CHECK_EQ(sent, 0);
    for (int f = 0; f < 20; ++f) enc.push(buzz(f), true, [&](const std::vector<uint8_t>&) { ++sent; });
    CHECK(sent >= 15); // (speech: sent, the frames before it too)
}

TEST_CASE("voice engine: speech goes through and comes out; a lost packet is rebuilt from the next") {
    voice::Encoder enc;
    voice::Receiver rx;
    uint32_t seq = 0;
    int heard = 0;
    for (int f = 0; f < 100; ++f) {
        enc.push(buzz(f), true, [&](const std::vector<uint8_t>& opus) {
            if (seq != 40) rx.push(2, seq, opus); // (the 41st lost)
            ++seq;
        });
        if (const auto out = rx.pull(100); out && energy(*out) > 0) ++heard;
    }
    CHECK(heard > 80);
    CHECK(rx.speaking(2));
    CHECK(!rx.speaking(1));
    CHECK_EQ(rx.counts().corrected, 1u); // (from the next packet's correction, not guessed)
    CHECK_EQ(rx.counts().concealed, 0u);
}

TEST_CASE("voice engine: a voice that stops goes quiet; packets come out of order are put back") {
    voice::Encoder enc;
    voice::Receiver rx;
    std::vector<std::vector<uint8_t>> packets;
    for (int f = 0; f < 30; ++f) enc.push(buzz(f), true, [&](const std::vector<uint8_t>& o) { packets.push_back(o); });
    // (each pair swapped)
    for (std::size_t i = 0; i + 1 < packets.size(); i += 2) {
        rx.push(0, static_cast<uint32_t>(i + 1), packets[i + 1]);
        rx.push(0, static_cast<uint32_t>(i), packets[i]);
        rx.pull(100);
        rx.pull(100);
    }
    CHECK_EQ(rx.counts().corrected + rx.counts().concealed, 0u);
    int quiet = 0;
    for (int f = 0; f < 20; ++f)
        if (!rx.pull(100)) ++quiet;
    CHECK(quiet >= 10);
}

TEST_CASE("voice engine: the echo canceller takes most of what was played out of the microphone") {
    voice::EchoCanceller ec;
    double in = 0, out = 0;
    for (int f = 0; f < 400; ++f) { // (8 s: the first 4 to learn)
        const voice::Pcm played = buzz(f + 1000);
        voice::Pcm mic{}, clean{};
        for (int i = 0; i < voice::kFrame; ++i) mic[static_cast<std::size_t>(i)] = static_cast<int16_t>(played[static_cast<std::size_t>(i)] * 0.3);
        ec.played(played);
        ec.capture(mic, clean);
        if (f >= 200) in += energy(mic), out += energy(clean);
    }
    CHECK(out * 100 < in); // (over 20 dB taken out)
}
