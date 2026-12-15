#include "net/voice_link.hpp"

#include <monocypher.h>

#include <algorithm>
#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#elif defined(__APPLE__)
#include <stdlib.h>
#else
#include <sys/random.h>
#endif

namespace net {
namespace {

constexpr uint8_t kVersion = 1;
constexpr uint8_t kHello = 1, kFrame = 2;
constexpr std::size_t kTag = 16;
constexpr std::size_t kFrameHead = 1 + 4; // kind, number

bool random_bytes(uint8_t* out, std::size_t n) {
#ifdef _WIN32
    return BCryptGenRandom(nullptr, out, static_cast<ULONG>(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#elif defined(__APPLE__)
    arc4random_buf(out, n);
    return true;
#else
    while (n) {
        const ssize_t got = getrandom(out, n, 0);
        if (got <= 0) return false;
        out += got, n -= static_cast<std::size_t>(got);
    }
    return true;
#endif
}

void put32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
uint32_t get32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
           static_cast<uint32_t>(p[3]) << 24;
}

} // namespace

VoiceLink::VoiceLink() { reset(0, 0xFF); }

void VoiceLink::reset(uint64_t room, uint8_t my_seat) {
    room_ = room, my_seat_ = my_seat;
    has_key_ = random_bytes(secret_.data(), secret_.size());
    if (has_key_) crypto_x25519_public_key(public_.data(), secret_.data());
    peers_ = {};
    hello_any_ = false, said_on_ = false;
}

std::vector<uint8_t> VoiceLink::hello(bool on, Clock::time_point now) {
    if (!ready()) return {};
    if (hello_any_ && on == said_on_ && now - hello_sent_ < kHelloEvery) return {};
    hello_any_ = true, said_on_ = on, hello_sent_ = now;
    std::vector<uint8_t> out{kHello, kVersion, static_cast<uint8_t>(on ? 1 : 0)};
    out.insert(out.end(), public_.begin(), public_.end());
    return out;
}

std::array<uint8_t, 24> VoiceLink::nonce(uint8_t from, uint8_t to, uint32_t seq) const {
    std::array<uint8_t, 24> n{};
    for (int i = 0; i < 8; ++i) n[static_cast<std::size_t>(i)] = static_cast<uint8_t>(room_ >> (8 * i));
    n[8] = from, n[9] = to;
    put32(n.data() + 10, seq);
    return n;
}

void VoiceLink::derive(uint8_t seat) {
    Peer& p = peers_[seat];
    p.key.reset();
    if (!has_key_ || !p.pub) return;
    Key shared{};
    crypto_x25519(shared.data(), secret_.data(), p.pub->data());
    if (crypto_verify32(shared.data(), Key{}.data()) == 0) return; // (a key that agrees on nothing: refused)
    // (the key from the shared secret, the room and both public keys, the lower first: the same on both machines)
    const Key& a = std::min(public_, *p.pub);
    const Key& b = std::max(public_, *p.pub);
    std::array<uint8_t, 8 + 64 + 16> info{};
    for (int i = 0; i < 8; ++i) info[static_cast<std::size_t>(i)] = static_cast<uint8_t>(room_ >> (8 * i));
    std::copy(a.begin(), a.end(), info.begin() + 8);
    std::copy(b.begin(), b.end(), info.begin() + 40);
    std::memcpy(info.data() + 72, "Spikeout voice 1", 16);
    Key key{};
    crypto_blake2b_keyed(key.data(), key.size(), shared.data(), shared.size(), info.data(), info.size());
    crypto_wipe(shared.data(), shared.size());
    p.key = key;
}

std::vector<uint8_t> VoiceLink::frame(uint8_t to, uint32_t seq, std::span<const uint8_t> opus) const {
    if (!ready() || to >= kSeats || to == my_seat_ || opus.empty() || opus.size() > kMaxOpus) return {};
    const Peer& p = peers_[to];
    if (!p.key || !p.on) return {};
    std::vector<uint8_t> out(kFrameHead + opus.size() + kTag);
    out[0] = kFrame;
    put32(out.data() + 1, seq);
    const auto n = nonce(my_seat_, to, seq);
    crypto_aead_lock(out.data() + kFrameHead, out.data() + kFrameHead + opus.size(), p.key->data(), n.data(),
                     out.data(), kFrameHead, opus.data(), opus.size());
    return out;
}

std::optional<VoiceLink::Frame> VoiceLink::receive(uint8_t from, std::span<const uint8_t> data, Clock::time_point now) {
    if (!ready() || from >= kSeats || from == my_seat_ || data.empty()) return std::nullopt;
    Peer& p = peers_[from];
    if (data[0] == kHello) {
        if (data.size() != 3 + 32 || data[1] != kVersion) return std::nullopt;
        Key pub{};
        std::copy(data.begin() + 3, data.end(), pub.begin());
        if (!p.pub || *p.pub != pub) { // (a new player in the seat, or its room rejoined: a new key, its numbers anew)
            p = Peer{};
            p.pub = pub;
            derive(from);
        }
        p.on = (data[2] & 1) != 0;
        p.heard = now;
        return std::nullopt;
    }
    if (data[0] != kFrame || data.size() <= kFrameHead + kTag || data.size() > kFrameHead + kMaxOpus + kTag) return std::nullopt;
    if (!p.key || !p.on || now - p.heard > kPeerQuiet) return std::nullopt;
    const uint32_t seq = get32(data.data() + 1);
    // (had before, or too old for the window: dropped before the work of unlocking it)
    if (p.any) {
        const int32_t ahead = static_cast<int32_t>(seq - p.newest);
        if (ahead <= 0 && (-ahead >= 64 || (p.seen >> -ahead) & 1)) return std::nullopt;
    }
    Frame f{from, seq, std::vector<uint8_t>(data.size() - kFrameHead - kTag)};
    const auto n = nonce(from, my_seat_, seq);
    if (crypto_aead_unlock(f.opus.data(), data.data() + kFrameHead + f.opus.size(), p.key->data(), n.data(),
                           data.data(), kFrameHead, data.data() + kFrameHead, f.opus.size()) != 0)
        return std::nullopt;
    if (!p.any) {
        p.any = true, p.newest = seq, p.seen = 1;
    } else {
        const int32_t ahead = static_cast<int32_t>(seq - p.newest);
        if (ahead > 0) {
            p.seen = ahead >= 64 ? 1 : (p.seen << ahead) | 1;
            p.newest = seq;
        } else {
            p.seen |= uint64_t{1} << -ahead;
        }
    }
    return f;
}

bool VoiceLink::peer_on(uint8_t seat, Clock::time_point now) const {
    return seat < kSeats && seat != my_seat_ && peers_[seat].key && peers_[seat].on && now - peers_[seat].heard <= kPeerQuiet;
}

bool VoiceLink::peer_has_voice(uint8_t seat, Clock::time_point now) const {
    return seat < kSeats && seat != my_seat_ && peers_[seat].pub && now - peers_[seat].heard <= kPeerQuiet;
}

} // namespace net
