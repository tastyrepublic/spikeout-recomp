// Team voice in the window (docs/voice.md): the microphone (SDL, opened only once Push-to-talk is first pressed), the
// voices mixed into the game's own sound (VoiceTap: one output, as the cabinet's speakers, and what it played given
// back to the echo canceller), and a room's carriers (network play's Session, arcade link's DirectRoom) through
// net::VoiceLink. The sound work itself is src/voice/voice_engine.hpp. Called from the window's thread each frame it
// draws; the audio thread only touches VoiceTap.
#pragma once

#include "net/voice_link.hpp"
#include "voice/voice_engine.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <future>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tools {

// Between the voice (the window's thread) and the game's audio thread. SDL's audio streams lock themselves: each side
// puts and gets on its own.
class VoiceTap {
public:
    explicit VoiceTap(int game_rate) {
        const SDL_AudioSpec voice{SDL_AUDIO_S16, 1, voice::kRate}, game{SDL_AUDIO_S16, 2, game_rate};
        voices_ = SDL_CreateAudioStream(&voice, &game);
        played_ = SDL_CreateAudioStream(&game, &voice);
    }
    ~VoiceTap() { release(); }
    // Its SDL streams let go: before SDL_Quit, which frees every one itself (freed again after it, the program crashed
    // each time it closed, 2026-12-15 to 21), and once the audio thread has gone.
    void release() {
        if (voices_) SDL_DestroyAudioStream(std::exchange(voices_, nullptr));
        if (played_) SDL_DestroyAudioStream(std::exchange(played_, nullptr));
    }
    VoiceTap(const VoiceTap&) = delete;
    VoiceTap& operator=(const VoiceTap&) = delete;

    // ---- The window's thread ----
    void put_voices(const voice::Pcm& pcm) {
        if (!voices_) return;
        // (more than 200 ms waiting: the output stopped (the game paused) or fell behind; dropped, never a growing delay)
        if (SDL_GetAudioStreamQueued(voices_) > voice::kRate / 5 * 2 * 2) SDL_ClearAudioStream(voices_);
        SDL_PutAudioStreamData(voices_, pcm.data(), static_cast<int>(sizeof pcm));
    }
    // 20 ms of what the output played (mono, 48 kHz), the oldest first; false: none waiting.
    bool take_played(voice::Pcm& pcm) {
        if (!played_ || SDL_GetAudioStreamAvailable(played_) < static_cast<int>(sizeof pcm)) return false;
        return SDL_GetAudioStreamData(played_, pcm.data(), static_cast<int>(sizeof pcm)) == static_cast<int>(sizeof pcm);
    }
    // Whether what is played is kept (for the echo canceller; off: nothing piles up).
    void keep_played(bool on) {
        if (!on && keeping_.exchange(false) && played_) SDL_ClearAudioStream(played_);
        if (on) keeping_ = true;
    }
    void clear() {
        if (voices_) SDL_ClearAudioStream(voices_);
        if (played_) SDL_ClearAudioStream(played_);
    }

    // ---- The audio thread ----
    // The voices added into the game's `frames` frames of `channels` (their first two: the front pair), then what is
    // played kept.
    void mix(int16_t* samples, std::size_t frames, int channels) {
        if (!voices_) return;
        const int want = static_cast<int>(frames * 4);
        if (SDL_GetAudioStreamAvailable(voices_) > 0) {
            scratch_.assign(frames * 2, 0);
            const int got = SDL_GetAudioStreamData(voices_, scratch_.data(), want);
            const std::size_t n = got > 0 ? static_cast<std::size_t>(got) / 4 : 0;
            for (std::size_t i = 0; i < n; ++i)
                for (int c = 0; c < 2; ++c) {
                    int16_t& s = samples[i * static_cast<std::size_t>(channels) + static_cast<std::size_t>(c)];
                    s = static_cast<int16_t>(std::clamp(static_cast<int>(s) + scratch_[2 * i + static_cast<std::size_t>(c)], -32768, 32767));
                }
        }
        if (!keeping_ || !played_) return;
        if (channels == 2) {
            SDL_PutAudioStreamData(played_, samples, want);
        } else {
            front_.resize(frames * 2);
            for (std::size_t i = 0; i < frames; ++i)
                front_[2 * i] = samples[i * static_cast<std::size_t>(channels)],
                front_[2 * i + 1] = samples[i * static_cast<std::size_t>(channels) + 1];
            SDL_PutAudioStreamData(played_, front_.data(), want);
        }
        // (half a second not taken: the canceller isn't running; dropped)
        if (SDL_GetAudioStreamQueued(played_) > voice::kRate / 2 * 2) SDL_ClearAudioStream(played_);
    }

private:
    SDL_AudioStream* voices_ = nullptr; // (voice frames in, the game's rate and pair out)
    SDL_AudioStream* played_ = nullptr; // (what the output played in, voice frames out)
    std::atomic<bool> keeping_{false};
    std::vector<int16_t> scratch_, front_;
};

