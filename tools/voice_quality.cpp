// voice_quality: team voice's sound measured on recordings (docs/voice.md, "Measured"): the owner's comparisons of
// Opus's error correction on and off and of the echo canceller, with numbers and WAV files to listen to.
//
//   voice_quality loss VOICE.wav OUTDIR
//       VOICE.wav (16-bit PCM; mono or stereo, 48 kHz) sent through the voice's encoder and receiver as over a line
//       losing 0, 5, 10 and 15% of its packets at random and in bursts, with error correction off and on at 24 kbit/s
//       and on at 28 and 32 kbit/s. Each case: the bytes a second sent, the receiver's counts, a score against the
//       original (the mean log-spectral distance, dB: lower is closer) and its WAV in OUTDIR.
//   voice_quality echo VOICE.wav GAME.wav OUTDIR
//       A microphone hearing VOICE plus GAME played through speakers (GAME delayed 40 ms, softened and at 40%: the
//       echo), with the canceller off and on: how much of the echo is left where nobody speaks (dB taken out), the
//       voice's score against VOICE, and the WAVs.
#include "voice/voice_engine.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <numbers>
#include <random>
#include <string>
#include <vector>

namespace {

using Samples = std::vector<int16_t>;

bool read_wav(const std::string& path, Samples& out) {
    std::ifstream f(path, std::ios::binary);
    std::vector<uint8_t> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (d.size() < 44 || std::string(d.begin(), d.begin() + 4) != "RIFF") return false;
    auto u16 = [&](std::size_t p) { return static_cast<uint32_t>(d[p] | d[p + 1] << 8); };
    auto u32 = [&](std::size_t p) { return u16(p) | u16(p + 2) << 16; };
    uint32_t channels = 0, rate = 0, bits = 0;
    for (std::size_t p = 12; p + 8 <= d.size();) {
        const std::string id(d.begin() + static_cast<std::ptrdiff_t>(p), d.begin() + static_cast<std::ptrdiff_t>(p) + 4);
        const uint32_t size = u32(p + 4);
        if (id == "fmt ") channels = u16(p + 10), rate = u32(p + 12), bits = u16(p + 22);
        if (id == "data") {
            if (bits != 16 || rate == 0 || channels < 1 || channels > 2) {
                std::fprintf(stderr, "%s: wanted 16-bit mono or stereo (it is %u-bit, %u channels)\n", path.c_str(), bits, channels);
                return false;
            }
            const std::size_t n = std::min<std::size_t>(size, d.size() - p - 8) / (2 * channels);
            out.resize(n);
            for (std::size_t i = 0; i < n; ++i) {
                int sum = 0;
                for (uint32_t c = 0; c < channels; ++c) sum += static_cast<int16_t>(u16(p + 8 + 2 * (i * channels + c)));
                out[i] = static_cast<int16_t>(sum / static_cast<int>(channels));
            }
            if (rate != voice::kRate) { // (another rate: to 48 kHz, linearly; enough for a test's recording)
                Samples r(out.size() * voice::kRate / rate);
                for (std::size_t i = 0; i < r.size(); ++i) {
                    const double at = static_cast<double>(i) * rate / voice::kRate;
                    const std::size_t k = static_cast<std::size_t>(at);
                    const double t = at - static_cast<double>(k);
                    const double a = out[std::min(k, out.size() - 1)], b = out[std::min(k + 1, out.size() - 1)];
                    r[i] = static_cast<int16_t>(a + (b - a) * t);
                }
                out = std::move(r);
            }
            return true;
        }
        p += 8 + size + (size & 1);
    }
    return false;
}

bool write_wav(const std::string& path, const Samples& s) {
    std::ofstream f(path, std::ios::binary);
    auto u32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
    auto u16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
    const auto bytes = static_cast<uint32_t>(s.size() * 2);
    f.write("RIFF", 4), u32(36 + bytes), f.write("WAVEfmt ", 8), u32(16), u16(1), u16(1), u32(voice::kRate),
        u32(voice::kRate * 2), u16(2), u16(16), f.write("data", 4), u32(bytes);
    f.write(reinterpret_cast<const char*>(s.data()), static_cast<std::streamsize>(bytes));
    return static_cast<bool>(f);
}

// A frame's spectrum's magnitudes (a 1024-point FFT of 960 samples, Hann windowed), up to 8 kHz.
std::vector<double> spectrum(const int16_t* p) {
    constexpr int kN = 1024;
    std::vector<std::complex<double>> a(kN);
    for (int i = 0; i < voice::kFrame; ++i)
        a[static_cast<std::size_t>(i)] = p[i] * (0.5 - 0.5 * std::cos(2 * std::numbers::pi * i / (voice::kFrame - 1)));
    for (int i = 1, j = 0; i < kN; ++i) { // (in place, radix 2)
        int bit = kN >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[static_cast<std::size_t>(i)], a[static_cast<std::size_t>(j)]);
    }
    for (int len = 2; len <= kN; len <<= 1) {
        const std::complex<double> w = std::polar(1.0, -2 * std::numbers::pi / len);
        for (int i = 0; i < kN; i += len) {
            std::complex<double> wn = 1;
            for (int k = 0; k < len / 2; ++k, wn *= w) {
                auto& x = a[static_cast<std::size_t>(i + k)];
                auto& y = a[static_cast<std::size_t>(i + k + len / 2)];
                const auto t = y * wn;
                y = x - t, x += t;
            }
        }
    }
    const int bins = kN * 8000 / voice::kRate;
    std::vector<double> m(static_cast<std::size_t>(bins));
    for (int k = 1; k < bins; ++k) m[static_cast<std::size_t>(k)] = std::abs(a[static_cast<std::size_t>(k)]);
    return m;
}

