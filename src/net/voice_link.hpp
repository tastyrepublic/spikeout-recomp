// Team voice's packets, the same in every kind of room (Session: network play; DirectRoom: arcade link). The room only
// carries them (its own datagram kind, to one seat); what is in them is made and read here:
//  - a hello (each second, and at once when it changes): this machine's voice on or off and its public key (X25519,
//    a fresh pair for every room);
//  - a voice frame: one Opus packet (20 ms), locked for the one seat it goes to (XChaCha20-Poly1305 with the key the
//    two machines' keys agree on, Monocypher), numbered so that losses, the order and a frame played twice are known.
// Nothing about voice goes through a server of ours or anyone's: only where the room's own datagrams go (straight to
// a player, or through the room's relay). Adapted in its design from the DIY Game Lab fork's room voice
// (github.com/diygamelab-ai/diygamelab-spikeout-recomp, GPL-3.0, src/net/session.cpp), its account and relay left out.
#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace net {

class VoiceLink {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::size_t kSeats = 4;
    static constexpr std::size_t kMaxOpus = 400;            // (a 20 ms Opus packet at our rates is under 120 bytes)
    static constexpr auto kHelloEvery = std::chrono::seconds(1);
    static constexpr auto kPeerQuiet = std::chrono::seconds(4); // (no hello for this long: its voice taken as gone)

    struct Frame {
        uint8_t seat = 0;
        uint32_t seq = 0;
        std::vector<uint8_t> opus;
    };

    VoiceLink();

    // A room joined (or a seat taken): a fresh key pair, every other seat forgotten. `room`: the room's id (Session's
    // session_id, DirectRoom's session), in every frame's nonce and the keys' derivation.
    void reset(uint64_t room, uint8_t my_seat);
    uint8_t my_seat() const { return my_seat_; }
    bool ready() const { return has_key_ && my_seat_ < kSeats; }

    // The hello to send to every other seat now (empty: not due). `on`: our voice on (chat enabled).
    std::vector<uint8_t> hello(bool on, Clock::time_point now);
    // A voice frame for seat `to` (empty: we have no key with it yet, or its voice is off). `seq` counts our frames.
    std::vector<uint8_t> frame(uint8_t to, uint32_t seq, std::span<const uint8_t> opus) const;
    // A datagram's voice part from seat `from`: a hello (taken in, nothing returned) or a frame (returned, unlocked;
    // nothing if it isn't genuine, is from a seat whose voice is off, or was had before).
    std::optional<Frame> receive(uint8_t from, std::span<const uint8_t> data, Clock::time_point now);

    // A seat with its voice on that we can talk with (its hello heard lately, a key agreed).
    bool peer_on(uint8_t seat, Clock::time_point now) const;
    // A seat that has said it has voice at all (its voice on or off: its hello heard lately).
    bool peer_has_voice(uint8_t seat, Clock::time_point now) const;

private:
    using Key = std::array<uint8_t, 32>;
    struct Peer {
        std::optional<Key> pub, key;
        bool on = false;
        Clock::time_point heard{};
        uint32_t newest = 0;  // the newest frame's number had
        uint64_t seen = 0;    // bit n: frame newest - n had (a window of 64 against replays)
        bool any = false;
    };
    void derive(uint8_t seat);
    std::array<uint8_t, 24> nonce(uint8_t from, uint8_t to, uint32_t seq) const;

    uint64_t room_ = 0;
    uint8_t my_seat_ = 0xFF;
    Key secret_{}, public_{};
    bool has_key_ = false;
    bool said_on_ = false;
    Clock::time_point hello_sent_{};
    bool hello_any_ = false;
    std::array<Peer, kSeats> peers_{};
};

} // namespace net