class VoiceChat {
public:
    using Clock = std::chrono::steady_clock;
    // A room's carriers, whichever kind it is.
    struct Room {
        uint64_t id = 0;
        uint8_t my_seat = 0xFF;
        std::array<bool, voice::kSeats> seats{}; // (a player there)
        std::function<void(uint8_t seat, const std::vector<uint8_t>& data)> send;
        std::function<std::vector<std::pair<uint8_t, std::vector<uint8_t>>>()> take;
    };
    struct Options {
        bool enabled = true;     // Sound > Voice chat
        bool talk = false;       // push-to-talk now (held, or toggled on)
        int volume = 100;        // the voices' (0-200; 100: as they come, the fork's 2.5x gain left out)
        bool echo_cancel = true; // Sound > Echo cancellation
    };
    enum class Mic { none = -1, off = 0, on = 1, talking = 2 };

    // (tests: SPIKEOUT_TEST_VOICE_IN=WAV talks with that recording (16-bit mono 48 kHz, over and over) in place of the
    // microphone, push-to-talk held; SPIKEOUT_TEST_VOICE_OUT=WAV writes the voices heard (before the game's sound) at
    // the end: tools/voice-window-test.ps1)
    VoiceChat() {
        if (const char* in = std::getenv("SPIKEOUT_TEST_VOICE_IN")) {
            std::ifstream f(in, std::ios::binary);
            std::vector<char> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            for (std::size_t p = 12; p + 8 <= d.size();) {
                uint32_t size = 0;
                for (int i = 0; i < 4; ++i) size |= static_cast<uint32_t>(static_cast<uint8_t>(d[p + 4 + static_cast<std::size_t>(i)])) << (8 * i);
                if (std::string(d.data() + p, 4) == "data") {
                    test_in_.resize(std::min<std::size_t>(size, d.size() - p - 8) / 2);
                    std::copy_n(d.data() + p + 8, test_in_.size() * 2, reinterpret_cast<char*>(test_in_.data()));
                    break;
                }
                p += 8 + size + (size & 1);
            }
            SDL_Log("voice: test microphone %s, %u samples", in, static_cast<unsigned>(test_in_.size()));
        }
        if (const char* out = std::getenv("SPIKEOUT_TEST_VOICE_OUT")) test_out_path_ = out;
    }
    ~VoiceChat() {
        close_mic();
        if (!test_out_path_.empty()) {
            std::ofstream f(test_out_path_, std::ios::binary);
            auto u32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
            auto u16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
            const auto bytes = static_cast<uint32_t>(test_out_.size() * 2);
            f.write("RIFF", 4), u32(36 + bytes), f.write("WAVEfmt ", 8), u32(16), u16(1), u16(1), u32(voice::kRate),
                u32(voice::kRate * 2), u16(2), u16(16), f.write("data", 4), u32(bytes);
            f.write(reinterpret_cast<const char*>(test_out_.data()), static_cast<std::streamsize>(bytes));
        }
    }
    void release() { close_mic(), tap_ = nullptr; } // (before SDL_Quit, as VoiceTap's)
    VoiceChat(const VoiceChat&) = delete;
    VoiceChat& operator=(const VoiceChat&) = delete;

