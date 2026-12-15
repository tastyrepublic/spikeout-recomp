// Team voice's sound work, with no window, device or network in it (tools/voice_chat.hpp gives it the microphone,
// the speakers and the room; tools/voice_quality.cpp runs it on recordings): docs/voice.md.
//  - Encoder: the microphone's 20 ms frames to Opus packets while push-to-talk is held, sending only speech (with
//    100 ms before it and 300 ms after it), with Opus's own error correction in each packet (a lost packet's voice
//    rebuilt from the next one's).
//  - Receiver: each other player's packets put back in order in a short buffer, decoded (a lost one from the next
//    one's correction, or concealed), every player's voice mixed into one 20 ms frame, never clipped hard.
//  - EchoCanceller: the sound we play (the game's and the voices) taken out of the microphone (SpeexDSP), with its
//    leftover echo and steady noise suppressed.
// The push-to-talk and speech gate, the mixing and its limiter follow the DIY Game Lab fork's voice
// (github.com/diygamelab-ai/diygamelab-spikeout-recomp, GPL-3.0: tools/voice_transmit.hpp, voice_playback.hpp).
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <vector>

struct OpusEncoder;
struct OpusDecoder;
struct SpeexEchoState_;
struct SpeexPreprocessState_;

namespace voice {

constexpr int kRate = 48000;           // every voice sample, mono
constexpr int kFrame = kRate / 50;     // 20 ms
constexpr std::size_t kSeats = 4;
using Pcm = std::array<int16_t, kFrame>;

// A frame's loudness (its mean absolute sample; 0 below the speech floor).
int level(const Pcm& pcm);

struct EncoderSettings {
    int bitrate = 24000;   // bits a second while speaking
    bool fec = true;       // Opus's in-band error correction (each packet carries the last one again, coarser)
    int loss_percent = 10; // the loss it plans its correction for (Opus spends more on it the higher)
    bool dtx = true;       // nearly nothing sent in silence
};

class Encoder {
public:
    explicit Encoder(EncoderSettings settings = {});
    ~Encoder();
    Encoder(const Encoder&) = delete;
    Encoder& operator=(const Encoder&) = delete;

    using Send = std::function<void(const std::vector<uint8_t>& opus)>;
    // One frame from the microphone. `talking`: push-to-talk held (nothing coded or kept otherwise). The packets to
    // send now go to `send` (none, one, or the frames before the speech too). False: Opus couldn't code.
    bool push(const Pcm& pcm, bool talking, const Send& send);
    // The last frame was speech (the local "talking" light).
    bool speech() const { return speech_; }
    void reset();
    // (tests: the packets coded, sent or not)
    const EncoderSettings& settings() const { return settings_; }

private:
    EncoderSettings settings_;
    OpusEncoder* encoder_ = nullptr;
    std::vector<std::vector<uint8_t>> before_; // (up to 5 frames before speech, sent when it starts)
    int tail_ = 0;
    bool speech_ = false, was_talking_ = false;
};

class Receiver {
public:
    Receiver();
    ~Receiver();
    Receiver(const Receiver&) = delete;
    Receiver& operator=(const Receiver&) = delete;

    // A packet from seat `seat`, numbered `seq` by its sender.
    void push(uint8_t seat, uint32_t seq, std::vector<uint8_t> opus);
    // The next 20 ms of every player's voice mixed, at `volume` percent (0-500); nothing when no one is heard. Call
    // once each 20 ms.
    std::optional<Pcm> pull(int volume);
    // Seat `seat` heard speaking in the last ~350 ms.
    bool speaking(uint8_t seat) const;
    void forget(uint8_t seat);
    void reset();

    struct Counts {
        uint64_t played = 0, corrected = 0, concealed = 0, late = 0, skipped = 0;
    };
    const Counts& counts() const { return counts_; }

private:
    struct Seat {
        OpusDecoder* decoder = nullptr;
        std::map<uint32_t, std::vector<uint8_t>> waiting; // (by number)
        bool playing = false;
        uint32_t next = 0;
        int misses = 0, idle_pulls = 0, speaking = 0;
    };
    std::optional<Pcm> pull_seat(Seat& s);
    std::array<Seat, kSeats> seats_{};
    float gain_ = 1;
    Counts counts_;
};

class EchoCanceller {
public:
    explicit EchoCanceller(int tail_ms = 250);
    ~EchoCanceller();
    EchoCanceller(const EchoCanceller&) = delete;
    EchoCanceller& operator=(const EchoCanceller&) = delete;

    // 20 ms of what was played (mono, 48 kHz), in the order played. Call from the same thread as capture().
    void played(const Pcm& pcm);
    // 20 ms from the microphone: the echo of what was played taken out, into `out`.
    void capture(const Pcm& mic, Pcm& out);
    void reset();

private:
    SpeexEchoState_* echo_ = nullptr;
    SpeexPreprocessState_* pre_ = nullptr;
    void destroy();
    int tail_ms_;
    static constexpr std::size_t kMostWaiting = 4; // (80 ms)
    std::deque<Pcm> reference_;
};

} // namespace voice