// The mean log-spectral distance (dB) of `got` against `ref` over the frames where `ref` is speech (aligned: the
// receiver's delay found first, the best of 0-200 ms).
double distance(const Samples& ref, const Samples& got) {
    std::size_t best_shift = 0;
    double best = 1e300;
    for (std::size_t shift = 0; shift <= static_cast<std::size_t>(voice::kRate / 5); shift += 48) {
        double e = 0;
        for (std::size_t i = 0; i + shift < got.size() && i < ref.size(); i += 7) {
            const double d = static_cast<double>(got[i + shift]) - ref[i];
            e += d * d;
        }
        if (e < best) best = e, best_shift = shift;
    }
    double sum = 0;
    int frames = 0;
    for (std::size_t i = 0; i + voice::kFrame <= ref.size() && i + best_shift + voice::kFrame <= got.size(); i += voice::kFrame) {
        voice::Pcm frame;
        std::copy_n(ref.begin() + static_cast<std::ptrdiff_t>(i), voice::kFrame, frame.begin());
        if (voice::level(frame) == 0) continue;
        const auto a = spectrum(ref.data() + i), b = spectrum(got.data() + i + best_shift);
        double d = 0;
        for (std::size_t k = 1; k < a.size(); ++k) {
            const double x = 20 * std::log10(a[k] + 1), y = 20 * std::log10(b[k] + 1);
            d += (x - y) * (x - y);
        }
        sum += std::sqrt(d / static_cast<double>(a.size() - 1)), ++frames;
    }
    return frames ? sum / frames : 0;
}

struct Loss {
    const char* name;
    double rate;
    bool bursts; // (lost in runs: a lost packet's next lost too, half the time)
};

int loss_test(const Samples& in, const std::string& dir) {
    const Loss losses[] = {{"0", 0, false}, {"5", 0.05, false}, {"10", 0.10, false}, {"15", 0.15, false},
                           {"5b", 0.05, true}, {"10b", 0.10, true}};
    struct Case {
        const char* name;
        voice::EncoderSettings s;
    };
    const Case cases[] = {{"fec-off-24k", {24000, false, 0, true}}, {"fec-on-24k", {24000, true, 10, true}},
                          {"fec-on-28k", {28000, true, 10, true}}, {"fec-on-32k", {32000, true, 10, true}}};
    std::printf("%-12s %-5s %8s %7s %7s %7s %7s %8s\n", "case", "loss", "bytes/s", "played", "fixed", "guessed", "lost", "dist dB");
    for (const Case& c : cases)
        for (const Loss& l : losses) {
            voice::Encoder enc(c.s);
            voice::Receiver rx;
            std::mt19937 rng(1234); // (the same losses in every case)
            std::uniform_real_distribution<double> u(0, 1);
            Samples out;
            uint64_t bytes = 0;
            uint32_t seq = 0;
            int dropped = 0;
            bool last_lost = false;
            const std::size_t frames = in.size() / voice::kFrame;
            for (std::size_t f = 0; f < frames + 10; ++f) {
                voice::Pcm pcm{};
                if (f < frames) std::copy_n(in.begin() + static_cast<std::ptrdiff_t>(f * voice::kFrame), voice::kFrame, pcm.begin());
                enc.push(pcm, true, [&](const std::vector<uint8_t>& opus) {
                    bytes += opus.size();
                    const bool lost = l.bursts ? (last_lost ? u(rng) < 0.5 : u(rng) < 0.5 * l.rate / (1 - l.rate)) // (a run: the rate on average)
                                               : u(rng) < l.rate;
                    last_lost = lost;
                    if (lost) ++dropped;
                    else rx.push(0, seq, opus);
                    ++seq;
                });
                const auto got = rx.pull(100);
                const voice::Pcm silence{};
                const voice::Pcm& o = got ? *got : silence;
                out.insert(out.end(), o.begin(), o.end());
            }
            const double secs = static_cast<double>(in.size()) / voice::kRate;
            const auto& n = rx.counts();
            std::printf("%-12s %-5s %8.0f %7llu %7llu %7llu %7d %8.2f\n", c.name, l.name, static_cast<double>(bytes) / secs,
                        static_cast<unsigned long long>(n.played), static_cast<unsigned long long>(n.corrected),
                        static_cast<unsigned long long>(n.concealed), dropped, distance(in, out));
            write_wav(dir + "/" + c.name + "-loss" + l.name + ".wav", out);
        }
    return 0;
}