    // The game's sound output to mix into (none: the voices get an output of their own).
    void set_tap(VoiceTap* tap) {
        if (tap_ == tap) return;
        tap_ = tap;
        if (speaker_) SDL_DestroyAudioStream(std::exchange(speaker_, nullptr));
    }

    // Each frame the window draws. `room`: the room we are in (none: no voice).
    void update(const Room* room, const Options& o) {
        const auto now = Clock::now();
        if (!room || room->my_seat >= voice::kSeats) {
            if (in_room_) leave();
            return;
        }
        if (!in_room_ || room->id != room_id_ || room->my_seat != link_.my_seat()) {
            leave();
            link_.reset(room->id, room->my_seat);
            in_room_ = true, room_id_ = room->id, play_from_ = now, pulled_ = 0;
        }
        // (our voice on or off to every other seat, once a second and at once when it changes)
        if (const auto hello = link_.hello(o.enabled, now); !hello.empty())
            for (uint8_t s = 0; s < voice::kSeats; ++s)
                if (s != room->my_seat && room->seats[s]) room->send(s, hello);
        for (auto& [seat, data] : room->take())
            if (auto f = link_.receive(seat, data, now); f && o.enabled) receiver_.push(f->seat, f->seq, std::move(f->opus));
        for (uint8_t s = 0; s < voice::kSeats; ++s)
            if (!room->seats[s] || !link_.peer_on(s, now)) receiver_.forget(s);
        if (!o.enabled) {
            close_mic();
            receiver_.reset();
            if (tap_) tap_->keep_played(false);
            return;
        }
        play(o, now);
        capture(*room, o, now);
    }

    // The seat list's microphone for seat `seat` (ours: `talking` while push-to-talk is down).
    Mic mic(uint8_t seat, bool enabled) const {
        const auto now = Clock::now();
        if (!in_room_) return Mic::none;
        if (seat == link_.my_seat()) return !enabled ? Mic::off : talking_ ? Mic::talking : Mic::on;
        if (!link_.peer_has_voice(seat, now)) return Mic::none;
        if (!link_.peer_on(seat, now)) return Mic::off;
        return receiver_.speaking(seat) ? Mic::talking : Mic::on;
    }
    bool talking() const { return talking_; }
    const std::string& error() const { return error_; }

private:
    void leave() {
        close_mic();
        receiver_.reset();
        encoder_.reset();
        if (tap_) tap_->clear(), tap_->keep_played(false);
        in_room_ = false, talking_ = false, seq_ = 0;
    }

