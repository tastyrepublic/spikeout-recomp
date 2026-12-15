#include "voice/voice_engine.hpp"

#include <opus.h>
#include <speex/speex_echo.h>
#include <speex/speex_preprocess.h>

#include <algorithm>
#include <cmath>

namespace voice {
namespace {

constexpr int kSpeechFloor = 120;   // (mean absolute sample under which a frame is quiet)
constexpr int kBefore = 5;          // frames kept before speech (100 ms)
constexpr int kTail = 15;           // frames sent after the last speech (300 ms)
constexpr int kSpeakingPulls = 18;  // the speaking light held this many frames (~360 ms)
constexpr std::size_t kStartDepth = 2; // frames waiting before a voice starts playing (40 ms against jitter)
constexpr std::size_t kMaxDepth = 8;   // more waiting than this: the oldest skipped (a burst, or the clocks apart)
constexpr int kMaxMisses = 5;          // frames concealed in a row before a voice is taken as stopped
constexpr std::size_t kMaxPacket = 400;

} // namespace

int level(const Pcm& pcm) {
    int64_t energy = 0;
    for (const int16_t s : pcm) energy += std::abs(static_cast<int>(s));
    const int mean = static_cast<int>(energy / kFrame);
    return mean > kSpeechFloor ? mean : 0;
}

// ---- Encoder ----

Encoder::Encoder(EncoderSettings settings) : settings_(settings) {}

Encoder::~Encoder() {
    if (encoder_) opus_encoder_destroy(encoder_);
}

void Encoder::reset() {
    before_.clear(), tail_ = 0, speech_ = false;
    if (encoder_) opus_encoder_ctl(encoder_, OPUS_RESET_STATE);
}

bool Encoder::push(const Pcm& pcm, bool talking, const Send& send) {
    if (!talking) {
        if (was_talking_) reset();
        was_talking_ = false;
        return true; // (never coded, kept or sent while the key is up)
    }
    was_talking_ = true;
    if (!encoder_) {
        int error = 0;
        encoder_ = opus_encoder_create(kRate, 1, OPUS_APPLICATION_VOIP, &error);
        if (!encoder_) return false;
        opus_encoder_ctl(encoder_, OPUS_SET_BITRATE(settings_.bitrate));
        opus_encoder_ctl(encoder_, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
        opus_encoder_ctl(encoder_, OPUS_SET_INBAND_FEC(settings_.fec ? 1 : 0));
        opus_encoder_ctl(encoder_, OPUS_SET_PACKET_LOSS_PERC(settings_.fec ? settings_.loss_percent : 0));
        opus_encoder_ctl(encoder_, OPUS_SET_DTX(settings_.dtx ? 1 : 0));
    }
    std::vector<uint8_t> packet(kMaxPacket);
    const int size = opus_encode(encoder_, pcm.data(), kFrame, packet.data(), static_cast<opus_int32>(packet.size()));
    if (size <= 0) return false;
    packet.resize(static_cast<std::size_t>(size));
    opus_int32 in_dtx = 0;
    if (settings_.dtx) opus_encoder_ctl(encoder_, OPUS_GET_IN_DTX(&in_dtx));
    speech_ = !in_dtx && level(pcm) > 0;
    if (speech_) {
        tail_ = kTail;
        for (const auto& p : before_) send(p);
        before_.clear();
        send(packet);
    } else if (tail_ > 0) {
        --tail_;
        send(packet);
    } else {
        before_.push_back(std::move(packet));
        if (before_.size() > static_cast<std::size_t>(kBefore)) before_.erase(before_.begin());
    }
    return true;
}

// ---- Receiver ----

Receiver::Receiver() = default;

Receiver::~Receiver() {
    for (auto& s : seats_)
        if (s.decoder) opus_decoder_destroy(s.decoder);
}

void Receiver::forget(uint8_t seat) {
    if (seat >= kSeats) return;
    Seat& s = seats_[seat];
    if (s.decoder) opus_decoder_destroy(s.decoder);
    s = Seat{};
}

void Receiver::reset() {
    for (uint8_t s = 0; s < kSeats; ++s) forget(s);
    gain_ = 1;
}

void Receiver::push(uint8_t seat, uint32_t seq, std::vector<uint8_t> opus) {
    if (seat >= kSeats || opus.empty() || opus.size() > kMaxPacket) return;
    if (opus_packet_get_nb_samples(opus.data(), static_cast<opus_int32>(opus.size()), kRate) != kFrame) return;
    Seat& s = seats_[seat];
    if (s.playing && static_cast<int32_t>(seq - s.next) < 0) {
        ++counts_.late; // (its moment has passed: played from the next one's correction, or concealed)
        return;
    }
    s.waiting[seq] = std::move(opus);
    if (s.waiting.size() > kMaxDepth) { // (too far behind: the oldest skipped, the delay kept short)
        s.waiting.erase(s.waiting.begin());
        ++counts_.skipped;
        if (s.playing) s.next = s.waiting.begin()->first;
    }
}

std::optional<Pcm> Receiver::pull_seat(Seat& s) {
    if (!s.playing) {
        if (s.waiting.empty()) return std::nullopt;
        // (a voice starting: 40 ms waited for against jitter, or the first frame alone if no second comes)
        if (s.waiting.size() < kStartDepth && ++s.idle_pulls < 3) return std::nullopt;
        s.playing = true, s.misses = 0, s.idle_pulls = 0;
        s.next = s.waiting.begin()->first;
    }
    if (!s.decoder) {
        int error = 0;
        s.decoder = opus_decoder_create(kRate, 1, &error);
        if (!s.decoder) return std::nullopt;
    }
    Pcm pcm{};
    int got = 0;
    if (auto it = s.waiting.find(s.next); it != s.waiting.end()) {
        got = opus_decode(s.decoder, it->second.data(), static_cast<opus_int32>(it->second.size()), pcm.data(), kFrame, 0);
        s.waiting.erase(it);
        s.misses = 0;
        ++counts_.played;
    } else if (auto after = s.waiting.find(s.next + 1); after != s.waiting.end()) {
        // (lost or late: rebuilt from the correction the next packet carries; the next one itself played after)
        got = opus_decode(s.decoder, after->second.data(), static_cast<opus_int32>(after->second.size()), pcm.data(), kFrame, 1);
        ++s.misses;
        ++counts_.corrected;
    } else {
        if (s.waiting.empty() && s.misses >= kMaxMisses) { // (stopped speaking: quiet until it comes back)
            s.playing = false;
            opus_decoder_ctl(s.decoder, OPUS_RESET_STATE);
            return std::nullopt;
        }
        got = opus_decode(s.decoder, nullptr, 0, pcm.data(), kFrame, 0); // (concealed: Opus guesses on)
        ++s.misses;
        ++counts_.concealed;
        if (!s.waiting.empty() && s.misses > kMaxMisses) { // (a gap too long: on from the next frame there is)
            s.next = s.waiting.begin()->first;
            return pcm;
        }
    }
    ++s.next;
    while (!s.waiting.empty() && static_cast<int32_t>(s.waiting.begin()->first - s.next) < 0) s.waiting.erase(s.waiting.begin());
    if (got != kFrame) return std::nullopt;
    return pcm;
}

std::optional<Pcm> Receiver::pull(int volume) {
    std::array<float, kFrame> mixed{};
    bool any = false;
    for (auto& s : seats_) {
        if (s.speaking > 0) --s.speaking;
        const auto pcm = pull_seat(s);
        if (!pcm) continue;
        if (level(*pcm) > 0) s.speaking = kSpeakingPulls;
        for (int i = 0; i < kFrame; ++i) mixed[static_cast<std::size_t>(i)] += (*pcm)[static_cast<std::size_t>(i)];
        any = true;
    }
    if (!any) return std::nullopt;
    const float target = static_cast<float>(std::clamp(volume, 0, 500)) / 100;
    Pcm out{};
    for (int i = 0; i < kFrame; ++i) {
        // (a change of volume eased over the frame; silence at once)
        const float gain = target == 0 ? 0 : gain_ + (target - gain_) * static_cast<float>(i + 1) / kFrame;
        const float v = mixed[static_cast<std::size_t>(i)] * gain;
        const float m = std::abs(v);
        // (unchanged below 24000; above it a soft knee towards 32000, never clipped hard)
        const float limited = m <= 24000 ? m : 24000 + (m - 24000) * 8000 / (8000 + m - 24000);
        out[static_cast<std::size_t>(i)] = static_cast<int16_t>(std::copysign(limited, v));
    }
    gain_ = target;
    return out;
}

bool Receiver::speaking(uint8_t seat) const { return seat < kSeats && seats_[seat].speaking > 0; }

// ---- EchoCanceller ----

EchoCanceller::EchoCanceller(int tail_ms) : tail_ms_(tail_ms) { reset(); }

EchoCanceller::~EchoCanceller() { destroy(); }

void EchoCanceller::destroy() {
    if (pre_) speex_preprocess_state_destroy(pre_), pre_ = nullptr;
    if (echo_) speex_echo_state_destroy(echo_), echo_ = nullptr;
}

// (measured with tools/voice_quality.cpp, docs/voice.md: 48 kHz in 20 ms frames takes 18 dB off an echo alone with the
// preprocessor (13 without); 16 kHz gave 19.5 for half the voice's band; 10 ms frames under 1 dB more)
void EchoCanceller::reset() {
    destroy();
    reference_.clear();
    echo_ = speex_echo_state_init(kFrame, kRate * tail_ms_ / 1000);
    int rate = kRate;
    speex_echo_ctl(echo_, SPEEX_ECHO_SET_SAMPLING_RATE, &rate);
    pre_ = speex_preprocess_state_init(kFrame, kRate);
    speex_preprocess_ctl(pre_, SPEEX_PREPROCESS_SET_ECHO_STATE, echo_);
    int on = 1, off = 0;
    speex_preprocess_ctl(pre_, SPEEX_PREPROCESS_SET_DENOISE, &on);
    speex_preprocess_ctl(pre_, SPEEX_PREPROCESS_SET_AGC, &off);
    speex_preprocess_ctl(pre_, SPEEX_PREPROCESS_SET_VAD, &off);
}

// (our own queue, not SpeexDSP's buffered calls: those hold the reference a frame back, so an echo heard sooner than
// that can't be cancelled, and they throw frames away when two come between captures. The output renders ahead of
// what is heard and the microphone is heard late, so the oldest frame waiting leads the echo; kept short, and if it
// grows (the two devices' clocks differ) the oldest dropped: the reference only ever leads more.)
void EchoCanceller::played(const Pcm& pcm) {
    reference_.push_back(pcm);
    while (reference_.size() > kMostWaiting) reference_.pop_front();
}

void EchoCanceller::capture(const Pcm& mic, Pcm& out) {
    static const Pcm kSilence{};
    speex_echo_cancellation(echo_, mic.data(), (reference_.empty() ? kSilence : reference_.front()).data(), out.data());
    speex_preprocess_run(pre_, out.data());
    if (!reference_.empty()) reference_.pop_front();
}

} // namespace voice