int echo_test(const Samples& voice_in, const Samples& game, const std::string& dir) {
    const std::size_t n = std::min(voice_in.size(), game.size()) / voice::kFrame * voice::kFrame;
    // (the speakers to the microphone: 40 ms later, a one-pole low-pass, 40%)
    constexpr std::size_t kDelay = voice::kRate * 40 / 1000;
    Samples echo(n, 0);
    double lp = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const double x = i >= kDelay ? game[i - kDelay] : 0;
        lp += 0.35 * (x - lp);
        echo[i] = static_cast<int16_t>(0.4 * lp);
    }
    // One pass: the microphone hearing the echo (and the voice, if `talk`), through the canceller (if `on`).
    auto run = [&](bool talk, bool on) {
        voice::EchoCanceller ec;
        Samples out(n);
        for (std::size_t f = 0; f < n; f += voice::kFrame) {
            voice::Pcm played, m, o;
            for (int i = 0; i < voice::kFrame; ++i) {
                const std::size_t k = f + static_cast<std::size_t>(i);
                played[static_cast<std::size_t>(i)] = game[k];
                m[static_cast<std::size_t>(i)] = static_cast<int16_t>(std::clamp((talk ? voice_in[k] : 0) + echo[k], -32768, 32767));
            }
            if (on) {
                ec.played(played);
                ec.capture(m, o);
            } else {
                o = m;
            }
            std::copy(o.begin(), o.end(), out.begin() + static_cast<std::ptrdiff_t>(f));
        }
        return out;
    };
    // (how much of the echo alone is taken out, after 3 s to learn: the echo return loss enhancement)
    const Samples alone = run(false, true);
    double in = 0, left = 0;
    for (std::size_t i = static_cast<std::size_t>(voice::kRate) * 3; i < n; ++i)
        in += static_cast<double>(echo[i]) * echo[i], left += static_cast<double>(alone[i]) * alone[i];
    std::printf("echo alone: %.1f dB taken out\n", left > 0 ? 10 * std::log10(in / left) : 99.0);
    write_wav(dir + "/echo-alone.wav", alone);
    // (the voice with the echo: how close to the voice alone, without and with the canceller)
    const Samples voice_ref(voice_in.begin(), voice_in.begin() + static_cast<std::ptrdiff_t>(n));
    for (int on = 0; on < 2; ++on) {
        const Samples out = run(true, on != 0);
        std::printf("voice over the echo, canceller %-3s: distance %.2f dB\n", on ? "on" : "off", distance(voice_ref, out));
        write_wav(dir + (on ? "/echo-on.wav" : "/echo-off.wav"), out);
    }
    std::printf("voice alone (no echo): distance %.2f dB\n", distance(voice_ref, voice_ref));
    return 0;
}

// (a window test's recording, tools/voice-window-test.ps1: how much of the time the voice was heard, against how much
// of the time REF, played over and over, is speech; the test's own seconds before the voice came left out)
int heard_test(const Samples& ref, const Samples& got) {
    auto speech = [](const Samples& s, std::size_t from) {
        std::size_t frames = 0, loud = 0;
        for (std::size_t i = from; i + voice::kFrame <= s.size(); i += voice::kFrame, ++frames) {
            voice::Pcm p;
            std::copy_n(s.begin() + static_cast<std::ptrdiff_t>(i), voice::kFrame, p.begin());
            if (voice::level(p) > 0) ++loud;
        }
        return std::pair{frames, loud};
    };
    std::size_t first = 0; // (the first frame heard)
    while (first + voice::kFrame <= got.size()) {
        voice::Pcm p;
        std::copy_n(got.begin() + static_cast<std::ptrdiff_t>(first), voice::kFrame, p.begin());
        if (voice::level(p) > 0) break;
        first += voice::kFrame;
    }
    const auto [ref_frames, ref_loud] = speech(ref, 0);
    const auto [got_frames, got_loud] = speech(got, first);
    const double expected = ref_frames ? static_cast<double>(ref_loud) / static_cast<double>(ref_frames) : 0;
    const double share = got_frames ? static_cast<double>(got_loud) / static_cast<double>(got_frames) : 0;
    std::printf("heard: %.1f s recorded, voice from %.1f s, speech %.0f%% of the time (the recording: %.0f%%), ratio %.2f\n",
                static_cast<double>(got.size()) / voice::kRate, static_cast<double>(first) / voice::kRate, 100 * share,
                100 * expected, expected > 0 ? share / expected : 0);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    Samples a, b;
    if (mode == "loss" && argc == 4 && read_wav(argv[2], a)) return loss_test(a, argv[3]);
    if (mode == "heard" && argc == 4 && read_wav(argv[2], a) && read_wav(argv[3], b)) return heard_test(a, b);
    if (mode == "echo" && argc == 5 && read_wav(argv[2], a) && read_wav(argv[3], b)) return echo_test(a, b, argv[4]);
    std::fprintf(stderr, "usage: voice_quality loss VOICE.wav OUTDIR | voice_quality echo VOICE.wav GAME.wav OUTDIR | voice_quality heard VOICE.wav HEARD.wav\n");
    return 1;
}