    // The voices: a frame each 20 ms of the clock (the receiver's buffer keeps them in time), into the game's output.
    void play(const Options& o, Clock::time_point now) {
        const auto due = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now - play_from_).count() / 20);
        if (due > pulled_ + 10) pulled_ = due - 10; // (a long stall (a window dragged): not every frame missed at once)
        for (; pulled_ < due; ++pulled_) {
            const auto pcm = receiver_.pull(o.volume);
            if (!test_out_path_.empty()) { // (tests: what is heard, silence included)
                const voice::Pcm silence{};
                const voice::Pcm& heard = pcm ? *pcm : silence;
                test_out_.insert(test_out_.end(), heard.begin(), heard.end());
            }
            if (!pcm) continue;
            if (tap_) {
                tap_->put_voices(*pcm);
            } else {
                if (!speaker_) {
                    const SDL_AudioSpec spec{SDL_AUDIO_S16, 1, voice::kRate};
                    speaker_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
                    if (speaker_) SDL_ResumeAudioStreamDevice(speaker_);
                }
                if (speaker_) {
                    if (SDL_GetAudioStreamQueued(speaker_) > voice::kRate / 5 * 2) SDL_ClearAudioStream(speaker_);
                    SDL_PutAudioStreamData(speaker_, pcm->data(), static_cast<int>(sizeof *pcm));
                }
            }
        }
    }

    void capture(const Room& room, const Options& o, Clock::time_point now) {
        if (!test_in_.empty()) return test_capture(room, now);
        if (o.talk) wanted_mic_ = true; // (opened at the first press, then kept: no prompt or click at each one)
        if (!wanted_mic_) return;
        if (!mic_ && !mic_failed_) {
            const SDL_AudioSpec spec{SDL_AUDIO_S16, 1, voice::kRate};
            mic_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_RECORDING, &spec, nullptr, nullptr);
            if (!mic_ || !SDL_ResumeAudioStreamDevice(mic_)) {
                error_ = std::string("no microphone: ") + SDL_GetError();
                SDL_Log("voice: %s", error_.c_str());
                if (mic_) SDL_DestroyAudioStream(std::exchange(mic_, nullptr));
                mic_failed_ = true, fail_at_ = now;
                return;
            }
            error_.clear();
            echo_.reset();
        }
        if (!mic_) {
            if (now - fail_at_ > std::chrono::seconds(5)) mic_failed_ = false; // (tried again now and then: plugged in later)
            return;
        }
        if (tap_) tap_->keep_played(o.echo_cancel);
        const int frame_bytes = static_cast<int>(sizeof(voice::Pcm));
        int available = SDL_GetAudioStreamAvailable(mic_);
        if (available > 10 * frame_bytes) { // (fallen behind: the newest kept)
            SDL_ClearAudioStream(mic_);
            available = 0;
        }
        for (; available >= frame_bytes; available -= frame_bytes) {
            voice::Pcm pcm, clean;
            if (SDL_GetAudioStreamData(mic_, pcm.data(), frame_bytes) != frame_bytes) break;
            if (o.echo_cancel && tap_) {
                // (what was played since, first: the canceller learns the echo's path from it)
                voice::Pcm played;
                while (tap_->take_played(played)) echo_.played(played);
                echo_.capture(pcm, clean);
            } else {
                clean = pcm;
            }
            if (!encoder_.push(clean, o.talk, [&](const std::vector<uint8_t>& opus) {
                    const uint32_t seq = seq_++;
                    for (uint8_t s = 0; s < voice::kSeats; ++s)
                        if (s != room.my_seat && room.seats[s])
                            if (const auto out = link_.frame(s, seq, opus); !out.empty()) room.send(s, out);
                }))
                error_ = "voice coding failed";
        }
        talking_ = o.talk;
    }

    // (tests: the recording in place of the microphone, a frame each 20 ms of the clock, always talking)
    void test_capture(const Room& room, Clock::time_point now) {
        if (test_at_ == Clock::time_point{}) test_at_ = now;
        for (; now - test_at_ >= std::chrono::milliseconds(20); test_at_ += std::chrono::milliseconds(20)) {
            voice::Pcm pcm;
            for (int16_t& s : pcm) s = test_in_[test_pos_++ % test_in_.size()];
            encoder_.push(pcm, true, [&](const std::vector<uint8_t>& opus) {
                const uint32_t seq = seq_++;
                for (uint8_t s = 0; s < voice::kSeats; ++s)
                    if (s != room.my_seat && room.seats[s])
                        if (const auto out = link_.frame(s, seq, opus); !out.empty()) room.send(s, out);
            });
        }
        talking_ = true;
    }

    void close_mic() {
        if (mic_) SDL_DestroyAudioStream(std::exchange(mic_, nullptr));
        if (speaker_) SDL_DestroyAudioStream(std::exchange(speaker_, nullptr));
        wanted_mic_ = false, mic_failed_ = false, talking_ = false;
    }

    net::VoiceLink link_;
    voice::Encoder encoder_;
    voice::Receiver receiver_;
    voice::EchoCanceller echo_;
    VoiceTap* tap_ = nullptr;
    SDL_AudioStream* mic_ = nullptr;
    SDL_AudioStream* speaker_ = nullptr; // (no game sound to mix into)
    bool in_room_ = false, wanted_mic_ = false, mic_failed_ = false, talking_ = false;
    uint64_t room_id_ = 0, pulled_ = 0;
    uint32_t seq_ = 0;
    Clock::time_point play_from_{}, fail_at_{};
    std::vector<int16_t> test_in_, test_out_;
    std::size_t test_pos_ = 0;
    std::string test_out_path_;
    Clock::time_point test_at_{};
    std::string error_;
};

// Sound > Microphone test: the microphone opened only while the test is on (alone, no room needed; nothing sent), its
// level as a meter's lit segments; "Hear yourself" plays it back as the team would hear it (the echo canceller, Opus
// coded and decoded at the room's settings), on an output of its own. The segments span -60 to 0 dB of the frame's
// mean level, the same measure as the speech gate's (voice::level: a frame under it is not sent): `quiet` below it.
// The devices are opened on a thread of their own (Windows takes up to a second: the menu never waits).
class MicTest {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr int kSegments = 16;
    static constexpr int kLoud = 13;     // (the first red segment)
    static constexpr int kYellow = 10;   // (the first yellow one)

    MicTest() = default;
    MicTest(const MicTest&) = delete;
    MicTest& operator=(const MicTest&) = delete;
    ~MicTest() { release(); }
    void release() { // (before SDL_Quit, as VoiceTap's)
        update(false, false, false, 100);
        if (opening_.valid()) close(opening_.get());
    }

    // Each frame drawn. `on`: the test is on; `hear`: Hear yourself; `echo_cancel`: Sound > Echo cancellation.
    void update(bool on, bool hear, bool echo_cancel, int volume) {
        if (opening_.valid() && opening_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            Devices d = opening_.get();
            if (!on) close(d); // (turned off while it opened)
            else {
                devices_ = d;
                if (!devices_.mic && test_in_.empty()) error_ = "No microphone", failed_at_ = Clock::now();
                else error_.clear();
            }
        }
        if (!on) {
            if (std::exchange(was_on_, false)) { // (once, at the end: not every frame)
                close(std::exchange(devices_, {}));
                level_ = 0, gate_hold_ = 0, loud_enough_ = false, error_.clear(), test_at_ = {}, failed_at_ = {};
                reset_voice();
            }
            return;
        }
        was_on_ = true;
        const auto now = Clock::now();
        if (const char* in = std::getenv("SPIKEOUT_TEST_VOICE_IN"); in && test_in_.empty()) load(in);
        const bool first = !devices_.mic && !devices_.speaker && failed_at_ == Clock::time_point{};
        const bool again = failed_at_ != Clock::time_point{} && now - failed_at_ > std::chrono::seconds(2); // (plugged in meanwhile)
        if (!opening_.valid() && (first || again)) {
            close(std::exchange(devices_, {}));
            failed_at_ = {};
            opening_ = std::async(std::launch::async, [test = !test_in_.empty()] { return open(test); });
        }
        if (hear != hearing_) hearing_ = hear, reset_voice();
        if (!test_in_.empty()) { // (tests: the recording in place of the microphone, a frame each 20 ms)
            if (test_at_ == Clock::time_point{}) test_at_ = now;
            for (; now - test_at_ >= std::chrono::milliseconds(20); test_at_ += std::chrono::milliseconds(20)) {
                voice::Pcm pcm;
                for (int16_t& s : pcm) s = test_in_[test_pos_++ % test_in_.size()];
                take(pcm, echo_cancel, volume);
            }
            return;
        }
        if (!devices_.mic) return;
        const int frame_bytes = static_cast<int>(sizeof(voice::Pcm));
        int available = SDL_GetAudioStreamAvailable(devices_.mic);
        if (available > 10 * frame_bytes) SDL_ClearAudioStream(devices_.mic), available = 0; // (fallen behind)
        for (; available >= frame_bytes; available -= frame_bytes) {
            voice::Pcm pcm;
            if (SDL_GetAudioStreamData(devices_.mic, pcm.data(), frame_bytes) != frame_bytes) break;
            take(pcm, echo_cancel, volume);
        }
    }

    // Lit segments, 0 to kSegments; `quiet`: under the speech gate (not sent); `ready`: the microphone is open.
    int segments() const { return std::clamp(static_cast<int>(std::lround(level_ * kSegments)), 0, kSegments); }
    bool quiet() const { return !loud_enough_; }
    bool ready() const { return devices_.mic != nullptr || !test_in_.empty(); }
    const std::string& error() const { return error_; }

private:
    struct Devices {
        SDL_AudioStream* mic = nullptr;
        SDL_AudioStream* speaker = nullptr;
    };
    static Devices open(bool test) {
        const SDL_AudioSpec spec{SDL_AUDIO_S16, 1, voice::kRate};
        Devices d;
        if (!test) {
            d.mic = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_RECORDING, &spec, nullptr, nullptr);
            if (d.mic && !SDL_ResumeAudioStreamDevice(d.mic)) SDL_DestroyAudioStream(std::exchange(d.mic, nullptr));
            if (!d.mic) SDL_Log("voice: microphone test: no microphone: %s", SDL_GetError());
        }
        d.speaker = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
        if (d.speaker) SDL_ResumeAudioStreamDevice(d.speaker);
        return d;
    }
    static void close(Devices d) {
        if (d.mic) SDL_DestroyAudioStream(d.mic);
        if (d.speaker) SDL_DestroyAudioStream(d.speaker);
    }
    void reset_voice() {
        encoder_.reset(), receiver_.reset(), echo_.reset();
        seq_ = 0;
        if (devices_.speaker) SDL_ClearAudioStream(devices_.speaker);
    }

    // A frame from the microphone: what would be sent (the echo canceller's output) measured, and with Hear yourself
    // coded, decoded and played as the team would hear it.
    void take(const voice::Pcm& pcm, bool echo_cancel, int volume) {
        voice::Pcm clean = pcm;
        if (hearing_ && echo_cancel) echo_.capture(pcm, clean); // (what it played back, out: no howling on speakers)
        int64_t sum = 0;
        for (const int16_t s : clean) sum += std::abs(static_cast<int>(s));
        const double mean = static_cast<double>(sum) / static_cast<double>(clean.size());
        const double db = mean > 0 ? 20.0 * std::log10(mean / 32768.0) : -96.0;
        const double now = std::clamp((db + 60.0) / 60.0, 0.0, 1.0);
        level_ = now > level_ ? now : level_ * 0.85 + now * 0.15; // (up at once, down over ~150 ms: readable)
        if (voice::level(clean) > 0) gate_hold_ = 15; // (as the gate: kept a little after speech, ~300 ms)
        loud_enough_ = gate_hold_ > 0;
        if (gate_hold_ > 0) --gate_hold_;
        if (!hearing_) return;
        encoder_.push(clean, true, [&](const std::vector<uint8_t>& opus) { receiver_.push(0, seq_++, opus); });
        const auto heard = receiver_.pull(volume);
        const voice::Pcm silence{};
        const voice::Pcm& out = heard ? *heard : silence;
        if (echo_cancel) echo_.played(out);
        if (devices_.speaker) {
            if (SDL_GetAudioStreamQueued(devices_.speaker) > voice::kRate / 5 * 2) SDL_ClearAudioStream(devices_.speaker);
            SDL_PutAudioStreamData(devices_.speaker, out.data(), static_cast<int>(sizeof out));
        }
    }
    void load(const char* path) {
        std::ifstream f(path, std::ios::binary);
        std::vector<char> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        for (std::size_t p = 12; p + 8 <= d.size();) {
            uint32_t size = 0;
            for (int i = 0; i < 4; ++i) size |= static_cast<uint32_t>(static_cast<uint8_t>(d[p + 4 + static_cast<std::size_t>(i)])) << (8 * i);
            if (std::string(d.data() + p, 4) == "data") {
                test_in_.resize(std::min<std::size_t>(size, d.size() - p - 8) / 2);
                std::copy_n(d.data() + p + 8, test_in_.size() * 2, reinterpret_cast<char*>(test_in_.data()));
                break;
            }
            p += 8 + size + (size & 1);
        }
        if (test_in_.empty()) test_in_.assign(1, 0);
    }

    Devices devices_;
    std::future<Devices> opening_;
    voice::Encoder encoder_;
    voice::Receiver receiver_;
    voice::EchoCanceller echo_;
    uint32_t seq_ = 0;
    bool hearing_ = false, loud_enough_ = false, was_on_ = false;
    int gate_hold_ = 0;
    double level_ = 0;
    std::string error_;
    Clock::time_point failed_at_{}, test_at_{};
    std::vector<int16_t> test_in_;
    std::size_t test_pos_ = 0;
};

} // namespace tools
