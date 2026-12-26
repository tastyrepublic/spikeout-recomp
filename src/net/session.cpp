#include "net/session.hpp"

#include "net/compress.hpp"
#include "net/event_log.hpp"
#include "net/pace.hpp"
#include "net/test_line.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <type_traits>
#include <utility>

namespace net {

namespace {

using Clock = std::chrono::steady_clock;

// Every datagram: "SK", the protocol, its type, the session, the sender's seat (13 bytes).
// (kGoodbye: a player leaving, as a datagram of its own too, sent beside the reliable goodbye. In an internet test
// (2026-11-06) a one-board player's reliable goodbye, sent in one burst as it quit, never came (2 pieces queued, so
// not its window), and the others held kDropInGame for it; with this datagram too it came. A build without it
// ignores the type.)
// (kClosed: a host leaving, to every network its beacons go to: the game is no longer at its port, off the lists at once
// (Discovery; they kept it 3 s). The room may go on at another port, its next host's. A build without it ignores the type.)
// (kUrgent: a drop's messages (kSuspect, kHave, kIdle) as datagrams too, beside the reliable ones: in internet tests a
// player's goodbye held the others 2-5 s, those waiting behind one-board backups' pieces in the reliable channel,
// 2026-11-07; each harmless twice)
enum Type : uint8_t { kBeacon = 1, kJoin = 2, kReliable = 3, kInput = 4, kRefuse = 5, kPunch = 6, kGoodbye = 7, kNodeData = 8, kUrgent = 9, kClosed = 10, kVoice = 11, kRemoved = 12,
                      kProbe = 13 }; // (a route tested: routes(), on_probe)
constexpr uint8_t kNoSeat = 0xFF;

// Control messages, on the reliable channel.
enum Message : uint8_t { kWelcome = 1, kRoster = 2, kStart = 3, kSuspect = 4, kHave = 5, kIdle = 6, kHash = 7, kBye = 8, kCabinet = 9,
                        kState = 10, kWantState = 11, kTake = 12, kTaken = 13, kWantBoard = 14, kBoard = 15, kParting = 16, kBackup = 17,
                        kWantBackup = 18, kStatus = 19,
                        kWatchWelcome = 20, // (the host to a spectator: its number, the seats, whether the game is on)
                        kWatchInfo = 21,    // (the host to its spectators: every seat as the host sees it, and their count)
                        kWatchers = 22,     // (the host to the players: how many watch, and who)
                        kWatchMode = 23,    // (a spectator to the host: it runs one board: the players' backups wanted)
                        kStateSize = 24,    // (before kState: its size, for the receiver's progress)
                        kNode = 25,         // (its own board's part of a link packet, for one board a PC's check: Session::send_node)
                        // A joiner's state in chunks from several players (Session::share_capture): the host asks its
                        // helpers to take every board's state at a frame (kShareAt), sends the joiner and them the plan
                        // (kSharePlan: each chunk's hash and packed size, who sends it), each sends its chunks (kShareChunk)
                        // or says which of them it can't (kShareCant: its own differ), the joiner asks the host for any
                        // missing (kShareWant)
                        kShareAt = 26, kSharePlan = 27, kShareChunk = 28, kShareCant = 29, kShareWant = 30,
                        // A joiner that saw the game's Communication error just after its join: the host asked to save a report
                        // of its own (its recording from the game's start: the room's history before the error; Session::ask_report)
                        kWantReport = 31,
                        // A player stepping aside (too slow for the room: docs/slow-players.md, step 7): its inputs its own to the
                        // frame given, its cabinet open from the next (filled by the authority, the character idle), the seat kept
                        // for it as for a joiner; its board's state at that frame's end to come for one-board machines (as a
                        // parting's). It watches, and takes the seat back as a joiner does (kTake). Session::step_aside
                        kAside = 32,
                        // The room timing plan (docs/room-timing.md): the authority's, each seat's input delay and offset (Session::send_plan)
                        kPlan = 33,
                        // A seat taken from a frame its player won't reach in time (catching up slower than it measured):
                        // moved later before the room gets there, so nobody waits for it (Session::postpone_seat). Asked of
                        // the authority with the frame it was given and a new meeting (as kTake's); kRetaken to everyone
                        // (the seat, the frame it was given, the new one; the same: refused, too near)
                        kPostpone = 34, kRetaken = 35 };

// Spectators (docs/netplay.md, "Spectators"): each talks to the room's host only, sending as kWatcherBase + its
// number; the players never wait for them, nor count them. They take every seat's inputs from the host and run each
// frame once every seat's are in kWatchLag frames beyond it (about 2 s behind, so a late input never stalls them).
constexpr uint8_t kWatcherBase = 0x10;
constexpr auto kWatchInfoEvery = std::chrono::milliseconds(1000);

constexpr std::size_t kFragment = 1000;    // reliable payload a datagram
// Reliable fragments in flight: at least kWindow, more on a far line, as many as its pace carries in its round trip and a
// half (pump_reliable). Fixed at 256 (~256 KB), a 150 ms line carried ~2 MB/s at best whatever its pace: a far player's
// backups at a coin took over a second, the room going back 140 frames for them (net-cases g23o, 2026-11-30). A near
// line (round trip ~1 ms) stays at kWindow.
constexpr std::size_t kWindow = 256;
constexpr std::size_t kWindowMost = 2048;
constexpr std::size_t kSackWords = kWindowMost / 64; // (an acknowledgement names which of the whole window it has: Reliable::Sack)
constexpr uint64_t kTakeMargin = 8;        // frames ahead a cabinet is handed to the player taking it
constexpr uint64_t kTakeAheadMost = 3600;  // (and asked for further ahead, by a joiner still catching up: a minute at most)
// (frames: a cabinet's frame moved later (kPostpone) only while the authority is this far short of it: every machine then
// short of it too (time sync keeps them within a few frames), none run on its player's inputs there; a parting's 35 and
// the way there and back)
constexpr uint64_t kPostponeLead = 60;
constexpr uint64_t kSeatFrameEvery = 32; // (a seat taken in progress from a multiple of it: rollback keeps those frames, tools::rollback::kAlways)
constexpr double kMeetGame = 57.52;        // (the game's frames a second, recomp::FrameTiming::kRefreshHz: the meeting's sum)
// The authority fills the cabinets no player has (none pressed) this many frames past its own inputs. A one-board
// machine's side runs read a cabinet's next frame's inputs before this machine's own of it are set (input delay 0:
// at the end of that frame), so a one-board authority waited for its own filling for good (2026-11-13, issue 22's
// tests: a one-board room with an empty seat stood still at its hand-back, frame 100,294, waiting for seat 2's 100,295).
// Safe: an empty cabinet's inputs are none whatever comes, and a player taking one gets it past what was filled (kTake:
// its stream's next + kTakeMargin).
constexpr uint64_t kOpenAhead = 8;
constexpr auto kResend = std::chrono::milliseconds(150);
constexpr std::size_t kChunkFrames = 64;   // input frames a seat a datagram
constexpr auto kInputResend = std::chrono::milliseconds(4);
constexpr auto kKeepAlive = std::chrono::milliseconds(100);
constexpr auto kJoinRetry = std::chrono::milliseconds(400);
constexpr auto kTakeRetry = std::chrono::seconds(2); // a cabinet asked for again, until it's handed over
constexpr auto kBeaconEvery = std::chrono::milliseconds(1000);

class Writer {
public:
    std::vector<uint8_t> out;
    void u8(uint8_t v) { out.push_back(v); }
    void u16(uint16_t v) { for (int i = 0; i < 2; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i))); }
    void u32(uint32_t v) { for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i))); }
    void u64(uint64_t v) { for (int i = 0; i < 8; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i))); }
    void bytes(const std::vector<uint8_t>& b) {
        u32(static_cast<uint32_t>(b.size()));
        out.insert(out.end(), b.begin(), b.end());
    }
    void str(const std::string& s) {
        u8(static_cast<uint8_t>(std::min<std::size_t>(s.size(), 255)));
        out.insert(out.end(), s.begin(), s.begin() + static_cast<std::ptrdiff_t>(std::min<std::size_t>(s.size(), 255)));
    }
};

class Reader {
public:
    Reader(const uint8_t* p, std::size_t n) : p_(p), n_(n) {}
    bool ok() const { return ok_; }
    std::size_t left() const { return n_ - pos_; }
    uint8_t u8() { return static_cast<uint8_t>(take(1)); }
    uint16_t u16() { return static_cast<uint16_t>(take(2)); }
    uint32_t u32() { return static_cast<uint32_t>(take(4)); }
    uint64_t u64() { return take(8); }
    std::vector<uint8_t> bytes() {
        const uint32_t n = u32();
        if (!ok_ || n > left()) return fail<std::vector<uint8_t>>();
        std::vector<uint8_t> b(p_ + pos_, p_ + pos_ + n);
        pos_ += n;
        return b;
    }
    std::string str() {
        const uint8_t n = u8();
        if (!ok_ || n > left()) return fail<std::string>();
        std::string s(reinterpret_cast<const char*>(p_ + pos_), n);
        pos_ += n;
        return s;
    }
    const uint8_t* here() const { return p_ + pos_; }
    void skip(std::size_t n) {
        if (n > left()) ok_ = false;
        else pos_ += n;
    }

private:
    uint64_t take(int n) {
        if (!ok_ || static_cast<std::size_t>(n) > left()) {
            ok_ = false;
            return 0;
        }
        uint64_t v = 0;
        for (int i = 0; i < n; ++i) v |= uint64_t{p_[pos_ + static_cast<std::size_t>(i)]} << (8 * i);
        pos_ += static_cast<std::size_t>(n);
        return v;
    }
    template <class T> T fail() {
        ok_ = false;
        return T{};
    }
    const uint8_t* p_;
    std::size_t n_, pos_ = 0;
    bool ok_ = true;
};

Writer header(Type type, uint64_t session, uint8_t from) {
    Writer w;
    w.u8('S'), w.u8('K'), w.u8(kProtocol), w.u8(type), w.u64(session), w.u8(from);
    return w;
}

// Messages split into fragments, each sent until acknowledged, delivered
// in order (go-back-N with a window).
struct Reliable {
    struct Fragment {
        uint32_t seq;
        uint8_t flags; // 1: a message's first, 2: its last, 4: the quick lane's (queue_ahead: put together apart)
        std::vector<uint8_t> data;
        Clock::time_point sent{};
        bool ever_sent = false;
        bool sacked = false; // (the receiver has it, beyond a gap: not sent again)
    };
    std::deque<Fragment> out;
    uint32_t next_seq = 0;
    // (the end of the last backup queued here: Session::backup_through; issue 30, a far player's backups piled up)
    uint32_t backup_end = 0;
    bool through(uint32_t end) const { return out.empty() || static_cast<int32_t>(out.front().seq - end) >= 0; }
    // Receiving
    uint32_t rx_next = 0;
    std::map<uint32_t, std::pair<uint8_t, std::vector<uint8_t>>> early;
    std::vector<uint8_t> assembling, assembling_quick;
    bool ack_due = false;

    void queue(const std::vector<uint8_t>& message) {
        for (std::size_t at = 0; at < message.size() || at == 0; at += kFragment) {
            const std::size_t n = std::min(kFragment, message.size() - at);
            Fragment f{next_seq++, 0, std::vector<uint8_t>(message.begin() + static_cast<std::ptrdiff_t>(at),
                                                         message.begin() + static_cast<std::ptrdiff_t>(at + n))};
            if (at == 0) f.flags |= 1;
            if (at + n >= message.size()) f.flags |= 2;
            out.push_back(std::move(f));
            if (message.empty()) break;
        }
    }
    // The quick lane (docs/sending.md, part 5): a small message that mustn't wait behind a big transfer (a hash, a
    // status, a seat's request, a parting) put ahead of the pieces not sent yet, which are numbered after it: the
    // receiver still takes everything in order, so it overtakes only the unsent rest of what was queued before it.
    // Returns the first number moved and by how much (marks of pieces from there on move with them: backup_end here,
    // a peer's state_first/state_end).
    std::pair<uint32_t, uint32_t> queue_ahead(const std::vector<uint8_t>& message) {
        // (after the quick ones not sent yet either: they keep their order among themselves)
        auto it = std::find_if(out.begin(), out.end(), [](const Fragment& f) { return !f.ever_sent && !(f.flags & 4); });
        const uint32_t at = it == out.end() ? next_seq : it->seq;
        std::vector<Fragment> pieces;
        uint32_t seq = at;
        for (std::size_t from = 0; from < message.size() || from == 0; from += kFragment) {
            const std::size_t n = std::min(kFragment, message.size() - from);
            Fragment f{seq++, 4, std::vector<uint8_t>(message.begin() + static_cast<std::ptrdiff_t>(from),
                                                     message.begin() + static_cast<std::ptrdiff_t>(from + n))};
            if (from == 0) f.flags |= 1;
            if (from + n >= message.size()) f.flags |= 2;
            pieces.push_back(std::move(f));
            if (message.empty()) break;
        }
        const uint32_t count = seq - at;
        for (auto j = it; j != out.end(); ++j) j->seq += count;
        out.insert(it, std::make_move_iterator(pieces.begin()), std::make_move_iterator(pieces.end()));
        next_seq += count;
        if (static_cast<int32_t>(backup_end - at) > 0) backup_end += count;
        return {at, count};
    }
    // Acknowledged: everything before `ack`, and of the 64 pieces after it, those `sack`'s bits name (bit i: ack + 1
    // + i) that came beyond the gap: only the pieces really lost are sent again (one lost piece no longer brings its
    // whole window again, which a slow line or a relay drops in turn).
    // (the whole window since 2026-11-24, kProtocol 4: 64 pieces before, every piece further past a lost one was sent
    // again and counted lost, the pace halved over and over: a 2 MB/s line with 0.5% loss carried a joiner's state at
    // 0.4-0.8 MB/s)
    using Sack = std::array<uint64_t, kSackWords>;
    void acked(uint32_t ack, const Sack& sack) {
        while (!out.empty() && static_cast<int32_t>(out.front().seq - ack) < 0) {
            if (out.front().ever_sent && !out.front().sacked) delivered += out.front().data.size() + 32;
            if (out.front().ever_sent) newest_had = std::max(newest_had, out.front().sent);
            out.pop_front(), ++answers;
        }
        if (sack == Sack{}) return;
        for (Fragment& f : out) {
            const int32_t d = static_cast<int32_t>(f.seq - ack) - 1;
            if (d < 0) continue;
            if (d >= static_cast<int32_t>(kWindowMost)) break;
            if (!f.sacked && sack[static_cast<std::size_t>(d) / 64] >> (d % 64) & 1) {
                f.sacked = true, delivered += f.data.size() + 32, newest_had = std::max(newest_had, f.sent);
                if (f.data.size() >= out.front().data.size()) ++answers;
            }
        }
    }
    // Bytes the receiver has said it has, in all (the pace's measure of what the line carries: Impl::pace).
    uint64_t delivered = 0;
    // Pieces acknowledged that show the way still carries what waits (Impl::pace): the oldest, or one no smaller than it
    // (small ones getting through where big ones don't say nothing for a transfer).
    uint64_t answers = 0;
    // (the latest sending of a piece the receiver has said it has: one sent before it and not had is lost, the line
    // delivering in order; sent again at once, not after the resend time: pump_reliable)
    Clock::time_point newest_had{};
    // What we have beyond the next piece expected, for the sender (acked's `sack`).
    Sack sack_bits() const {
        Sack bits{};
        for (const auto& [seq, piece] : early) {
            const int32_t d = static_cast<int32_t>(seq - rx_next) - 1;
            if (d >= 0 && d < static_cast<int32_t>(kWindowMost)) bits[static_cast<std::size_t>(d) / 64] |= uint64_t{1} << (d % 64);
        }
        return bits;
    }
    // A fragment in: the messages it completes, in order.
    std::vector<std::vector<uint8_t>> receive(uint32_t seq, uint8_t flags, std::vector<uint8_t> data) {
        std::vector<std::vector<uint8_t>> done;
        ack_due = true;
        if (static_cast<int32_t>(seq - rx_next) < 0) return done; // (seen)
        early[seq] = {flags, std::move(data)};
        for (auto it = early.find(rx_next); it != early.end(); it = early.find(rx_next)) {
            // (a quick message's pieces come between a big one's: each put together in its own buffer)
            std::vector<uint8_t>& into = it->second.first & 4 ? assembling_quick : assembling;
            if (it->second.first & 1) into.clear();
            into.insert(into.end(), it->second.second.begin(), it->second.second.end());
            if (it->second.first & 2) done.push_back(std::move(into)), into.clear();
            early.erase(it);
            ++rx_next;
        }
        return done;
    }
};

// An acknowledgement's pieces beyond the gap on the wire: how many of its words, up to its last not all clear (most
// often none: one byte), then those words.
void write_sack(Writer& w, const Reliable::Sack& sack) {
    std::size_t n = sack.size();
    while (n > 0 && sack[n - 1] == 0) --n;
    w.u8(static_cast<uint8_t>(n));
    for (std::size_t i = 0; i < n; ++i) w.u64(sack[i]);
}
Reliable::Sack read_sack(Reader& r) {
    Reliable::Sack sack{};
    const uint8_t n = r.u8();
    if (n > sack.size()) {
        r.skip(r.left() + 1); // (not ours: the reader failed)
        return sack;
    }
    for (std::size_t i = 0; i < n; ++i) sack[i] = r.u64();
    return sack;
}

struct Stream {
    bool known = false;
    uint64_t first = 0;
    std::vector<InputBytes> frames;
    uint64_t next() const { return known ? first + frames.size() : 0; }
};

// A country as the lobby says it (Cloudflare's two letters), lower case; anything else none.
std::string two_letters(const std::string& country) {
    if (country.size() != 2 || !std::isalpha(static_cast<unsigned char>(country[0])) || !std::isalpha(static_cast<unsigned char>(country[1])))
        return {};
    return {static_cast<char>(std::tolower(static_cast<unsigned char>(country[0]))),
            static_cast<char>(std::tolower(static_cast<unsigned char>(country[1])))};
}

// An address on a network of its own, not the internet (RFC 1918's 10/8, 172.16/12, 192.168/16, link-local
// 169.254/16, this PC's 127/8): a player there is on the same network (a LAN, a hotspot) or this machine.
bool private_address(uint32_t ip) {
    const uint32_t a = ip >> 24, b = (ip >> 16) & 0xFF;
    return a == 10 || a == 127 || (a == 172 && b >= 16 && b < 32) || (a == 192 && b == 168) || (a == 169 && b == 254);
}

} // namespace

struct Session::Impl {
    Session& owner;
    Callbacks cb;
    uint64_t build;
    FineTimer fine_timer; // (the thread's 1 ms waits 1 ms: inputs resent and paced sends on time)
    UdpSocket socket;
    std::thread thread;
    std::atomic<bool> stop{false};
    mutable std::mutex lock;
    Clock::time_point epoch = Clock::now();

    bool is_host = false;
    // The room's host: seat 0 until it leaves a game in progress, then the
    // lowest seat still connected (every machine works it out alike: host
    // migration). Only its welcome, roster and start are taken.
    uint8_t host_seat = 0;
    bool room_closed = false; // (a joiner: the host left before the game started)
    bool removed = false;     // (a joiner: the host removed it from the room before the start: room_closed too)
    // (the host: players it removed before the start, by player id and place: a join again refused, late datagrams not
    // taken)
    std::deque<std::pair<uint64_t, Address>> removed_players;
    bool was_removed(uint64_t player, const Address& a) const {
        return std::any_of(removed_players.begin(), removed_players.end(),
                           [&](const auto& e) { return (player && e.first == player) || e.second.same_place(a); });
    }
    uint64_t session = 0;
    std::string game_name, my_name;
    std::string my_country; // (the lobby's two letters for this player, Session::set_country; "" none)
    Session::Status my_status;            // (set_status: sent as it changes and every kStatusEvery)
    Clock::time_point status_sent{};
    static constexpr auto kStatusEvery = std::chrono::seconds(2);
    void send_status() {
        Writer w;
        w.u8(kStatus), w.u8(static_cast<uint8_t>(my_status.platform)), w.u8(static_cast<uint8_t>(my_status.boards)),
            w.u8(static_cast<uint8_t>(my_status.net)), w.u16(static_cast<uint16_t>(my_status.delay)), w.u8(my_status.auto_delay ? 1 : 0);
        w.u8(static_cast<uint8_t>(my_status.catch_up + 1)); // (0: not catching up)
        w.u8(my_status.watching ? 1 : 0);
        w.u8(static_cast<uint8_t>(my_status.room + 1)), w.u8(static_cast<uint8_t>(my_status.floor)), w.u8(kMaxSeats); // (the room timing plan's: our room, floor and round trips)
        for (uint8_t s = 0; s < kMaxSeats; ++s)
            w.u16(static_cast<uint16_t>(s == my_seat ? 0 : peers[s].present && peers[s].rtt >= 0 ? std::min(peers[s].rtt, 30000) : -1));
        w.u8(kMaxSeats); // (and each seat's jitter here, measured)
        for (uint8_t s = 0; s < kMaxSeats; ++s) w.u16(static_cast<uint16_t>(my_status.jitter[s]));
        uint8_t relayed = 0; // (and the seats reached through a relay, ours or theirs: there we look like any address on the internet)
        for (uint8_t s = 0; s < kMaxSeats; ++s)
            if (s != my_seat && peers[s].present && peers[s].reached && by_relay(peers[s], peers[s].address)) relayed = static_cast<uint8_t>(relayed | 1u << s);
        w.u8(relayed);
        if (turn && turn->relayed()) w.u32(turn->relayed()->ip), w.u16(turn->relayed()->port); // (it may have come after we joined)
        send_all(w.out);
        status_sent = Clock::now();
    }
    std::vector<uint8_t> my_eeprom, my_backup; // this player's cabinet (Session::set_cabinet)
    uint8_t seats = 0, my_seat = kNoSeat;
    bool started = false, leaving = false, joining = false;
    Address host_address;
    std::vector<Address> host_candidates; // (a joiner: every address the host may be at)
    // Internet play: our router's address (STUN), the relay (TURN), routers to open
    std::optional<Address> stun_server, public_address;
    std::array<uint8_t, 12> stun_id{};
    Clock::time_point stun_sent{};
    int stun_tries = 0;
    std::optional<TurnClient> turn;
    struct Punch {
        std::vector<Address> to;
        Clock::time_point until;
    };
    std::vector<Punch> punches;
    // (the host: a joiner's country as the lobby said it, by the addresses it said the joiner is at)
    struct CountrySaid {
        std::vector<Address> at;
        std::string country;
        Clock::time_point until;
    };
    std::vector<CountrySaid> countries_said;
    Clock::time_point last_punch{};
    Clock::time_point last_join{}, last_beacon{};
    // Joining or watching, not let in yet: since when, how many times asked, and where the host's punches came from (it
    // opens its router to us as the lobby tells it of us). They may be the only way back: a strict router uses another
    // port for each address it sends to, so the lobby's address of it leads nowhere (issue 52: every punch came, through
    // our relay, and nothing was sent back that way).
    static constexpr std::chrono::milliseconds kAskRelayAfter{2000}; // (a straight answer first: a spectator stays on the way that let it in)
    Clock::time_point join_since{};
    uint64_t join_asked = 0, join_asked_relay = 0, knocks = 0, knocks_relay = 0;
    std::vector<Address> knocked;
    bool waiting_to_join() const { return joining && !is_host && !leaving && my_seat == kNoSeat && my_watch == kNoSeat; }
    void on_knock(const Address& from) {
        ++(from.relayed ? knocks_relay : knocks);
        if (knocked.size() < 8 && std::find(knocked.begin(), knocked.end(), from) == knocked.end()) {
            knocked.push_back(from);
            if (!from.relayed) last_join = Clock::time_point{}; // (asked there at once)
        }
    }
    void ask_to_join(Clock::time_point now) {
        if (join_since == Clock::time_point{}) join_since = now;
        last_join = now, ++join_asked; // (to every address the host may be at: the first to answer is where it is)
        Writer w = header(kJoin, session, kNoSeat);
        w.u64(build), w.u64(player_id()), w.str(my_name);
        put_addresses(w, my_candidates());
        w.u8(watch_mode ? 1 : 0);
        std::vector<Address> asked;
        const auto ask = [&](const Address& a) {
            if (std::find(asked.begin(), asked.end(), a) != asked.end()) return;
            asked.push_back(a), send(a, w);
        };
        ask(host_address);
        for (const Address& a : host_candidates) ask(a);
        for (const Address& a : knocked)
            if (!a.relayed) ask(a);
        if (now - join_since < kAskRelayAfter || !turn || !turn->relayed()) return;
        ++join_asked_relay;
        for (const Address& a : knocked)
            if (a.relayed) ask(a);
        for (const Address& a : host_candidates)
            if (!private_address(a.ip)) ask(Address{a.ip, a.port, true});
    }
    // Which ways were tried, for the log (no addresses): "asked 38 times straight, 33 through our relay; ..."
    std::string join_text() const {
        return "asked " + std::to_string(join_asked) + " times straight, " + std::to_string(join_asked_relay) + " through our relay" +
               (turn ? turn->relayed() ? "" : " (it gave us no address)" : " (none)") + "; the host's own packets here: " +
               std::to_string(knocks) + " straight, " + std::to_string(knocks_relay) + " through our relay";
    }
    std::vector<Address> beacon_targets; // (the host: every network's broadcast address)
    Announcing announcing;
    bool in_beacon = false;
    Clock::time_point targets_asked{};

    // A rate for bulk sending (Impl::cap_take): bytes a second, and the bytes allowed now.
    struct Cap {
        double rate = 256e3, tokens = 0; // bytes a second; bytes allowed now
        double start = 0; // (its rate when idle: a transfer after a quiet spell starts there)
        bool held = false; // (something waited for it this turn: the line filled by us, not by others)
        double depth = 0.1; // (seconds of its rate let go at once: a player's paced channel 3 ms, docs/sending.md)
        Clock::time_point at{}, paused_until{}, changed{};
    };

    struct Peer {
        bool present = false;   // a player in this seat (not me)
        bool connected = false; // heard from, not dropped
        bool dropped = false;
        Address address;
        std::string name, country;
        uint64_t player = 0;
        bool cabinet = false; // (the host: its cabinet in, as it was)
        std::vector<uint8_t> eeprom, backup;
        Clock::time_point heard{};
        Reliable rel;
        std::array<uint64_t, kMaxSeats> acks{}; // the next frame of each seat they need
        Clock::time_point inputs_sent{};
        bool inputs_due = false;
        uint32_t their_time = 0; // their last send time, and when it came (round trips)
        Clock::time_point their_time_at{};
        int rtt = -1;
        std::vector<Address> candidates; // where it may be reached (tried until it answers)
        Address relay_at;                // (its relay's address as it last said: kStatus; one of them)
        bool relay_known = false;        // (its first status in: with none in it, it has no relay)
        bool reached = false;
        Clock::time_point direct_heard{}; // (last heard not through our relay)
        bool wants_state = false;         // (the host: it waits for every board's state)
        // (and asked for it running already (kWantState: out of step, or a joiner watching fallen far behind): sent whole,
        // never in chunks from several players, which only a joiner not yet started takes (kSharePlan): such a state
        // never came, 2026-11-25)
        bool state_whole = false;
        Session::Status status;           // (as it last said: kStatus)
        OneWay way;                       // (one-way timing: net/pace.hpp)
        LinePace line;                    // (its reliable channel's pace, kept in step with the line: pace)
        bool line_set = false;
        int rtt_floor = -1;               // (its least round trip so far: Cap's guard)
        // Its reliable channel paced (a joiner's every-board state: MBs a relay or a slow line drops in a burst):
        // the rate grows a quarter each second nothing was sent again, halves when pieces had to be.
        Cap pace;
        uint64_t answers_seen = 0;   // (its channel's Reliable::answers at the pace's last turn)
        Clock::time_point stuck_at{}; // (its pace stuck since: LinePace::stuck)
        bool stuck_told = false;      // (and the player told so)
        // Its route lost, others tested (routes(), docs/sending.md "A way gone dead, another tried"): nothing heard, or
        // nothing acknowledged, for kLostAfter; a round of tests to each of its addresses (and through our relay); the
        // first round's answers chose another route, pinned there (what comes from elsewhere doesn't move it back).
        bool lost = false;
        Clock::time_point probed{};      // (the last round sent)
        uint32_t probe_round = 0;
        std::vector<Address> probe_to;   // (that round's routes, by index)
        std::vector<bool> probe_ok;      // (and which answered)
        bool pinned = false;
        Clock::time_point switched{};    // (when it last moved to another route)
        Address failed{};                // (the route it left: not tested again until failed_until)
        Clock::time_point failed_until{};
        Clock::time_point direct_tried{}; // (on our relay: its direct routes tested now and then)
        Address heard_from{};            // (where it last sent from, not through our relay: a router may have moved it)
        Clock::time_point echo_at{};     // (when a datagram of ours it had last came back in one of its: our way to it alive)
        uint64_t delivered_seen = 0; // (its channel's Reliable::delivered at the pace's last turn)
        unsigned resent = 0, sent = 0; // (pieces this second)
        // (the host: every board's state on its way to it, its pieces' sequence numbers [state_first, state_end))
        uint32_t state_first = 0, state_end = 0;
        bool state_going = false;
        // (the newest of its board requests taken (kWantBoard): each comes reliably and as datagrams, send_urgent; a
        // copy, or one of an older frame, ignored)
        uint64_t board_wanted_last = ~0ull;
    };
    std::array<Peer, kMaxSeats> peers;
    std::array<Stream, kMaxSeats> streams;

    // ---- Spectators ----
    // The host: each spectator (none of a seat's: never waited for, never counted by the players).
    struct Watcher {
        bool present = false;
        Address address;
        std::vector<Address> candidates;
        bool reached = true;
        std::string name, country;
        uint64_t player = 0;
        Clock::time_point heard{}, inputs_sent{}, info_sent{};
        Reliable rel;
        std::array<uint64_t, kMaxSeats> acks{}; // (the next frame of each seat it needs)
        bool wants_state = false;               // (no inputs until its state has gone: they start after it)
        bool wants_backups = false;             // (it runs one board: every player's backups to it, kWatchMode)
        uint32_t their_time = 0;
        Clock::time_point their_time_at{};
        Cap own;                          // (its channel's own pace, as a player's: pace_spectator)
        OneWay way;
        unsigned sent = 0, resent = 0;    // (pieces sent, and sent again, this second)
        // (its round trip, ms (-1 not yet), from our time it sends back with its acknowledgements, as a player's: pieces
        // sent again only after twice it, so a full line's queue isn't filled with copies, issue #9)
        int rtt = -1;
        bool state_going = false;         // (every board's state on its way: its end's piece, when it began, its size)
        uint32_t state_end = 0;
        Clock::time_point state_from{};
        std::size_t state_bytes = 0;
    };
    std::array<Watcher, kMaxWatchers> watchers;
    // A player (not the host): its channel to each spectator on one board, for its own board's backups (the host
    // sends them on its Watcher channel). Taken from the host's kWatchers list.
    struct Bulk {
        bool present = false;
        uint64_t player = 0;
        Address address;
        std::vector<Address> candidates;
        bool reached = false;
        Clock::time_point heard{};
        Reliable rel;
        Cap own;                          // (as a Watcher's)
        OneWay way;
        unsigned sent = 0, resent = 0;
    };
    std::array<Bulk, kMaxWatchers> bulk;
    bool watch_one_board = false; // (a spectator: it runs one board, Session::set_watch_one_board)
    uint8_t stage = 0, area = 0; // (the game's stage and area for the list: Session::set_stage, GameInfo::stage)
    uint8_t difficulty = 0;      // (the room's difficulty + 1: Session::set_difficulty)
    Clock::time_point watch_punched{};
    std::size_t watchers_told = 0;    // (the count the players were last told)
    Clock::time_point watchers_sent{};
    std::size_t watching_count = 0;   // (a player or a spectator: as the host says)
    // A spectator: its number (kNoSeat: not one, or not let in yet), the frames run so far (each frame's inputs
    // given out once every seat's are in kWatchLag beyond it), and every seat as the host sees it.
    bool watch_mode = false;
    uint8_t my_watch = kNoSeat;
    std::optional<uint64_t> watch_next;
    std::array<Session::SeatView, kMaxSeats> watch_view{};
    Clock::time_point watch_acked{};
    uint8_t me() const { return my_watch != kNoSeat ? static_cast<uint8_t>(kWatcherBase + my_watch) : my_seat; }
    StartInfo start_info;

    // A cabinet no player has (never taken, or its player dropped): from
    // frame `from` its inputs are none, made by the authority (the lowest
    // seat still connected) as it makes its own, and sent as anyone's, so
    // every machine has the same; up to `until`, where a player taking it
    // carries on.
    struct Seat {
        bool open = false;
        uint64_t from = 0;
        std::optional<uint64_t> until;
        // (a player vanished: its last input held for its first kDropHeld frames, as every machine's guess had it, then
        // none (fill_open; InputTable::hold_from's last_frames the same). A parting player's end was told ahead: none at once)
        bool hold_last = false;
    };
    std::array<Seat, kMaxSeats> cabinets;
    // A game joined in progress (or a machine put back in step): its start
    // (and then every board's state) from the host; our cabinet ours from
    // `mine_from`, our inputs before then kept until they can go out.
    uint64_t send_hold = 0; // (tests: our inputs sent this many frames' time late, Session::hold_inputs)
    std::vector<Clock::time_point> set_at; // (then: when each of our frames was set, from our stream's first)
    uint64_t send_failures = 0, datagrams_in = 0; // (told with a peer not answering)
    std::map<int, uint64_t> send_errors;          // (the failed sends' system error codes, counted)
    bool late = false, want_state = false;
    // (one board a PC: the boards' states we expect, by seat and frame: asked for (want_board), or a player's parting
    // frame; any other kBoard is refused: roadmap, safe loading)
    std::set<std::pair<uint8_t, uint64_t>> boards_expected;
    void expect_board(uint8_t seat, uint64_t frame) {
        boards_expected.insert({seat, frame});
        while (boards_expected.size() > 256) boards_expected.erase(boards_expected.begin()); // (asked and never come)
    }
    uint32_t state_size = 0; // (a joiner: the coming kState's size, from kStateSize: its progress)
    // A joiner's state in chunks from several players (item 4, 2026-11-24; kShare*). The plan's chunks: each one's place,
    // reference, hash, packed size and sender.
    struct PlanChunk {
        uint32_t offset = 0, size = 0;
        int32_t ref = -1;
        uint64_t hash = 0;
        uint32_t packed = 0;
        uint8_t owner = 0;
    };
    // The host's, and a helper's: its own chunks of that frame's state, and the plan (helpers: once it has come).
    struct ShareOut {
        uint64_t frame = 0;
        std::vector<Session::ShareChunk> mine;
        std::vector<PlanChunk> plan;
        std::vector<uint8_t> joiners; // (the seats the plan is for)
        bool planned = false, sent = false;
    } share_out;
    uint64_t share_at = 0, share_asked = 0; // (a helper: asked to take every board's state at this frame; taken: take_share_capture)
    uint64_t share_host_frame = 0;            // (the host: the frame its helpers take, its own state of it to share)
    std::vector<uint8_t> share_helpers;       // (the host: those asked)
    // The joiner's: the plan, and what has come of it (a chunk against another waiting for that one).
    struct ShareIn {
        bool on = false;
        uint64_t frame = 0;
        uint32_t raw_size = 0;
        std::vector<PlanChunk> plan;
        std::vector<uint8_t> raw;
        std::vector<bool> have;
        std::map<uint32_t, std::vector<uint8_t>> waiting; // (by chunk: packed, its reference not here yet)
        std::vector<bool> asked_host; // (by chunk: asked of the host)
        std::map<uint8_t, Clock::time_point> heard; // (by sender: its last chunk, or the plan)
        std::map<uint8_t, std::size_t> from_kb;     // (by sender: bytes come, for the log)
        Clock::time_point planned{};
        std::size_t got = 0, bytes = 0, total = 0;
        Clock::time_point progress{}, asked{};
        uint8_t from = 0; // (the host that sent the plan)
    } share_in;
    Clock::time_point watch_since{}, watch_told{}; // (a spectator: let in then; the wait for the game last logged then)
    std::optional<StartInfo> late_start;
    std::optional<uint64_t> mine_from;
    // Stepping aside (Session::step_aside): our own inputs to this frame, then a joiner of our seat (become_joiner)
    std::optional<uint64_t> aside_after;
    bool stepped = false; // (stepped aside, until our cabinet is ours again)
    // Our parting (Session::announce_parting): our inputs end at that frame, the others' none from the next at once (cb.parting).
    // Sent past it (an input delay's frames), every machine waited for them until our goodbye came, after our board's
    // state had gone to each: 1.5 s, net-cases g21o, 2026-11-28
    std::optional<uint64_t> parting_at;
    // (and each seat whose parting came (or ours): not the authority any more, the next seat fills the empty cabinets from
    // now, not after its goodbye; their inputs are none whoever fills them. Waited for, a joiner's empty cabinet stood 1.4 s
    // as the host left, net-cases g21o, 2026-11-28)
    std::array<bool, kMaxSeats> parting_seen{};
    std::array<bool, kMaxSeats> parting_end{}; // (and its inputs said to end there: kParting's, none held at its drop)
    std::optional<Session::Plan> plan_now; // (the room timing plan in use: kPlan)
    uint32_t plan_sent = 0;               // (the last plan number this machine sent, as the authority)
    uint8_t plan_from = kNoSeat;          // (whose plan_now is)
    std::string plan_text(const Session::Plan& p) const {
        std::string s;
        for (uint8_t k = 0; k < seats && k < kMaxSeats; ++k)
            s += (k ? ", " : "") + std::string("seat ") + std::to_string(k + 1) + " delay " + std::to_string(p.delay[k]) + " ahead " +
                 std::to_string(p.offset[k]);
        return s;
    }
    // A game joined in progress: the frame of the host's state, once it has come. Every seat's inputs are kept from
    // there, none before (issue 22, 2026-11-13: a joiner's streams began unknown, so it asked from frame 0 and every
    // player sent its whole game since frame 1, ~64 frames a round trip, before the frames after the state could
    // come: a joiner 29 minutes in waited ~22 s, took its cabinet stuck, and the room stood still 16 s). Until then
    // it asks for none (kNothingYet).
    std::optional<uint64_t> history_from;
    static constexpr uint64_t kNothingYet = UINT64_MAX; // (an ack: nothing of that seat wanted yet; a sender's
                                                         // from = max(ack, first) is then past all it has)
    bool history_waits() const { return late && !watch_mode && !history_from; }
    // Our cabinet asked for (kTake), until it's handed over (kTaken): asked
    // again of whoever is the authority then, now and then and whenever the
    // authority changes, since an authority that has left, or that a
    // machine only took for one a moment, never answers.
    bool take_wanted = false;
    uint64_t take_at = 0; // (the frame asked for with it: 0, the authority's choice)
    uint64_t take_frame = 0; // (and the frame we were at then, at take_rate frames a second: the authority's own sum)
    double take_rate = 0;
    // (our seat's frame asked to be moved later (kPostpone): our own inputs from the frame given held back until the
    // answer, so that frame's inputs never come from us and from the authority both)
    bool postpone_pending = false;
    bool take_cancelled = false; // (our seat's take cancelled (kRetaken to 0): Session::take_cancelled, once)
    Clock::time_point take_measured{};
    uint8_t take_asked = kNoSeat;
    Clock::time_point take_sent{};
    struct TakenLate { uint8_t seat; uint64_t frame; Clock::time_point due; }; // (SPIKEOUT_TEST_TAKEN_LATE_MS)
    std::vector<TakenLate> taken_late;
    std::optional<uint64_t> state_at; // (the frame of the last state we ran on from: hashes before it not compared)
    std::map<uint64_t, InputBytes> pending_local;
    std::array<bool, kMaxSeats> quiet_told{}; // (Callbacks::quiet: as last told, each seat)

    struct Drop {
        bool suspected = false;
        uint8_t asked_by = kNoSeat;
        std::map<uint8_t, uint64_t> answers;
        std::set<uint8_t> asked; // (asked how far they have its inputs: a player joined since asked at once)
        bool announced = false;
        Clock::time_point said{}; // (what it waits for, last logged)
        Clock::time_point since{}; // (suspected first: the drop's time, logged)
    };
    std::array<Drop, kMaxSeats> drops;
    // A seat whose player went (Session::seats): their name and country, and whether they said goodbye.
    std::array<std::string, kMaxSeats> gone_name, gone_country;
    // (a seat's player dropped: where it sent from, and until when what still comes from there is ignored. Its goodbye
    // goes as several datagrams; one coming after a new player took the seat was that player's goodbye here: the joiner
    // dropped by the room's new host 0.2 s after its welcome, never sent to again, net-cases g21e, 2026-11-28)
    std::array<std::vector<Address>, kMaxSeats> gone_from;
    std::array<Clock::time_point, kMaxSeats> gone_until{};
    std::array<bool, kMaxSeats> said_bye{};
    // Everyone lost at once with no goodbye (Session::held): when each seat was dropped for its silence; the host's name,
    // whether others went with it.
    std::array<Clock::time_point, kMaxSeats> lost_at{};
    bool hold_alone = false; // (Session::hold_when_alone)
    std::optional<Session::Lost> lost_all;
    std::string refused; // (Session::refused)
    std::map<uint64_t, uint64_t> my_hashes;
    std::map<std::pair<uint64_t, uint8_t>, uint64_t> their_hashes;

    Impl(Session& s, Callbacks c, uint64_t b) : owner(s), cb(std::move(c)), build(b) { set_line(test_line); }
    Session::SeatView view(uint8_t s) const; // (a seat for the overlay, as this machine sees it)

    uint32_t now_us() const {
        return static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - epoch).count());
    }
    // Every input and reliable datagram: our clock, and the newest of theirs we had with when it came (net/pace.hpp's
    // one-way delay; protocol 14).
    uint32_t write_way(Writer& w, const OneWay& o) const {
        const uint32_t stamp = now_us();
        w.u32(stamp), w.u32(o.their_stamp), w.u32(o.their_arrival), w.u8(o.have ? 1 : 0);
        return stamp;
    }
    // (theirs: kept; ours they sent back: a sample, once each)
    // (ours sent back: our clock in it, and theirs when it came)
    std::optional<std::pair<uint32_t, uint32_t>> read_way(Reader& r, OneWay& o) const {
        const uint32_t stamp = r.u32(), echo = r.u32(), arrival = r.u32();
        const bool has = r.u8() != 0;
        if (!r.ok()) return std::nullopt;
        if (!o.have || static_cast<int32_t>(stamp - o.their_stamp) > 0) o.their_stamp = stamp, o.their_arrival = now_us(), o.have = true;
        if (!has || (o.echoed && echo == o.last_echo)) return std::nullopt;
        o.last_echo = echo, o.echoed = true;
        return std::pair{echo, arrival};
    }
    uint32_t now_ms() const {
        return static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - epoch).count());
    }
    void log(const std::string& s) {
        events::add(events::Kind::note, 0xFF, 0xFF, 0, 0, s); // (the timeline of a problem report: net/event_log.hpp)
        if (cb.log) cb.log(s);
    }
    void detail(const std::string& s) { // (Callbacks::detail)
        events::add(events::Kind::note, 0xFF, 0xFF, 0, 0, s);
        if (cb.detail) cb.detail(s);
        else if (cb.log) cb.log(s);
    }

    // ---- Sending ----

    void send(const Address& to, const Writer& w) { send_raw(to, w.out); }
    // Tests: a simulated line on this machine's side (src/net/test_line.hpp: SPIKEOUT_TEST_LINE, and the older
    // SPIKEOUT_TEST_LINK, _LATENCY, _LATENCY_IN, _JITTER; or Session::set_test_line): what's sent held until it would
    // come out of the line's far end (or dropped), what comes in held until it would come through the download.
    TestLine test_line = TestLine::from_env();
    LineSim line_up, line_down;
    // (the environment's cuts counted from this program's first session: a player cut off and going back to the room is
    // another session of the same program, for which the line was cut once)
    static Clock::time_point first_session() {
        static const Clock::time_point first = Clock::now();
        return first;
    }
    Clock::time_point cuts_from = first_session();
    void set_line(const TestLine& l) {
        test_line = l;
        line_up = LineSim(LineSim::up(l), epoch, 12345), line_down = LineSim(LineSim::down(l), epoch, 54321);
    }
    // (the way to this address simulated dead now: TestLine::cuts, mtu)
    bool cut_off(const Address& to, std::size_t bytes, Clock::time_point now) const {
        if (!to.relayed && std::find(test_line.shut.begin(), test_line.shut.end(), to.port) != test_line.shut.end()) return true;
        if (test_line.cuts.empty() && test_line.mtu <= 0) return false;
        const double t = std::chrono::duration<double>(now - cuts_from).count();
        if (test_line.mtu > 0 && t >= test_line.mtu_from && static_cast<double>(bytes) > test_line.mtu) return true;
        for (const TestLine::Cut& c : test_line.cuts) {
            if (t < c.from || t >= c.to) continue;
            if (c.seat < 0) return true;
            if (c.seat >= int{kMaxSeats} || !peers[static_cast<std::size_t>(c.seat)].present) continue;
            const Peer& p = peers[static_cast<std::size_t>(c.seat)];
            if (c.route) { // (only the route it was on as the cut began, its others as before: routes())
                if (!c.caught) c.caught = true, c.at_ip = p.address.ip, c.at_port = p.address.port, c.at_relayed = p.address.relayed;
                if (to.ip == c.at_ip && to.port == c.at_port && to.relayed == c.at_relayed) return true;
                continue;
            }
            // (the seat: every address it may be at, through our relay too)
            if (p.address.same_place(to) || std::any_of(p.candidates.begin(), p.candidates.end(), [&](const Address& a) { return a.same_place(to); }))
                return true;
        }
        return false;
    }
    struct Held {
        Clock::time_point due;
        Address to;
        std::vector<uint8_t> data;
    };
    std::deque<Session::VoiceDatagram> voice_in; // (team voice come, for take_voice)
    std::deque<Held> held_out;
    struct HeldIn { // (what came, held until the download would have delivered it)
        Clock::time_point due;
        UdpSocket::Datagram d;
    };
    std::deque<HeldIn> held_in;
    void send_held(Clock::time_point now) {
        while (!held_out.empty() && held_out.front().due <= now) {
            Held h = std::move(held_out.front());
            held_out.pop_front();
            send_now(h.to, h.data);
        }
    }
    std::array<uint64_t, 256> sent_bytes{}; // (SPIKEOUT_NET_DEBUG: bytes sent by datagram type, every 5 s)
    Clock::time_point sent_shown{};
    void send_raw(const Address& to, std::span<const uint8_t> data) {
        const auto now = Clock::now();
        traffic::sent.fetch_add(data.size() + 28, std::memory_order_relaxed);
        static const bool debug = std::getenv("SPIKEOUT_NET_DEBUG") != nullptr;
        if (debug) {
            sent_bytes[data.size() > 3 ? data[3] : 255] += data.size() + 28;
            if (now - sent_shown > std::chrono::seconds(5)) {
                std::string line;
                for (std::size_t t = 0; t < sent_bytes.size(); ++t)
                    if (sent_bytes[t]) line += " type " + std::to_string(t) + ": " + std::to_string(sent_bytes[t] / 5120) + " KB/s;";
                line += " inputs known:";
                for (uint8_t s = 0; s < seats && s < kMaxSeats; ++s) line += " " + std::to_string(streams[s].next());
                line += ";";
                if (late) // (a cabinet joined in progress: ours from, and our inputs held back)
                    line += " ours from " + (mine_from ? std::to_string(*mine_from) : std::string("?")) + ", " +
                            std::to_string(pending_local.size()) + " held" +
                            (pending_local.empty() ? std::string() : " (" + std::to_string(pending_local.begin()->first) + "-" +
                                                                         std::to_string(pending_local.rbegin()->first) + ")") + ";";
                for (uint8_t s = 0; s < kMaxSeats; ++s)
                    if (peers[s].present)
                        line += " seat " + std::to_string(s + 1) + ": " + std::to_string(peers[s].rel.out.size()) + " pieces queued, pace " +
                                std::to_string(static_cast<int>(peers[s].pace.rate / 1024)) + " KB/s, rtt " + std::to_string(peers[s].rtt) +
                                (peers[s].rel.out.empty() ? std::string() : ", front " + std::to_string(peers[s].rel.out.front().seq) + " type " +
                                 std::to_string(peers[s].rel.out.front().data.empty() ? -1 : peers[s].rel.out.front().data[0])) + ";";
                line += " uplink " + std::to_string(static_cast<int>(uplink.rate / 1024)) + " KB/s;";
                if (is_host && watcher_count()) { // (spectators: their shared cap, and what waits for each)
                    line += " spectators' cap " + std::to_string(static_cast<int>(spectator_cap.rate / 1024)) + " KB/s:";
                    for (const Watcher& v : watchers)
                        if (v.present)
                            line += " " + v.name + " " + std::to_string(v.rel.out.size()) + " pieces queued, pace " +
                                    std::to_string(static_cast<int>(v.own.rate / 1024)) + " KB/s, rtt " +
                                    std::to_string(v.rtt) + " ms";
                    line += ";";
                }
                if (sent_shown != Clock::time_point{}) std::fprintf(stderr, "sent:%s\n", line.c_str());
                sent_bytes.fill(0), sent_shown = now;
            }
        }
        // (tests: SPIKEOUT_TEST_SILENT=SECONDS,MS: nothing sent for MS ms from that many seconds after the session
        // opened, then as before: a machine stalled or its network gone a moment, back; the others' game goes on)
        static const std::pair<double, double> silent = [] {
            double from = 0, ms = 0;
            if (const char* v = std::getenv("SPIKEOUT_TEST_SILENT")) std::sscanf(v, "%lf,%lf", &from, &ms);
            return std::pair{from, ms};
        }();
        if (silent.second > 0) {
            const double t = std::chrono::duration<double>(now - epoch).count();
            if (t >= silent.first && t < silent.first + silent.second / 1000) return;
        }
        if (cut_off(to, data.size(), now)) return; // (tests: that way dead, TestLine::cuts)
        if (line_up.any()) { // (tests: the simulated upload and way, src/net/test_line.hpp)
            const auto due = line_up.pass(data.size(), now);
            if (!due) return; // (dropped by the full queue, or lost)
            if (*due > now) {
                held_out.push_back({*due, to, std::vector<uint8_t>(data.begin(), data.end())});
                return;
            }
        }
        send_now(to, data);
    }
    void send_now(const Address& to, std::span<const uint8_t> data) {
        // (tests: SPIKEOUT_TEST_RELAY_ONLY: the game's datagrams out through our relay too, as in comes only through it:
        // a router letting nothing through between the players, every exchange relay to relay; else a direct send to
        // the other's relay had its answer, straight back from that relay, refused here)
        static const bool relay_only = std::getenv("SPIKEOUT_TEST_RELAY_ONLY") != nullptr;
        const bool through_relay = to.relayed || (relay_only && !stun::is_stun(data) && turn && turn->relayed());
        if (through_relay && turn) turn->send_to(Address{to.ip, to.port}, data, turn_send());
        else {
            const bool sent = socket.send_to(to, data);
            note_send(to, sent);
            if (in_beacon) announcing.sent(to, sent && !UdpSocket::test_no_broadcast());
        }
    }
    void note_send(const Address& to, bool sent) {
        if (!sent) {
            ++send_failures;
            // (each error code said the first time, with the kind of address (no address itself), and counted: issue
            // 23's "57 sends failed" said nothing of why)
            const int code = socket.last_send_error();
            if (send_errors[code]++ == 0)
                detail("a send failed: system error " + std::to_string(code) + " (to " +
                       (to.ip == 0xFFFFFFFFu       ? "everyone on this network"
                        : private_address(to.ip) ? "an address on this network"
                                                 : "an internet address") + ")");
        }
    }
    std::string send_errors_text() const { // ("error N xM, ...": the failed sends' codes)
        std::string out;
        for (const auto& [code, n] : send_errors) out += (out.empty() ? "" : ", ") + std::to_string(code) + " x" + std::to_string(n);
        return out;
    }
    TurnClient::Send turn_send() {
        return [this](const Address& a, std::span<const uint8_t> d) { socket.send_to(a, d); };
    }
    // To a peer: where it answered from, or (not yet) everywhere it may be.
    template <class P> void send_peer(const P& p, const Writer& w) {
        if (p.reached) return send(p.address, w);
        send(p.address, w);
        for (const Address& a : p.candidates)
            if (!a.same_place(p.address)) send(a, w);
    }
    void permit(const Address& a) {
        if (turn) turn->permit(a.ip);
    }

    void send_reliable(uint8_t seat, const std::vector<uint8_t>& message) {
        static const bool debug = std::getenv("SPIKEOUT_NET_DEBUG") != nullptr;
        if (debug && message.size() > 8000)
            std::fprintf(stderr, "reliable to seat %u: message %u, %zu bytes\n", seat + 1, message.empty() ? 0u : message[0], message.size());
        // (each in the timeline too, as those come: this machine's own side of the session's exchanges)
        if (!message.empty()) events::add(events::Kind::sent, seat, 0xFF, message[0], message.size(), events::hex(message.data(), message.size()));
        // (the quick lane: these kinds overtake a big transfer's unsent rest; every other keeps its place. Audited kind by
        // kind, 2026-12-05: none refers to what was queued before it; kTaken, kRetaken, kIdle (may name a state just
        // sent) and kBye (after a leaving player's board) stay in order)
        Peer& p = peers[seat];
        const uint8_t kind = message.empty() ? 0 : message[0];
        const bool quick = !old_pace() && message.size() <= kFragment &&
                           (kind == kHash || kind == kStatus || kind == kPlan || kind == kTake || kind == kPostpone || kind == kWantBoard ||
                            kind == kWantBackup || kind == kWantState || kind == kParting || kind == kAside);
        if (!quick) return p.rel.queue(message);
        const auto [at, count] = p.rel.queue_ahead(message);
        if (count && p.state_going) {
            if (static_cast<int32_t>(p.state_first - at) >= 0) p.state_first += count;
            if (static_cast<int32_t>(p.state_end - at) > 0) p.state_end += count;
        }
    }
    void send_all(const std::vector<uint8_t>& message, uint8_t except = kNoSeat) {
        for (uint8_t s = 0; s < kMaxSeats; ++s)
            if (s != except && s != my_seat && peers[s].present && peers[s].connected) send_reliable(s, message);
    }
    // (a drop's message: reliable, and three datagrams of its own that no queued piece holds back)
    void send_urgent(uint8_t seat, const std::vector<uint8_t>& message) {
        send_reliable(seat, message);
        Writer w = header(kUrgent, session, me());
        w.bytes(message);
        for (int k = 0; k < 3; ++k) send_peer(peers[seat], w);
    }
    void send_all_urgent(const std::vector<uint8_t>& message, uint8_t except = kNoSeat) {
        for (uint8_t s = 0; s < kMaxSeats; ++s)
            if (s != except && s != my_seat && peers[s].present && peers[s].connected) send_urgent(s, message);
    }

    // Spectator traffic's speed (the owner's rules, 2026-11-04): never before the players' own, held to a rate shared by
    // every spectator this machine sends to (its uplink is one), which grows while the players' round trips stay as
    // they were and halves, pausing a second, as soon as one rises (a full uplink delays the inputs first). The same
    // for the host's channel to each spectator (its every-board state too) and a player's backups to one.
    Cap spectator_cap;
    // Every player's reliable channel together, within this machine's uplink (the same rules as each one's pace, over
    // all of them). Each paced alone, a one-board host sending a joiner its whole backup and the others theirs offered
    // its line three times what it takes: the line's queue filled and the inputs waited in it (a joiner 11.5 s for the
    // host's, a room 11.9 s for a backup, 2026-11-23, issue22.ps1 -OthersOne -JoinerOne on 2 MB/s test lines).
    Cap uplink;
    unsigned uplink_sent = 0, uplink_resent = 0; // (pieces this second, every player's)
    uint64_t uplink_delivered_seen = 0;
    // A pace's new rate when its line fills (round trips rising) or loses pieces: what the receivers said they had over the
    // last turn, a quarter less (under the line's own speed, so its queue drains within a second: the inputs wait in it), never more than it was; nothing said had:
    // half. Halved each time, a 2 MB/s line filled by a joiner's state ran at 0.76 MB/s after two rises (2026-11-24).
    static double eased(double rate, uint64_t delivered, Clock::duration over) {
        const double s = std::chrono::duration<double>(over).count();
        const double measured = s > 0 ? static_cast<double>(delivered) / s : 0.0;
        // (too little through to say what the line carries (a channel just opened, a quiet second): halved, as before)
        if (measured < rate / 4) return std::max(kPaceMin, rate / 2);
        static const double ease = [] { // (tests: SPIKEOUT_PACE_EASE=F, the share of what went through kept)
            const char* e = std::getenv("SPIKEOUT_PACE_EASE");
            return e && *e ? std::atof(e) : 0.75;
        }();
        // (never below half: a second only partly busy (a backup queued halfway through it) said little of the line, and
        // 0.75 of it cut a one-board room's channel from 628 to 140 KB/s, its shadows' backups 6 s late, the room
        // waiting, 2026-11-24)
        return std::max({kPaceMin, rate / 2, std::min(rate, ease * measured)});
    }
    void pace_uplink(Clock::time_point now) {
        Cap& c = uplink;
        if (c.changed == Clock::time_point{}) {
            bool fast = true, any = false;
            for (uint8_t s = 0; s < seats && s < kMaxSeats; ++s)
                if (s != my_seat && peers[s].present) any = true, fast = fast && fast_line(peers[s].address);
            if (!any) return;
            c.rate = c.start = fast ? kPaceMax : kPaceStart * 2, c.changed = now;
        }
        if (now - c.changed < std::chrono::seconds(1)) return;
        // (rising: this machine's own uplink filling shows in every player's round trip: two at once, or the only one;
        // one far player's alone is its own path's, its pace's to answer, issue 30)
        int playing = 0, rising = 0;
        for (uint8_t s = 0; s < seats && s < kMaxSeats; ++s) {
            const Peer& o = peers[s];
            if (s == my_seat || !o.present || o.dropped || o.rtt < 0 || o.rtt_floor < 0) continue;
            ++playing;
            if (o.rtt > o.rtt_floor + 40) ++rising;
        }
        const bool filling = rising >= 2 || (playing == 1 && rising == 1);
        uint64_t delivered = 0;
        for (const Peer& o : peers) delivered += o.rel.delivered;
        const uint64_t got = delivered >= uplink_delivered_seen ? delivered - uplink_delivered_seen : 0;
        uplink_delivered_seen = delivered;
        bool queued = false;
        for (const Peer& o : peers) queued = queued || (o.present && !o.rel.out.empty());
        // (cut only when we fill the line: something waited this turn. A rise while sending little isn't ours: cut to what
        // little went through, a helper's limit sank to 48 KB/s while it sent only inputs, its share of a joiner's state
        // then at 0.2 MB/s on a 2 MB/s line, 2026-11-24. Idle: back to the start)
        const bool busy = c.held || queued;
        if (busy && (uplink_resent > std::max(4u, uplink_sent / 20) || (filling && uplink_sent >= 16))) c.rate = eased(c.rate, got, now - c.changed);
        else if (busy && uplink_sent >= 16) c.rate = std::min(kPaceMax, c.rate * 1.25);
        else if (!busy) c.rate = std::max(c.rate, c.start);
        c.changed = now, c.held = false, uplink_sent = 0, uplink_resent = 0;
    }
    static constexpr double kCapMin = 16e3, kCapMax = 4e6;
    bool cap_take(Cap& c, std::size_t bytes, Clock::time_point now) {
        if (now < c.paused_until) return false;
        if (c.at != Clock::time_point{})
            c.tokens = std::min(std::max(c.rate * c.depth, 2.0 * (kFragment + 32)), c.tokens + c.rate * std::chrono::duration<double>(now - c.at).count());
        c.at = now;
        if (c.tokens < static_cast<double>(bytes)) return false;
        c.tokens -= static_cast<double>(bytes);
        return true;
    }
    // (each turn: a player's round trip above its least so far by 40 ms: the uplink is filling)
    void guard_spectator_cap(Clock::time_point now) {
        bool rising = false;
        for (uint8_t s = 0; s < seats && s < kMaxSeats; ++s) {
            Peer& p = peers[s];
            if (s == my_seat || !p.present || p.dropped || p.rtt < 0) continue;
            p.rtt_floor = p.rtt_floor < 0 ? p.rtt : std::min(p.rtt_floor, p.rtt);
            if (p.rtt > p.rtt_floor + 40) rising = true;
            // (and as soon as our datagrams queue on the way to a player: net/pace.hpp's measure, many times a frame)
            if (!old_pace() && p.line_set && p.line.queue_ms() > LinePace::kQueueHigh) rising = true;
        }
        Cap& c = spectator_cap;
        if (rising && now - c.changed > std::chrono::seconds(1)) {
            c.rate = std::max(kCapMin, c.rate / 2), c.paused_until = now + std::chrono::seconds(1), c.changed = now, c.tokens = 0;
        } else if (!rising && now - c.changed > std::chrono::seconds(1)) {
            c.rate = std::min(kCapMax, c.rate * 1.25), c.changed = now;
        }
    }
    // The host: how many of a peer's every-board state pieces (Session::send_state) it hasn't acknowledged yet.
    static std::size_t state_left(const Peer& p) {
        if (!p.state_going || p.rel.out.empty()) return 0;
        const uint32_t front = p.rel.out.front().seq;
        if (static_cast<int32_t>(front - p.state_end) >= 0) return 0;
        const uint32_t from = static_cast<int32_t>(front - p.state_first) > 0 ? front : p.state_first;
        return p.state_end - from;
    }
    // A player's reliable channel's rate, each second: up a quarter while what's sent gets through (a busy second
    // with almost nothing sent again), halved when more had to be (a relay or a line dropping the rest), from 1 MB/s.
    static constexpr double kPaceStart = 1e6, kPaceMin = 32e3, kPaceMax = 16e6;
    // (a LAN's address: a line many times faster, its pace from far higher; not with SPIKEOUT_TEST_LINK, a slow line
    // simulated between this PC's own processes)
    bool fast_line(const Address& a) const { return !a.relayed && private_address(a.ip) && !test_line.up_any() && !test_line.down_any(); }
    // The pace kept in step with the line (docs/sending.md, net/pace.hpp): each turn, from the one-way delays and what the
    // receiver says it has; SPIKEOUT_OLD_PACE=1 (tests): the rules below, once a second, as before 2026-12-05.
    static bool old_pace() {
        static const bool old = std::getenv("SPIKEOUT_OLD_PACE") != nullptr;
        return old;
    }
    // ---- A route lost, others tested (docs/sending.md "A way gone dead, another tried", issue 52) ----
    // A player reached sends only where it answered from (send_peer), so a way gone dead stayed dead for the rest of the
    // game: nothing heard from it, or nothing it acknowledged (our way to it dead, its to us not: LinePace::stuck), for
    // kLostAfter, and a round of small tests (kProbe) goes to each of its addresses and to its public ones through our
    // relay, the game's own datagrams still going the old way meanwhile. It answers each on every way back to us (its
    // own may be the dead one). At the round's end: the route in use answered, it stays (a slow line's late answers, not
    // a dead one); else the first that did, straight before through our relay; at most once in kSwitchRest, the route
    // left not tested again for kRouteRest. On our relay, the straight ones are tested every kDirectEvery and taken
    // when one answers. Players only (a spectator's own path, the arcade link's, as before).
    // The other's relay is no straight way (by_relay): it looks like any address on the internet, and in 0.2.2 it was
    // taken for one, "straight again", kept for the rest of the game: each then sent to the other's relay, which the
    // relay bills both ways (one relay for both: one way only), the list said DIRECT and no straight way was tried
    // again. So a player's straight ways are tried only once its status has said where its relay is.
    static constexpr std::chrono::milliseconds kLostAfter{1000};  // (inside the 3 s a vanished player is let go in)
    static constexpr std::chrono::milliseconds kProbeLeast{200};  // (a round: this, or one and a half round trips)
    static constexpr std::chrono::milliseconds kProbeMost{800};
    static constexpr std::chrono::milliseconds kSwitchRest{2000};
    static constexpr std::chrono::milliseconds kRouteRest{10000};
    static constexpr std::chrono::milliseconds kDirectEvery{5000};
    // Whether this way to it goes through a relay: ours, or the address its own relay gave it.
    static bool by_relay(const Peer& p, const Address& a) { return a.relayed || (p.relay_at.ip != 0 && a.same_place(p.relay_at)); }
    static std::string route_text(const Peer& p, const Address& a) {
        return a.str() + (a.relayed ? " (through our relay)" : by_relay(p, a) ? " (its relay)" : "");
    }
    // Which way to take of those that answered, the least first: a straight one; one relay both ways (the lower seat's, so
    // that both sides choose the same); the other relay; both relays one after the other.
    int route_cost(uint8_t s, const Peer& p, const Address& a) const {
        if (!by_relay(p, a)) return 0;
        if (a.relayed && a.same_place(p.relay_at)) return 3;
        return a.relayed == (my_seat < s) ? 1 : 2;
    }
    std::string who_is(uint8_t s) const { return peers[s].name.empty() ? "seat " + std::to_string(s + 1) : peers[s].name; }
    void routes(Clock::time_point now) {
        for (uint8_t s = 0; s < kMaxSeats; ++s) {
            Peer& p = peers[s];
            if (s == my_seat || !p.present || !p.reached || p.dropped || said_bye[s]) {
                p.lost = false, p.probe_to.clear(), p.probe_ok.clear();
                continue;
            }
            // (heard from, but none of ours come back in what it sends: our way to it dead, its to us not; in play only,
            // where datagrams go both ways every frame)
            const bool unheard = now - p.heard > kLostAfter;
            const bool unechoed = started && !unheard && p.echo_at != Clock::time_point{} && now - p.echo_at > kLostAfter;
            const bool lost = unheard || unechoed || (p.line_set && p.line.stuck());
            if (lost != p.lost) {
                p.lost = lost;
                detail(lost ? who_is(s) + " lost on its route " + route_text(p, p.address) + ": its other routes tested"
                            : who_is(s) + " answers on its route " + route_text(p, p.address) + " again");
            }
            const auto round = std::clamp(std::chrono::milliseconds(p.rtt > 0 ? p.rtt * 3 / 2 + 50 : 0), kProbeLeast, kProbeMost);
            if (!p.probe_to.empty() && now - p.probed >= round) { // (a round's end: its answers)
                int in_use = -1, best = -1;
                for (std::size_t i = 0; i < p.probe_to.size(); ++i) {
                    if (!p.probe_ok[i]) continue;
                    if (p.probe_to[i] == p.address) in_use = static_cast<int>(i);
                    else if (best < 0 || route_cost(s, p, p.probe_to[i]) < route_cost(s, p, p.probe_to[static_cast<std::size_t>(best)])) best = static_cast<int>(i);
                }
                const bool better = best >= 0 && by_relay(p, p.address) && !by_relay(p, p.probe_to[static_cast<std::size_t>(best)]);
                if (in_use < 0 && best >= 0 && (p.lost || better) && now - p.switched >= kSwitchRest)
                    switch_route(s, p, p.probe_to[static_cast<std::size_t>(best)], now);
                p.probe_to.clear(), p.probe_ok.clear();
            }
            // (tests: SPIKEOUT_TEST_RELAY_ONLY sends every way through our relay (send()), so a straight way tried there
            // answered and was taken: the link shown DIRECT with all of it still relayed, internet case relay, 2026-12-18.
            // As on a network that only a relay crosses: no straight way tried)
            static const bool relay_only = std::getenv("SPIKEOUT_TEST_RELAY_ONLY") != nullptr;
            const bool direct_due = !relay_only && !p.lost && p.relay_known && by_relay(p, p.address) && now - p.direct_tried >= kDirectEvery;
            if (!(p.lost || direct_due) || !p.probe_to.empty()) continue;
            if (direct_due) p.direct_tried = now;
            const auto add = [&](Address a) {
                if (a.ip == 0 || a.port == 0 || p.probe_to.size() >= 24 || (relay_only && !a.relayed)) return;
                if (now < p.failed_until && a == p.failed) return;
                if (direct_due && by_relay(p, a)) return;
                for (const Address& b : p.probe_to)
                    if (b == a) return;
                p.probe_to.push_back(a);
            };
            if (p.lost) add(p.address); // (the route in use: answering, it was a slow line's, not a dead one)
            add(Address{p.heard_from.ip, p.heard_from.port});
            const bool relay = turn && turn->relayed();
            for (const Address& a : p.candidates) {
                add(Address{a.ip, a.port});
                if (relay && !private_address(a.ip)) add(Address{a.ip, a.port, true});
            }
            if (relay && !private_address(p.heard_from.ip)) add(Address{p.heard_from.ip, p.heard_from.port, true});
            p.probe_ok.assign(p.probe_to.size(), false);
            p.probed = now, ++p.probe_round;
            for (std::size_t i = 0; i < p.probe_to.size(); ++i) {
                Writer w = header(kProbe, session, my_seat);
                w.u32((p.probe_round << 8) | static_cast<uint32_t>(i)), w.u8(0);
                send(p.probe_to[i], w);
            }
        }
    }
    void on_probe(uint8_t s, Peer& p, const Address& at, Reader& r) {
        const uint32_t tag = r.u32();
        const uint8_t answer = r.u8();
        if (!r.ok() || said_bye[s]) return;
        p.heard = Clock::now(); // (alive, whichever way came)
        if (answer == 0) { // (answered every way back: the way it came, where we send, each of its addresses)
            Writer w = header(kProbe, session, my_seat);
            w.u32(tag), w.u8(1);
            std::vector<Address> sent;
            const auto to = [&](const Address& a) {
                if (a.ip == 0 || a.port == 0 || std::find(sent.begin(), sent.end(), a) != sent.end() || sent.size() >= 24) return;
                sent.push_back(a), send(a, w);
            };
            to(at), to(p.address);
            for (const Address& a : p.candidates) to(Address{a.ip, a.port});
            return;
        }
        const uint32_t i = tag & 0xFF;
        if ((tag >> 8) == (p.probe_round & 0xFFFFFF) && i < p.probe_ok.size()) p.probe_ok[i] = true;
    }
    void switch_route(uint8_t s, Peer& p, const Address& to, Clock::time_point now) {
        detail(who_is(s) + ": its route moved from " + route_text(p, p.address) + " to " + route_text(p, to) +
               (p.lost ? " (the old one lost)" : " (straight again)"));
        p.failed = p.address, p.failed_until = now + kRouteRest;
        p.address = to, p.pinned = true, p.switched = now, p.lost = false, p.echo_at = now; // (ours given time to come back)
        p.line_set = false, p.rtt_floor = -1; // (its pace measured anew on the new way: pace())
        if (p.stuck_told) log("Reaching " + who_is(s) + " another way"); // (it was told "Trouble reaching": now this)
        p.stuck_told = false, p.stuck_at = now;
    }

    static constexpr double kLineStart = 256e3;
    static constexpr std::chrono::milliseconds kTellStuck{4000}; // (past the 3 s a vanished player is let go in)
    void pace(Peer& p, Clock::time_point now) {
        Cap& c = p.pace;
        if (!old_pace()) {
            if (!p.line_set) { // (the same network: a line many times faster, so from far higher)
                p.line = LinePace(fast_line(p.address) ? kPaceMax / 2 : kLineStart, kPaceMax), p.line_set = true;
                c.depth = 0.003, c.changed = now;
                // (tests: SPIKEOUT_PACE_JUMP_OLD=1, a delay's jump taken for a full line, as before 2026-12-13)
                static const bool old_jump = std::getenv("SPIKEOUT_PACE_JUMP_OLD") != nullptr;
                p.line.set_old_jump(old_jump);
            }
            p.line.on_rtt(p.rtt);
            // (a dead way's channel counts at its trickle (rate: stuck), not at the line it had: the others' sends after a
            // rest aren't cut for a channel getting nothing through)
            double others = 0; // (this machine's other channels sending now, or a moment ago (between two sends): the same uplink)
            for (const Peer& o : peers)
                if (&o != &p && o.present && o.line_set && (o.line.busy() || !o.rel.out.empty())) others += o.line.rate();
            p.line.unanswered(!p.rel.out.empty() && p.rel.out.front().ever_sent && p.rel.answers == p.answers_seen);
            p.answers_seen = p.rel.answers;
            const bool was_stuck = p.line.stuck();
            p.line.update(now, c.held, others);
            if (p.line.stuck() != was_stuck)
                detail("seat " + std::to_string(&p - peers.data() + 1) + (was_stuck ? " acknowledges again: sending as before ("
                                                                               : " acknowledges nothing: sending held to a trickle (") +
                    std::to_string(p.rel.out.size()) + " pieces waiting)");
            // (the player told on the room page, in plain words, only of a way that stays dead: someone leaving or
            // vanishing is stuck a moment too, and has a message of its own)
            if (p.line.stuck() != was_stuck) p.stuck_at = now;
            if (p.line.stuck() != p.stuck_told && (p.stuck_told || now - p.stuck_at >= kTellStuck)) {
                p.stuck_told = p.line.stuck();
                const std::string who = p.name.empty() ? "seat " + std::to_string(&p - peers.data() + 1) : p.name;
                log(p.stuck_told ? "Trouble reaching " + who + ": still trying" : "Reaching " + who + " again");
            }
            c.held = false, c.rate = p.line.rate();
            static const bool pace_log = std::getenv("SPIKEOUT_PACE_LOG") != nullptr; // (tests: each second's pace)
            if (pace_log && now - c.changed >= std::chrono::milliseconds(std::getenv("SPIKEOUT_PACE_LOG")[0] == '2' ? 200 : 1000) && (p.sent || p.resent || !p.rel.out.empty())) {
                log("pace to seat " + std::to_string(&p - peers.data() + 1) + ": " + std::to_string(static_cast<int>(c.rate / 1024)) +
                    " KB/s (" + p.line.phase() + "), line " + std::to_string(static_cast<int>(p.line.line() / 1024)) + " KB/s, queue " +
                    std::to_string(p.line.queue_ms()) + " ms (noise " + std::to_string(p.line.noise_ms()) + "), sent " + std::to_string(p.sent) + ", resent " + std::to_string(p.resent) +
                    ", queued " + std::to_string(p.rel.out.size()) + ", rtt " + std::to_string(p.rtt));
                c.changed = now, p.sent = 0, p.resent = 0;
            }
            return;
        }
        if (c.changed == Clock::time_point{}) // (the same network: a line many times faster, so from far higher)
            c.rate = c.start = fast_line(p.address) ? kPaceMax / 2 : kPaceStart, c.changed = now;
        if (now - c.changed < std::chrono::seconds(1)) return;
        // (and halved, as the spectators' rate is, when a player's round trip rises: the uplink filling delays the
        // players' inputs before anything is lost, and they come first)
        // Only this player's own round trip, or several players' at once: one far player's jumping (150-500 ms, issue
        // 30) halved every seat's pace, all at the floor for minutes; this machine's own uplink filling shows in
        // everyone's.
        bool own_rising = false;
        int others_rising = 0;
        for (uint8_t s = 0; s < seats && s < kMaxSeats; ++s) {
            Peer& o = peers[s];
            // (the peer sent to counts too, once it plays: its own inputs wait behind what fills the line to it; a joiner
            // still taking in the state isn't playing yet)
            if (s == my_seat || !o.present || o.dropped || o.rtt < 0 || (&o == &p && state_left(p) > 0)) continue;
            o.rtt_floor = o.rtt_floor < 0 ? o.rtt : std::min(o.rtt_floor, o.rtt);
            if (o.rtt <= o.rtt_floor + 40) continue;
            if (&o == &p) own_rising = true;
            else ++others_rising;
        }
        const bool rising = own_rising || others_rising >= 2;
        static const bool pace_log = std::getenv("SPIKEOUT_PACE_LOG") != nullptr; // (tests: each busy second's pace and why)
        if (pace_log && (p.sent || p.resent || !p.rel.out.empty()))
            log("pace to seat " + std::to_string(&p - peers.data() + 1) + ": " + std::to_string(static_cast<int>(c.rate / 1024)) +
                " KB/s, sent " + std::to_string(p.sent) + ", resent " + std::to_string(p.resent) + ", queued " +
                std::to_string(p.rel.out.size()) + ", rtt " + std::to_string(p.rtt) + " (least " + std::to_string(p.rtt_floor) + ")" +
                (own_rising ? ", its rtt rising" : "") + (others_rising ? ", " + std::to_string(others_rising) + " others' rising" : "") +
                ", had " + std::to_string((p.rel.delivered - p.delivered_seen) / 1024) + " KB" +
                "; uplink " + std::to_string(static_cast<int>(uplink.rate / 1024)) + " KB/s");
        const uint64_t got = p.rel.delivered >= p.delivered_seen ? p.rel.delivered - p.delivered_seen : 0;
        p.delivered_seen = p.rel.delivered;
        const bool busy = c.held || !p.rel.out.empty(); // (as the uplink's: cut only when we fill the line; idle, back to the start)
        if (busy && (p.resent > std::max(4u, p.sent / 20) || (rising && p.sent >= 16))) c.rate = eased(c.rate, got, now - c.changed);
        else if (busy && p.sent >= 16) c.rate = std::min(kPaceMax, c.rate * 1.25); // (only a busy second shows the line takes more)
        else if (!busy) c.rate = std::max(c.rate, c.start);
        c.changed = now, c.held = false, p.resent = 0, p.sent = 0;
    }
    template <class P> void pump_reliable(uint8_t seat, P& p, Cap* cap = nullptr, Cap* shared_cap = nullptr) {
        const auto now = Clock::now();
        bool sent_any = false;
        std::size_t n = 0;
        // (a player's: sent again after twice its round trip and a tenth of a second: a far one's pieces, or ones queued
        // on a full line, aren't lost yet, and sent again too soon they'd count as lost and halve its pace; a
        // spectator's the same, from its channel's own measure)
        Clock::duration resend = kResend;
        if constexpr (requires { p.rtt; })
            if (p.rtt > 0) resend = std::max<Clock::duration>(kResend, std::chrono::milliseconds(p.rtt * 2 + 100));
        // (the window: what its pace carries in a round trip and a half, kWindow to kWindowMost; the pace still decides the
        // speed, the window only no longer caps it below that on a far line)
        std::size_t window = kWindow;
        if constexpr (requires { p.rtt; })
            if (cap && p.rtt > 0)
                window = std::clamp(static_cast<std::size_t>(cap->rate * (p.rtt / 1000.0) * 1.5 / static_cast<double>(kFragment + 32)),
                                    kWindow, kWindowMost);
        for (auto& f : p.rel.out) {
            if (n++ >= window) break;
            // (lost for sure: a piece sent after it has come; with the new pace sent again at once, a loss costing no
            // more than a round trip of its window, 2026-12-05: a line losing 1% in bursts carried 19% of its speed)
            const bool lost = !old_pace() && f.ever_sent && f.sent + std::chrono::milliseconds(1) < p.rel.newest_had;
            if (f.sacked || (f.ever_sent && now - f.sent < resend && !lost)) continue;
            const std::size_t bytes = f.data.size() + 32;
            if (cap && !cap_take(*cap, bytes, now)) { // (its own pace)
                cap->held = true;
                break;
            }
            if (shared_cap && !cap_take(*shared_cap, bytes, now)) { // (spectator traffic: its share only)
                shared_cap->held = true;
                if (cap) cap->tokens += static_cast<double>(bytes); // (not sent: its own pace's share back)
                break;
            }
            if constexpr (requires { p.resent; }) ++(f.ever_sent ? p.resent : p.sent);
            if (shared_cap == &uplink) ++(f.ever_sent ? uplink_resent : uplink_sent);
            Writer w = header(kReliable, session, me());
            w.u32(p.rel.rx_next), write_sack(w, p.rel.sack_bits());
            const uint32_t stamp = write_way(w, p.way);
            w.u8(1), w.u32(f.seq), w.u8(f.flags);
            w.out.insert(w.out.end(), f.data.begin(), f.data.end());
            send_peer(p, w);
            if constexpr (std::is_same_v<P, Peer>) p.line.on_sent(stamp, w.out.size());
            f.sent = now, f.ever_sent = true;
            sent_any = true;
        }
        if (p.rel.ack_due && !sent_any) {
            Writer w = header(kReliable, session, me());
            w.u32(p.rel.rx_next), write_sack(w, p.rel.sack_bits());
            const uint32_t stamp = write_way(w, p.way);
            w.u8(0);
            send_peer(p, w);
            if constexpr (std::is_same_v<P, Peer>) p.line.on_sent(stamp, w.out.size());
        }
        p.rel.ack_due = false;
        (void)seat;
    }

    // Inputs: every seat's frames this peer hasn't acknowledged (to seat `to`).
    void send_inputs(uint8_t to, Peer& p) {
        Writer w = header(kInput, session, my_seat);
        const auto now = Clock::now();
        const uint32_t held = p.their_time_at == Clock::time_point{} ? 0 :
            static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now - p.their_time_at).count());
        w.u32(now_ms()), w.u32(p.their_time), w.u16(static_cast<uint16_t>(std::min<uint32_t>(held, 65535)));
        const uint32_t stamp = write_way(w, p.way);
        w.u8(seats);
        for (uint8_t s = 0; s < seats; ++s)
            w.u64(history_waits() && !streams[s].known ? kNothingYet // (joined in progress: none before the state's frame)
                  : s == my_seat                       ? held_back(streams[s].next())
                                                       : streams[s].next());
        uint8_t chunks = 0;
        const std::size_t count_at = w.out.size();
        w.u8(0);
        for (uint8_t s = 0; s < seats; ++s) {
            const Stream& st = streams[s];
            const uint64_t end = sendable(s, to);
            if (!st.known) continue;
            const uint64_t from = std::max(p.acks[s], st.first);
            if (from >= end) continue;
            const uint64_t n = std::min<uint64_t>(end - from, kChunkFrames);
            w.u8(s), w.u64(from), w.u8(static_cast<uint8_t>(n));
            for (uint64_t f = from; f < from + n; ++f)
                w.out.insert(w.out.end(), st.frames[static_cast<std::size_t>(f - st.first)].begin(),
                             st.frames[static_cast<std::size_t>(f - st.first)].end());
            ++chunks;
        }
        w.out[count_at] = chunks;
        send_peer(p, w);
        p.line.on_sent(stamp, w.out.size());
        p.inputs_sent = now;
        p.inputs_due = false;
    }
    bool inputs_pending(uint8_t to, const Peer& p) const {
        for (uint8_t s = 0; s < seats; ++s)
            if (streams[s].known && std::max(p.acks[s], streams[s].first) < sendable(s, to)) return true;
        return false;
    }
    // Seat s's frames to send to `to`: up to this. Its own seat's only while that cabinet had no player (a game
    // joined in progress: the frames before it took it over); ours held back (tests: hold_inputs).
    uint64_t sendable(uint8_t s, uint8_t to) const {
        const Stream& st = streams[s];
        const uint64_t end = s != to ? st.next() : cabinets[s].until ? std::min(st.next(), *cabinets[s].until)
                                                 : cabinets[s].open ? st.next() : 0;
        return s == my_seat ? held_back(end) : end;
    }
    // (by time, as a network's latency is: a count of frames would make the others wait on our own frames going on,
    // and where every machine waits for the others' real inputs (one board a PC's switches), none would go on)
    uint64_t held_back(uint64_t end) const {
        if (!send_hold) return end;
        const Stream& st = streams[my_seat];
        const auto due = Clock::now() - std::chrono::microseconds(send_hold * 16667);
        uint64_t f = std::min<uint64_t>(end, st.first + set_at.size());
        while (f > st.first && set_at[static_cast<std::size_t>(f - 1 - st.first)] > due) --f;
        return f;
    }

    // The host to a spectator: every seat's frames it hasn't acknowledged (as far as the host has them: each seat's
    // are only those every player has had, since the host's own go out as they're set).
    void send_watch_inputs(Watcher& v) {
        Writer w = header(kInput, session, my_seat);
        const auto now = Clock::now();
        const uint32_t held = v.their_time_at == Clock::time_point{} ? 0 :
            static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now - v.their_time_at).count());
        w.u32(now_ms()), w.u32(v.their_time), w.u16(static_cast<uint16_t>(std::min<uint32_t>(held, 65535)));
        write_way(w, v.way);
        w.u8(seats);
        for (uint8_t s = 0; s < seats; ++s) w.u64(watch_end(s));
        const std::size_t count_at = w.out.size();
        w.u8(0);
        uint8_t chunks = 0;
        if (!v.wants_state)
            for (uint8_t s = 0; s < seats; ++s) {
                const Stream& st = streams[s];
                if (!st.known) continue;
                const uint64_t from = std::max(v.acks[s], st.first), end = watch_end(s);
                if (from >= end) continue;
                const uint64_t n = std::min<uint64_t>(end - from, kChunkFrames);
                w.u8(s), w.u64(from), w.u8(static_cast<uint8_t>(n));
                for (uint64_t f = from; f < from + n; ++f)
                    w.out.insert(w.out.end(), st.frames[static_cast<std::size_t>(f - st.first)].begin(),
                                 st.frames[static_cast<std::size_t>(f - st.first)].end());
                ++chunks;
            }
        w.out[count_at] = chunks;
        send_peer(v, w);
        v.inputs_sent = now;
    }
    uint64_t watch_end(uint8_t s) const { return s == my_seat ? held_back(streams[s].next()) : streams[s].next(); }
    bool watch_pending(const Watcher& v) const {
        if (v.wants_state) return false;
        for (uint8_t s = 0; s < seats; ++s)
            if (streams[s].known && std::max(v.acks[s], streams[s].first) < watch_end(s)) return true;
        return false;
    }
    std::size_t watcher_count() const {
        return static_cast<std::size_t>(std::count_if(watchers.begin(), watchers.end(), [](const Watcher& v) { return v.present; }));
    }
    // Every seat as the host sees it (its own a player's), and how many watch: for the spectators' overlay.
    std::vector<uint8_t> watch_info() const {
        Writer w;
        w.u8(kWatchInfo), w.u8(seats), w.u8(static_cast<uint8_t>(watcher_count()));
        for (uint8_t s = 0; s < seats; ++s) {
            Session::SeatView v = view(s);
            if (v.state == Session::SeatView::State::me) v.state = Session::SeatView::State::playing, v.round_trip = 0;
            w.u8(static_cast<uint8_t>(v.state)), w.str(v.name), w.str(v.country), w.u16(static_cast<uint16_t>(v.round_trip + 1));
            w.u8(v.left ? 1 : 0), w.u8(static_cast<uint8_t>(v.status.platform)), w.u8(static_cast<uint8_t>(v.status.boards));
            w.u8(static_cast<uint8_t>(v.status.net)), w.u16(static_cast<uint16_t>(v.status.delay)), w.u8(v.status.auto_delay ? 1 : 0);
            // (where each other player may be reached: a spectator on one board takes their backups straight from them)
            std::vector<Address> where;
            if (s != my_seat && peers[s].present && !peers[s].dropped) {
                where.push_back(Address{peers[s].address.ip, peers[s].address.port});
                for (const Address& a : peers[s].candidates)
                    if (!a.same_place(where.front())) where.push_back(a);
            }
            put_addresses(w, where);
        }
        return w.out;
    }
    void on_watch_info(Reader& r) {
        const uint8_t n = r.u8();
        const uint8_t count = r.u8();
        std::array<Session::SeatView, kMaxSeats> out{};
        for (uint8_t s = 0; s < n && r.ok(); ++s) {
            Session::SeatView v;
            v.state = static_cast<Session::SeatView::State>(std::min<uint8_t>(r.u8(), 5));
            v.name = r.str(), v.country = r.str();
            v.round_trip = static_cast<int>(r.u16()) - 1;
            v.left = r.u8() != 0;
            v.status.platform = static_cast<Session::Status::Platform>(std::min<uint8_t>(r.u8(), 4));
            v.status.boards = static_cast<Session::Status::Boards>(std::min<uint8_t>(r.u8(), 2));
            v.status.net = static_cast<Session::Status::Net>(std::min<uint8_t>(r.u8(), 2));
            v.status.delay = static_cast<int16_t>(r.u16());
            v.status.auto_delay = r.u8() != 0;
            std::vector<Address> where = get_addresses(r);
            if (s < kMaxSeats) out[s] = v;
            // (a player other than the host: reachable for its backups, our router opened to it: watch_punch)
            if (r.ok() && s < kMaxSeats && s != host_seat && !where.empty()) {
                Peer& p = peers[s];
                if (!p.present || !p.reached) p.present = true, p.address = where.front();
                p.candidates = std::move(where);
                for (const Address& a : p.candidates) permit(a);
            }
        }
        if (r.ok()) watch_view = out, watching_count = count;
    }
    // A spectator on one board: datagrams to every player now and then (our router opened to their backups), and
    // their channels' acknowledgements (the backups' wants, Session::want_backup, on them too).
    void watch_punch(Clock::time_point now) {
        for (uint8_t s = 0; s < seats && s < kMaxSeats; ++s) {
            Peer& p = peers[s];
            if (s == host_seat || !p.present) continue;
            if (now - watch_punched > std::chrono::milliseconds(500)) {
                const Writer w = header(kPunch, session, me());
                send_peer(p, w);
            }
            pump_reliable(s, p);
        }
        if (now - watch_punched > std::chrono::milliseconds(500)) watch_punched = now;
    }

    // A spectator: each frame's inputs given out (Callbacks::input, every seat) once every seat's are in kWatchLag
    // frames beyond it.
    void deliver_watched(bool all = false) {
        if (!started || seats == 0) return;
        uint64_t first = 0, end = UINT64_MAX;
        for (uint8_t s = 0; s < seats; ++s) {
            if (!streams[s].known) return;
            first = std::max(first, streams[s].first);
            end = std::min(end, streams[s].next());
        }
        if (!watch_next) watch_next = first;
        while (*watch_next + (all ? 0 : kWatchLag) < end) {
            const uint64_t f = (*watch_next)++;
            for (uint8_t s = 0; s < seats; ++s)
                if (cb.input && f >= streams[s].first) cb.input(s, f, streams[s].frames[static_cast<std::size_t>(f - streams[s].first)]);
        }
    }
    // A spectator to the host: how far it has each seat (the host sends on from there), and its time (round trips).
    void send_watch_acks() {
        Peer& h = peers[host_seat];
        Writer w = header(kInput, session, me());
        const auto now = Clock::now();
        const uint32_t held = h.their_time_at == Clock::time_point{} ? 0 :
            static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now - h.their_time_at).count());
        w.u32(now_ms()), w.u32(h.their_time), w.u16(static_cast<uint16_t>(std::min<uint32_t>(held, 65535)));
        write_way(w, h.way);
        w.u8(seats);
        for (uint8_t s = 0; s < seats; ++s) w.u64(streams[s].next());
        w.u8(0);
        send_peer(h, w);
        watch_acked = now;
    }

    // The host: a datagram from a spectator.
    void on_watcher(uint8_t id, const UdpSocket::Datagram& d, Reader& r, uint8_t type) {
        Watcher& v = watchers[id];
        if (!v.present) return;
        v.address = d.from, v.heard = Clock::now(), v.reached = true;
        if (type == kReliable) {
            const uint32_t ack = r.u32();
            const Reliable::Sack sack = read_sack(r);
            read_way(r, v.way);
            const uint8_t has = r.u8();
            if (!r.ok()) return;
            v.rel.acked(ack, sack);
            if (!has) return;
            const uint32_t seq = r.u32();
            const uint8_t flags = r.u8();
            if (!r.ok()) return;
            std::vector<uint8_t> data(r.here(), r.here() + r.left());
            for (auto& m : v.rel.receive(seq, flags, std::move(data))) {
                if (m.empty()) continue;
                if (m[0] == kBye) {
                    log(v.name + " stopped watching");
                    v = Watcher{};
                    return;
                }
                if (m[0] == kWatchMode && m.size() >= 2) { // (it runs one board, or every board again)
                    if (v.wants_backups != (m[1] != 0))
                        log(v.name + (m[1] ? " watches on one board: the backups to it" : " watches on every board again"));
                    v.wants_backups = m[1] != 0;
                    watchers_sent = Clock::time_point{}; // (the players told at once)
                }
                if (m[0] == kWantBackup && cb.backup_wanted) cb.backup_wanted(static_cast<uint8_t>(kWatcherBase + id));
                if (m[0] == kWantReport && cb.report_wanted) { // (a spectator saw the game's error just after it came: Session::ask_report)
                    Reader q(m.data() + 1, m.size() - 1);
                    const uint64_t frame = q.u64();
                    const std::string why = q.str();
                    if (q.ok()) cb.report_wanted(static_cast<uint8_t>(kWatcherBase + id), frame, why);
                }
            }
        } else if (type == kInput) {
            v.their_time = r.u32(), v.their_time_at = Clock::now();
            const uint32_t echo = r.u32();
            const uint16_t held = r.u16();
            if (r.ok() && echo) v.rtt = static_cast<int>(now_ms() - echo) - held;
            read_way(r, v.way);
            const uint8_t n = r.u8();
            for (uint8_t s = 0; s < n && s < kMaxSeats && r.ok(); ++s) {
                const uint64_t next = r.u64();
                if (r.ok()) v.acks[s] = v.acks[s] == UINT64_MAX ? next : std::max(v.acks[s], next); // (MAX: taken over, not heard yet)
            }
        }
    }
    // The host: a spectator asks to watch.
    void on_watch_join(const Address& from, const uint64_t player, const std::string& name, std::vector<Address> where,
                       const std::string& country) {
        for (Watcher& v : watchers)
            if (v.present && v.player == player) return; // (already in: our welcome is on its way)
        uint8_t id = kNoSeat;
        for (uint8_t i = 0; i < kMaxWatchers && id == kNoSeat; ++i)
            if (!watchers[i].present) id = i;
        if (id == kNoSeat) {
            Writer w = header(kRefuse, session, my_seat);
            w.str(std::to_string(kMaxWatchers) + " are watching already");
            send(from, w);
            return;
        }
        Watcher& v = watchers[id];
        v = Watcher{};
        v.present = true, v.address = from, v.candidates = std::move(where), v.name = name, v.country = country, v.player = player;
        v.heard = Clock::now();
        permit(from);
        for (const Address& a : v.candidates) permit(a);
        log(name + " is watching" + (started ? " (the game in progress)" : ""));
        Writer w;
        w.u8(kWatchWelcome), w.u8(id), w.u8(seats), w.u8(started ? 1 : 0);
        v.rel.queue(w.out);
        if (started) { // the start as it was, then every board as it is now (Callbacks::state_wanted)
            v.rel.queue(start_message(start_info));
            // (the last spectator's state, if under kWatchReuse old: as it is, the inputs since kept here (streams aren't
            // trimmed on the host); not every board taken and packed again for each spectator who comes or comes back)
            if (!watch_kept.message.empty() && Clock::now() - watch_kept.at < kWatchReuse) {
                give_watcher_state(v, watch_kept.frame, watch_kept.message);
                log("every board's state (frame " + std::to_string(watch_kept.frame) + ", kept from " +
                    std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - watch_kept.at).count()) +
                    " ms ago) to " + v.name + ", watching");
                return;
            }
            v.wants_state = true;
            if (cb.state_wanted) cb.state_wanted();
        }
    }
    // A spectator's state, given (kState as sent: its size first, as a joiner's: Session::join_progress); its inputs from
    // the frame after it.
    void give_watcher_state(Watcher& v, uint64_t frame, const std::vector<uint8_t>& message) {
        v.wants_state = false;
        v.acks.fill(frame + 1);
        Writer size;
        size.u8(kStateSize), size.u32(static_cast<uint32_t>(message.size()));
        v.rel.queue(size.out);
        v.rel.queue(message);
        v.state_going = true, v.state_end = v.rel.next_seq, v.state_from = Clock::now(), v.state_bytes = message.size();
    }
    // The last state sent to spectators, kept a while for the next (kWatchReuse)
    static constexpr auto kWatchReuse = std::chrono::seconds(10);
    struct KeptState {
        uint64_t frame = 0;
        std::vector<uint8_t> message;
        Clock::time_point at{};
    } watch_kept;
    // The host, each turn of the loop: the spectators' inputs, overlay and reliable messages; one gone quiet let go;
    // the players told how many watch.
    void serve_watchers(Clock::time_point now) {
        for (Watcher& v : watchers) {
            if (!v.present) continue;
            if (now - v.heard > kDropAfter) {
                log(v.name + " stopped watching (not answering)");
                v = Watcher{};
                continue;
            }
            if (started && ((watch_pending(v) && now - v.inputs_sent >= kInputResend) || now - v.inputs_sent >= kKeepAlive))
                send_watch_inputs(v);
            if (now - v.info_sent >= kWatchInfoEvery) {
                v.rel.queue(watch_info());
                v.info_sent = now;
            }
        }
        pump_spectators(now);
        const std::size_t n = watcher_count();
        if (n != watchers_told || now - watchers_sent > std::chrono::seconds(2)) {
            // (the count for the overlay, and each spectator: whoever hosts the room next takes them over)
            Writer w;
            w.u8(kWatchers), w.u8(static_cast<uint8_t>(n));
            for (uint8_t i = 0; i < kMaxWatchers; ++i) {
                const Watcher& v = watchers[i];
                if (!v.present) continue;
                w.u8(i), w.u64(v.player), w.str(v.name), w.str(v.country);
                std::vector<Address> where{Address{v.address.ip, v.address.port}};
                for (const Address& a : v.candidates)
                    if (!a.same_place(where.front())) where.push_back(a);
                put_addresses(w, where);
                w.u8(v.wants_backups ? 1 : 0);
            }
            send_all(w.out);
            watchers_told = n, watchers_sent = now, watching_count = n;
        }
    }
    // Every channel to a spectator, after the players' own (the run loop's last), within spectator_cap: the host's to
    // each spectator, a player's backups to each on one board.
    void pump_spectators(Clock::time_point now) {
        guard_spectator_cap(now);
        if (is_host)
            for (Watcher& v : watchers)
                if (v.present) {
                    pace_spectator(v, now), pump_reliable(0, v, &v.own, &spectator_cap);
                    // (the log: the game there, how long it took; a report then says whether it got through, issue #9)
                    if (v.state_going && (v.rel.out.empty() || static_cast<int32_t>(v.rel.out.front().seq - v.state_end) >= 0)) {
                        v.state_going = false;
                        const double s = std::max(0.001, std::chrono::duration<double>(now - v.state_from).count());
                        log("the game reached " + v.name + " (watching): " + std::to_string(v.state_bytes / 1024) + " KB in " +
                            std::to_string(static_cast<int>(s + 0.5)) + " s, " + std::to_string(static_cast<int>(static_cast<double>(v.state_bytes) / 1024 / s)) +
                            " KB/s");
                    }
                }
        if (!is_host)
            for (Bulk& b : bulk)
                if (b.present) pace_spectator(b, now), pump_reliable(0, b, &b.own, &spectator_cap);
    }
    // A spectator's channel's own pace, as a player's (pace): each second, up a quarter while what's sent gets through,
    // halved when more than a twentieth had to be sent again (a line full: its router dropping the rest). With the
    // shared cap alone, which a full line doesn't lower when no player's round trip shows it, the host sent several
    // times what the line took, mostly copies, and on a 2 Mbit/s upload a spectator's game never came (issue #9).
    template <class P> void pace_spectator(P& p, Clock::time_point now) {
        Cap& c = p.own;
        if (c.changed == Clock::time_point{}) {
            c.rate = !p.address.relayed && private_address(p.address.ip) ? kPaceMax / 2 : kPaceStart, c.changed = now;
            return;
        }
        if (now - c.changed < std::chrono::seconds(1)) return;
        if (p.resent > std::max(4u, p.sent / 20)) c.rate = std::max(kPaceMin, c.rate / 2);
        else if (p.sent >= 16) c.rate = std::min(kPaceMax, c.rate * 1.25);
        c.changed = now, p.resent = 0, p.sent = 0;
    }
    // A player: the host's spectators as it last told them (taken over if this machine comes to host the room).
    struct KnownWatcher {
        uint8_t id = 0;
        uint64_t player = 0;
        std::string name, country;
        std::vector<Address> where;
        bool wants_backups = false;
    };
    std::vector<KnownWatcher> known_watchers;
    void on_watchers(Reader& r) {
        const uint8_t n = r.u8();
        std::vector<KnownWatcher> list;
        for (uint8_t k = 0; k < n && r.ok(); ++k) {
            KnownWatcher v;
            v.id = r.u8(), v.player = r.u64(), v.name = r.str(), v.country = r.str();
            v.where = get_addresses(r);
            v.wants_backups = r.u8() != 0;
            if (r.ok() && v.id < kMaxWatchers) list.push_back(std::move(v));
        }
        if (!r.ok()) return;
        watching_count = n;
        known_watchers = std::move(list);
        // (a channel to each spectator on one board, kept while it's the same one; the others let go)
        for (uint8_t i = 0; i < kMaxWatchers; ++i) {
            const auto it = std::find_if(known_watchers.begin(), known_watchers.end(),
                                         [&](const KnownWatcher& v) { return v.id == i && v.wants_backups; });
            Bulk& b = bulk[i];
            if (it == known_watchers.end()) {
                b = Bulk{};
                continue;
            }
            if (b.present && b.player == it->player) continue;
            b = Bulk{};
            b.present = true, b.player = it->player, b.candidates = it->where, b.heard = Clock::now();
            b.address = it->where.empty() ? Address{} : it->where.front();
            for (const Address& a : it->where) permit(a);
        }
    }
    // A player (not the host): a datagram from a spectator on one board (its acknowledgements, a whole backup asked for).
    void on_bulk(uint8_t id, const UdpSocket::Datagram& d, Reader& r, uint8_t type) {
        Bulk& b = bulk[id];
        if (!b.present) return;
        b.address = d.from, b.reached = true, b.heard = Clock::now();
        if (type != kReliable) return;
        const uint32_t ack = r.u32();
        const Reliable::Sack sack = read_sack(r);
        read_way(r, b.way);
        const uint8_t has = r.u8();
        if (!r.ok()) return;
        b.rel.acked(ack, sack);
        if (!has) return;
        const uint32_t seq = r.u32();
        const uint8_t flags = r.u8();
        if (!r.ok()) return;
        std::vector<uint8_t> data(r.here(), r.here() + r.left());
        for (auto& m : b.rel.receive(seq, flags, std::move(data)))
            if (!m.empty() && m[0] == kWantBackup && cb.backup_wanted) cb.backup_wanted(static_cast<uint8_t>(kWatcherBase + id));
    }
    // This machine hosts the room now (the host left a game in progress): its spectators are ours, greeted again
    // (they run on from where they are: inputs from their next acknowledgement).
    void adopt_watchers() {
        for (const KnownWatcher& k : known_watchers) {
            Watcher& v = watchers[k.id];
            v = Watcher{};
            v.present = true, v.player = k.player, v.name = k.name, v.country = k.country;
            v.address = k.where.empty() ? Address{} : k.where.front();
            v.candidates = k.where;
            v.reached = false; // (to every address it may be at, until it answers)
            v.heard = Clock::now();
            v.acks.fill(UINT64_MAX); // (nothing sent until it says how far it is)
            for (const Address& a : k.where) permit(a);
            Writer w;
            w.u8(kWatchWelcome), w.u8(k.id), w.u8(seats), w.u8(1);
            v.rel.queue(w.out);
            log(k.name + " goes on watching, through this machine");
        }
        known_watchers.clear();
    }

    static void put_addresses(Writer& w, const std::vector<Address>& list) {
        const std::size_t n = std::min<std::size_t>(list.size(), 16);
        w.u8(static_cast<uint8_t>(n));
        for (std::size_t i = 0; i < n; ++i) w.u32(list[i].ip), w.u16(list[i].port);
    }
    static std::vector<Address> get_addresses(Reader& r) {
        std::vector<Address> out;
        const uint8_t n = r.u8();
        for (uint8_t i = 0; i < n && r.ok(); ++i) {
            const uint32_t ip = r.u32();
            const uint16_t port = r.u16();
            if (r.ok()) out.push_back({ip, port});
        }
        return out;
    }

    // The host's list of seats: each player's name and where it may be reached.
    std::vector<uint8_t> roster_message() const {
        Writer w;
        w.u8(kRoster), w.u8(seats);
        for (uint8_t s = 0; s < seats; ++s) {
            const bool present = s == my_seat || peers[s].present;
            w.u8(present ? 1 : 0);
            w.str(s == my_seat ? my_name : peers[s].name);
            w.str(s == my_seat ? my_country : peers[s].country);
            std::vector<Address> where;
            if (s != my_seat && present) {
                where.push_back(Address{peers[s].address.ip, peers[s].address.port}); // (as we see it)
                for (const Address& a : peers[s].candidates)
                    if (!a.same_place(where.front())) where.push_back(a);
            }
            put_addresses(w, where);
        }
        return w.out;
    }

    // ---- Receiving ----

    void received(const UdpSocket::Datagram& d) {
        // STUN and TURN: our router's address, and what the relay passes on.
        if (stun::is_stun(d.data)) {
            {
                static const bool debug = std::getenv("SPIKEOUT_NET_DEBUG") != nullptr;
                static int shown = 0;
                if (debug && shown < 40) {
                    ++shown;
                    const auto m = stun::parse(d.data);
                    std::fprintf(stderr, "stun in from %s (relay server %s): type %04x, %zu bytes\n", d.from.str().c_str(),
                                 turn ? turn->server().str().c_str() : "none", m ? m->type : 0u, d.data.size());
                }
            }
            if (turn && d.from.same_place(turn->server())) {
                if (auto inner = turn->received(d.data, turn_send())) received(*inner);
                return;
            }
            if (const auto m = stun::parse(d.data); m && m->type == stun::kBindingSuccess && m->id == stun_id)
                if (const auto a = m->xor_address(stun::kXorMappedAddress)) {
                    if (!public_address) log("our address on the internet: " + a->str());
                    public_address = a;
                }
            return;
        }
        static const bool relay_only = std::getenv("SPIKEOUT_TEST_RELAY_ONLY") != nullptr;
        if (relay_only && !d.from.relayed) return; // (tests: through our relay only, see my_candidates)
        Reader r(d.data.data(), d.data.size());
        if (r.u8() != 'S' || r.u8() != 'K' || r.u8() != kProtocol) return;
        const uint8_t type = r.u8();
        const uint64_t sess = r.u64();
        const uint8_t from = r.u8();
        if (r.ok() && type == kPunch && sess == session && waiting_to_join()) on_knock(d.from);
        if (!r.ok() || type == kBeacon || type == kPunch) return;
        if (type == kJoin) {
            if (is_host && sess == session) on_join(d.from, r);
            return;
        }
        if (type == kRefuse) {
            if (!is_host && sess == session && my_seat == kNoSeat) {
                refused = r.str();
                log("the host refused: " + refused);
                leaving = true;
            }
            return;
        }
        if (from >= kWatcherBase && from < kWatcherBase + kMaxWatchers) { // (a spectator's: the host's, or a backup channel's)
            if (sess != session) return;
            if (is_host) on_watcher(static_cast<uint8_t>(from - kWatcherBase), d, r, type);
            else on_bulk(static_cast<uint8_t>(from - kWatcherBase), d, r, type);
            return;
        }
        if (sess != session || from >= kMaxSeats || from == my_seat) return;
        if (is_host && !started && was_removed(0, d.from)) return; // (a player removed: what it still sends)
        if (type == kRemoved) { // (the host removed us before the start: for us (our id), from the host as we know it)
            const uint64_t who = r.u64();
            if (r.ok() && !is_host && !started && !watch_mode && my_seat != kNoSeat && from == host_seat && who == my_player &&
                peers[from].present && peers[from].address.same_place(d.from) && !room_closed) {
                removed = room_closed = true;
                log("the host removed us from the room");
            }
            return;
        }
        // A spectator hears only from the room's host: the first, or one that greets it later (host migration). Not let
        // in yet: the host it asked, whatever its seat (a room whose first host has left is hosted by another seat: its
        // welcome was dropped here as not seat 1's, the spectator asked again and again, and the new host took and sent
        // every board's state each time, 2026-11-26, the owner's windows; tools/spectate-tests.ps1 leave-late)
        const bool asked_host = watch_mode && my_watch == kNoSeat && type == kReliable &&
                                (d.from.same_place(host_address) ||
                                 std::any_of(host_candidates.begin(), host_candidates.end(), [&](const Address& a) { return d.from.same_place(a); }) ||
                                 std::any_of(knocked.begin(), knocked.end(), [&](const Address& a) { return d.from.same_place(a); }));
        if (watch_mode && from != host_seat && !(type == kReliable && my_watch != kNoSeat) && !asked_host) return;
        Peer& p = peers[from];
        if (Clock::now() < gone_until[from] && !p.dropped &&
            std::any_of(gone_from[from].begin(), gone_from[from].end(), [&](const Address& a) { return a.same_place(d.from); }) &&
            !d.from.same_place(p.address))
            return; // (the seat's last player's, dropped: not the new one's: gone_from)
        // A player dropped: what still comes is ignored (first: the host's
        // last goodbyes, coming after it was dropped, would otherwise bring it
        // back as present below, take charge of the empty cabinets from us
        // and leave its inputs to no one).
        if (p.dropped) return;
        if (type == kProbe) { // (a route tested: never what makes a player present, nor moves where we send)
            if (p.present && p.reached && !watch_mode && my_seat != kNoSeat) on_probe(from, p, d.from, r);
            return;
        }
        if (!p.present) {
            // (the host, before its welcome: from any of its addresses; joining a
            // game whose host has moved on, the seat it hosts from is learnt then)
            if (is_host || (my_seat != kNoSeat && from != host_seat)) return;
            p.present = true, p.connected = true, p.address = d.from;
            p.candidates = host_candidates;
        }
        // Where it answers from is where to send (a router may move it);
        // straight to it rather than through our relay, once that works.
        const auto now = Clock::now();
        // (not a route a test chose (routes()): in a way dead one way only it still brings the other's datagrams, and
        // moving back to it would leave ours lost again; tested anew when that route is lost in turn)
        if (!p.pinned && (!p.reached || !d.from.relayed || now - p.direct_heard > std::chrono::seconds(1))) p.address = d.from;
        if (!d.from.relayed) p.direct_heard = now, p.heard_from = d.from;
        p.reached = true;
        if (!said_bye[from] && !(watch_mode && from != host_seat)) p.heard = now; // (after a goodbye, what still comes isn't a sign of life: dropped at once)
        p.connected = true;
        if (type == kReliable) on_reliable(from, p, r);
        else if (type == kInput) on_inputs(from, p, r);
        else if (type == kGoodbye && !said_bye[from]) on_bye(from);
        else if (type == kUrgent) { // (a drop's message, as its own datagram: send_urgent)
            std::vector<uint8_t> m = r.bytes();
            if (r.ok() && !m.empty() && (m[0] == kSuspect || m[0] == kHave || m[0] == kIdle || m[0] == kWantBoard || m[0] == kShareAt || m[0] == kAside)) on_message(from, m);
        } else if (type == kNodeData && cb.node) { // (a node, as its own datagram: Session::send_node)
            const uint64_t seq = r.u64();
            std::vector<uint8_t> node = r.bytes();
            if (r.ok()) cb.node(from, seq, std::move(node));
        } else if (type == kVoice && !watch_mode) { // (team voice: Session::send_voice)
            if (voice_in.size() >= Session::kVoiceKept) voice_in.pop_front();
            voice_in.push_back({from, std::vector<uint8_t>(r.here(), r.here() + r.left())});
        }
    }

    void on_join(const Address& from, Reader& r) {
        auto refuse = [&](const std::string& why) {
            Writer w = header(kRefuse, session, my_seat);
            w.str(why);
            send(from, w);
        };
        const uint64_t their_build = r.u64(), player = r.u64();
        const std::string name = r.str();
        std::vector<Address> where = get_addresses(r);
        if (!r.ok()) return;
        const bool watch = r.left() > 0 && r.u8() == 1;
        // (its country: as the lobby said, by where it is (from here, or an address it gives); none on a LAN)
        std::string country;
        for (const CountrySaid& c : countries_said)
            for (const Address& a : c.at)
                if (a.same_place(from) || std::any_of(where.begin(), where.end(), [&](const Address& b) { return a.same_place(b); }))
                    country = c.country;
        for (uint8_t s = 0; s < seats; ++s)
            if (s != my_seat && peers[s].present && peers[s].player == player) return; // (already in: our welcome is on its way)
        if (their_build != build) return refuse("a different game or build");
        if (was_removed(player, from)) return refuse("the host removed you from this room");
        if (watch) return on_watch_join(from, player, name, std::move(where), country);
        uint8_t seat = kNoSeat; // (a game in progress: a cabinet no player has)
        for (uint8_t s = 0; s < seats && seat == kNoSeat; ++s) // (the old host's too, once the room has moved on)
            if (s != my_seat && !peers[s].present && (!started || (cabinets[s].open && !cabinets[s].until))) seat = s;
        if (seat == kNoSeat) return refuse("the game is full");
        Peer& p = peers[seat];
        p = Peer{};
        said_bye[seat] = false, gone_name[seat].clear(), parting_seen[seat] = false, parting_end[seat] = false;
        p.present = p.connected = true;
        p.address = from, p.name = name, p.country = country, p.player = player, p.heard = Clock::now();
        p.reached = true, p.direct_heard = from.relayed ? Clock::time_point{} : p.heard;
        p.candidates = std::move(where);
        permit(from);
        for (const Address& a : p.candidates) permit(a);
        log(name + " joined, seat " + std::to_string(seat + 1) + (started ? " (the game in progress)" : ""));
        Writer w;
        w.u8(kWelcome), w.u8(seat), w.u8(seats), w.u8(started ? 1 : 0);
        send_reliable(seat, w.out);
        send_all(roster_message());
        if (started) { // the start as it was, then every board as it is now (Callbacks::state_wanted)
            start_info.names[seat] = name;
            send_reliable(seat, start_message(start_info));
            p.wants_state = true;
            if (cb.state_wanted) cb.state_wanted();
        }
    }

    std::vector<uint8_t> start_message(const StartInfo& info) const {
        Writer w;
        w.u8(kStart), w.u8(info.seats), w.u64(static_cast<uint64_t>(info.clock));
        for (uint8_t s = 0; s < info.seats; ++s) w.str(info.names[s]), w.bytes(info.eeprom[s]), w.bytes(info.backup[s]);
        for (uint8_t s = 0; s < info.seats; ++s) { // (the cabinets no player has, and from when)
            w.u8(cabinets[s].open ? 1 : 0), w.u64(cabinets[s].from);
        }
        w.u8(info.internet ? 1 : 0); // (the room's kind: StartInfo::internet)
        return w.out;
    }

    // The authority (Seat): inputs of none for the cabinets no player has,
    // up to `upto` (as far as its own).
    void fill_open(uint64_t upto) {
        if (authority() != my_seat) return;
        const InputBytes none{0xFF, 0xFF, 0xFF, 0xFF};
        for (uint8_t s = 0; s < seats; ++s) {
            Seat& c = cabinets[s];
            if (s == my_seat || !c.open) continue;
            Stream& st = streams[s];
            if (!st.known) {
                if (c.from > 0 || !streams[my_seat].known) continue; // (its frames before `from` still to come)
                st.known = true, st.first = streams[my_seat].first;
            }
            const uint64_t last = c.until ? std::min(upto, *c.until - 1) : upto;
            while (st.next() >= c.from && st.next() <= last && (!c.until || st.next() < *c.until)) {
                const uint64_t f = st.next();
                const InputBytes in = c.hold_last && f < c.from + kDropHeld && !st.frames.empty() ? st.frames.back() : none;
                st.frames.push_back(in);
                if (cb.input) cb.input(s, f, in);
            }
            if (c.until && st.next() >= *c.until) c.open = false; // (the player's from here)
        }
    }

    // (as far as our own inputs go)
    void fill_open_to_mine() {
        const Stream& mine = streams[my_seat];
        if (my_seat < kMaxSeats && mine.known && mine.next() > 0) fill_open(mine.next() - 1 + kOpenAhead);
    }

    // A late joiner's (or our) inputs, held until the frames before them are in.
    void flush_pending() {
        Stream& st = streams[my_seat];
        while (!pending_local.empty() && mine_from && !postpone_pending && st.known && st.next() >= *mine_from) {
            const auto [frame, in] = *pending_local.begin();
            pending_local.erase(pending_local.begin());
            append_local(frame, in);
        }
    }
    void append_local(uint64_t frame, const InputBytes& in) {
        Stream& st = streams[my_seat];
        if (!st.known) st.known = true, st.first = frame;
        if (frame < st.next()) return;
        while (st.next() < frame) { // (frames skipped hold the last)
            const uint64_t f = st.next();
            const InputBytes held = st.frames.empty() ? InputBytes{0xFF, 0xFF, 0xFF, 0xFF} : st.frames.back();
            st.frames.push_back(held);
            if (cb.input) cb.input(my_seat, f, held);
        }
        st.frames.push_back(in);
        if (send_hold) set_at.resize(st.frames.size(), Clock::now());
        note_pace(frame);
        if (cb.input) cb.input(my_seat, frame, in);
        settle_open(my_seat);
    }
    // Our own frames' pace, as set (a sample a second, the last kPaceSamples): the room's real pace for the
    // authority's meeting sum (kTake). A room slowed by a slow machine (0.70x in a test, 2026-11-25) goes on slower
    // than the game, so a joiner gaining on it can be slower than the game itself (docs/slow-players.md, step 2).
    static constexpr std::size_t kPaceSamples = 4;
    std::deque<std::pair<Clock::time_point, uint64_t>> own_pace;
    void note_pace(uint64_t frame) {
        const auto now = Clock::now();
        if (!own_pace.empty() && now - own_pace.back().first < std::chrono::seconds(1)) return;
        own_pace.emplace_back(now, frame);
        while (own_pace.size() > kPaceSamples) own_pace.pop_front();
    }
    // Frames a second over those samples (2 s at least: else the game's own pace).
    double our_pace() const {
        if (own_pace.size() < 2) return kMeetGame;
        const double secs = std::chrono::duration<double>(own_pace.back().first - own_pace.front().first).count();
        if (secs < 2) return kMeetGame;
        return static_cast<double>(own_pace.back().second - own_pace.front().second) / secs;
    }

    void on_reliable(uint8_t from, Peer& p, Reader& r) {
        const uint32_t ack = r.u32();
        const Reliable::Sack sack = read_sack(r);
        if (const auto echo = read_way(r, p.way)) p.line.on_echo(echo->first, echo->second, Clock::now()), p.echo_at = Clock::now();
        const uint8_t has = r.u8();
        if (!r.ok()) return;
        p.rel.acked(ack, sack);
        if (!has) return;
        const uint32_t seq = r.u32();
        const uint8_t flags = r.u8();
        if (!r.ok()) return;
        std::vector<uint8_t> data(r.here(), r.here() + r.left());
        for (auto& m : p.rel.receive(seq, flags, std::move(data))) {
            static const bool slow_log = std::getenv("SPIKEOUT_PACE_LOG") != nullptr; // (tests: a message's handling held long)
            const auto t0 = Clock::now();
            on_message(from, m);
            if (slow_log && !m.empty() && Clock::now() - t0 > std::chrono::milliseconds(50))
                log("message type " + std::to_string(m[0]) + " (" + std::to_string(m.size() / 1024) + " KB) took " +
                    std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count()) + " ms");
        }
    }

    // A player's goodbye (kBye in the reliable channel, or its kGoodbye datagram, whichever comes first).
    void on_bye(uint8_t from) {
        // (as if silent for long: dropped next; a spectator waits from now for a new host to greet it)
        peers[from].heard = watch_mode ? Clock::now() : Clock::time_point{};
        if (watch_mode && from == host_seat) deliver_watched(true); // (every frame complete so far: nothing more may come)
        said_bye[from] = true;
        log(peers[from].name + " left");
        // (before the start: the room goes with it. Not for one joining a game in progress: the game goes on, hosted by the
        // next (set_idle: followed, its state asked of it); closed, the joiner waited for good, net-cases g11e, 2026-11-27)
        if (!started && !late && !is_host && from == host_seat && !room_closed) {
            room_closed = true;
            log("the host closed the room");
        }
    }

    // Every board as the host has them, come (kState, packed; or put together from chunks, raw: share_in): a game
    // joined in progress, or ours put back in step.
    void take_state(uint8_t from, uint64_t frame, std::vector<uint8_t> state, bool raw) {
        // (only as asked: joining a game in progress, or out of step and asking (out_of_step); any other a peer
        // pushed would replace every board here: roadmap, safe loading)
        const bool joining_now = late && !started && late_start;
        if (!joining_now && !(started && want_state)) {
            log("a state from seat " + std::to_string(from + 1) + " not asked for: ignored");
            return;
        }
        want_state = false;
        state_at = frame;
        my_hashes.clear(), their_hashes.clear();
        if (late && !started && late_start) {
            StartInfo info = *late_start;
            info.state_frame = frame, info.state = std::move(state), info.state_raw = raw;
            log("every board's state from the host: frame " + std::to_string(frame));
            // (every seat's inputs from the state's frame: what the boards run on from there; the host has them all,
            // as it made the state there. Asked for at once: the acks below go out with our next datagram)
            // Any older ones dropped: the others send to a new player from the moment it's in, before it has read
            // that it joined in progress (KKW's timeline: inputs at 0.580 s, "joined" 0.581), so a stream may have
            // begun at frame 1 already (2026-11-13's first try kept it: the history still from 1)
            // (a player only: a spectator, also "late" here, keeps its streams its own way, deliver_watched, as before)
            if (!history_from && !watch_mode) {
                history_from = frame;
                for (uint8_t s = 0; s < seats && s < kMaxSeats; ++s) {
                    Stream& st = streams[s];
                    if (st.known && st.first <= frame && st.next() > frame)
                        st.frames.erase(st.frames.begin(), st.frames.begin() + static_cast<std::ptrdiff_t>(frame - st.first));
                    else
                        st.frames.clear();
                    st.known = true, st.first = frame;
                }
                for (uint8_t s = 0; s < kMaxSeats; ++s)
                    if (peers[s].present) peers[s].inputs_due = true;
            }
            begin(info);
        } else if (started && cb.resync) {
            StartInfo info = start_info;
            info.state_frame = frame, info.state = std::move(state);
            log("put back in step with the host's boards at frame " + std::to_string(frame));
            cb.resync(info);
        }
    }

    // A joiner's state in chunks from several players (item 4).
    void send_chunk(uint8_t to, uint64_t frame, uint32_t i, const std::vector<uint8_t>& packed) {
        Writer w;
        w.u8(kShareChunk), w.u64(frame), w.u32(i), w.bytes(packed);
        send_reliable(to, w.out);
    }
    void share_ask(const std::vector<uint32_t>& chunks) { // (the joiner: these from the host)
        if (chunks.empty()) return;
        Writer w;
        w.u8(kShareWant), w.u64(share_in.frame), w.u32(static_cast<uint32_t>(chunks.size()));
        for (const uint32_t i : chunks) {
            w.u32(i);
            if (i < share_in.asked_host.size()) share_in.asked_host[i] = true;
        }
        send_reliable(share_in.from, w.out);
        share_in.asked = Clock::now();
    }
    // (a helper: its chunks the plan gives it, those the same as the plan's (place, reference, hash); the others said
    // it can't)
    void share_send_helper() {
        ShareOut& o = share_out;
        if (!o.planned || o.mine.empty() || o.sent) return;
        o.sent = true;
        std::vector<uint32_t> cant;
        std::size_t sent = 0;
        for (uint32_t i = 0; i < o.plan.size(); ++i) {
            const PlanChunk& p = o.plan[i];
            if (p.owner != my_seat) continue;
            if (i < o.mine.size() && o.mine[i].offset == p.offset && o.mine[i].size == p.size && o.mine[i].ref == p.ref &&
                o.mine[i].hash == p.hash) {
                for (const uint8_t j : o.joiners) send_chunk(j, o.frame, i, o.mine[i].packed);
                ++sent;
            } else {
                cant.push_back(i);
            }
        }
        if (!cant.empty()) {
            Writer w;
            w.u8(kShareCant), w.u64(o.frame), w.u32(static_cast<uint32_t>(cant.size()));
            for (const uint32_t i : cant) w.u32(i);
            for (const uint8_t j : o.joiners) send_reliable(j, w.out);
        }
        log("every board's state at frame " + std::to_string(o.frame) + ": " + std::to_string(sent) + " chunks of it sent to the joiner, " +
            std::to_string(cant.size()) + " left to the host (ours differ)");
    }
    // (the joiner: chunk `i` unpacked into its place, its reference here; then those waiting for it)
    bool share_place(uint32_t i, const std::vector<uint8_t>& packed) {
        ShareIn& s = share_in;
        const PlanChunk& p = s.plan[i];
        std::span<const uint8_t> ref;
        if (p.ref >= 0) {
            const PlanChunk& r = s.plan[static_cast<std::size_t>(p.ref)];
            ref = std::span<const uint8_t>(s.raw.data() + r.offset, r.size);
        }
        const auto raw = decompress_against(packed, ref, p.size);
        if (!raw || raw->size() != p.size || Session::chunk_hash(raw->data(), p.size) != p.hash) {
            log("every board's state: chunk " + std::to_string(i) + " not as planned: asked of the host");
            share_ask({i});
            return false;
        }
        std::memcpy(s.raw.data() + p.offset, raw->data(), p.size);
        s.have[i] = true, ++s.got, s.bytes += packed.size(), s.progress = Clock::now();
        for (auto it = s.waiting.begin(); it != s.waiting.end();) { // (those against it)
            if (s.plan[it->first].ref == static_cast<int32_t>(i)) {
                const uint32_t k = it->first;
                std::vector<uint8_t> w = std::move(it->second);
                it = s.waiting.erase(it);
                share_place(k, w);
                it = s.waiting.begin();
            } else {
                ++it;
            }
        }
        return true;
    }
    // (the joiner: a chunk come)
    void share_chunk(uint64_t frame, uint32_t i, std::vector<uint8_t> packed) {
        ShareIn& s = share_in;
        if (!s.on || frame != s.frame || i >= s.have.size() || s.have[i] || s.waiting.count(i)) return;
        const int32_t ref = s.plan[i].ref;
        s.progress = s.heard[s.plan[i].owner] = Clock::now();
        s.from_kb[s.plan[i].owner] += packed.size();
        if (ref >= 0 && !s.have[static_cast<std::size_t>(ref)]) { // (its reference not here yet: kept)
            s.waiting[i] = std::move(packed);
            return;
        }
        share_place(i, packed);
        if (!s.on || s.got < s.have.size()) return;
        s.on = false;
        std::string by; // (each sender's share and when its last came, from the plan)
        for (const auto& [o, b] : s.from_kb) {
            char t[96];
            std::snprintf(t, sizeof t, "%sseat %u %zu KB by %.1f s", by.empty() ? "" : ", ", static_cast<unsigned>(o) + 1, b / 1024,
                          std::chrono::duration<double>(s.heard[o] - s.planned).count());
            by += t;
        }
        log("every board's state at frame " + std::to_string(s.frame) + ": all " + std::to_string(s.got) + " chunks here (" + by + ")");
        take_state(s.from, s.frame, std::move(s.raw), true);
    }
    // (the joiner, now and then: a helper's chunks asked of the host once it has sent nothing for 5 s (a helper gone or
    // stuck); the host's own come by its reliable channel, never asked again (asking everything again after 2 s of a busy
    // line had the host send most of the state twice, 2026-11-24); and anything still missing after 15 s of nothing
    // coming at all asked again)
    void share_check(Clock::time_point now) {
        ShareIn& s = share_in;
        if (!s.on || now - s.asked < std::chrono::seconds(2)) return;
        const bool stalled = now - s.progress >= std::chrono::seconds(15);
        std::vector<uint32_t> missing;
        for (uint32_t i = 0; i < s.have.size(); ++i) {
            if (s.have[i] || s.waiting.count(i)) continue;
            const uint8_t helper = s.plan[i].owner;
            const bool helper_quiet = helper != s.from && !s.asked_host[i] && now - s.heard[helper] >= std::chrono::seconds(5);
            if (helper_quiet || stalled) missing.push_back(i);
        }
        if (missing.empty()) return;
        log("every board's state: " + std::to_string(missing.size()) + " chunks not come" + (stalled ? " (nothing for 15 s)" : " from a quiet helper") +
            ": asked of the host");
        share_ask(missing);
        if (stalled) s.progress = now;
    }

    void on_message(uint8_t from, const std::vector<uint8_t>& m) {
        // (each in the timeline, its type, size and first bytes: a problem report's session exchanges, gamerun's
        // --net-arrivals; a state's megabytes only its size)
        if (!m.empty()) events::add(events::Kind::msg, from, 0xFF, m[0], m.size(), events::hex(m.data(), m.size()));
        Reader r(m.data(), m.size());
        switch (r.u8()) {
        case kWelcome:
            if (my_seat == kNoSeat && !is_host) {
                host_seat = from; // (0, or whoever hosts the room now)
                my_seat = r.u8();
                seats = r.u8();
                late = r.u8() != 0;
                log("joined " + game_name + ", seat " + std::to_string(my_seat + 1) + (late ? " (the game in progress)" : ""));
                if (join_asked_relay) log("let in late: " + join_text());
                Writer c; // our cabinet, for every machine to start our board from
                c.u8(kCabinet), c.bytes(my_eeprom), c.bytes(my_backup);
                send_reliable(host_seat, c.out);
            }
            break;
        case kStateSize: {
            const uint32_t size = r.u32();
            if (r.ok()) state_size = size;
            if (r.ok() && watch_mode) log("the game coming from the host: " + std::to_string(size / 1024) + " KB");
            break;
        }
        case kWatchWelcome: // (a spectator let in; or greeted by the room's new host, the old one gone)
            if (watch_mode && !is_host) {
                const uint8_t id = r.u8(), n = r.u8();
                const bool on = r.u8() != 0;
                if (!r.ok() || id >= kMaxWatchers) break;
                if (my_watch == kNoSeat) {
                    my_watch = id, seats = n, late = on, host_seat = from;
                    watch_since = Clock::now(), watch_told = watch_since;
                    log("watching " + game_name + (on ? " (the game in progress): the host let us in" : ""));
                    if (join_asked_relay) log("let in late: " + join_text());
                } else if (from != host_seat) {
                    log("the host left: watching through " + (peers[from].name.empty() ? "seat " + std::to_string(from + 1) : peers[from].name));
                    peers[host_seat] = Peer{};
                    host_seat = from, my_watch = id;
                }
                peers[from].present = peers[from].connected = true;
                watch_acked = Clock::time_point{}; // (how far we are, at once)
            }
            break;
        case kWatchInfo:
            if (watch_mode && from == host_seat) on_watch_info(r);
            break;
        case kWatchers:
            if (!watch_mode && from == host_seat) on_watchers(r);
            break;
        case kRoster: // (a game in progress too: a player joining)
            if (from == host_seat && !is_host) {
                const uint8_t n = r.u8();
                for (uint8_t s = 0; s < n && s < kMaxSeats && r.ok(); ++s) {
                    const bool present = r.u8() != 0;
                    const std::string name = r.str(), country = r.str();
                    std::vector<Address> where = get_addresses(r);
                    if (s == my_seat || s == host_seat) {
                        if (s == host_seat) peers[host_seat].name = name, peers[host_seat].country = country;
                        continue;
                    }
                    Peer& p = peers[s];
                    // (before the start, a seat emptied or taken by someone else: nothing of the one before kept (its
                    // address: reached, so a new player's never taken, and we went on sending to the one gone))
                    if (!started && p.present && (!present || p.name != name)) p = Peer{};
                    if (p.dropped && !(present && cabinets[s].open)) continue;
                    if (p.dropped) p = Peer{}; // (a new player in a cabinet whose player dropped)
                    const bool was = p.present;
                    p.present = present && !where.empty(), p.name = name, p.country = country;
                    if (p.present && !p.reached) p.address = where.front();
                    if (started && p.present && !was) p.connected = true, p.heard = Clock::now(); // (joined in progress)
                    if (p.present && !was) said_bye[s] = false, gone_name[s].clear(), parting_seen[s] = false, parting_end[s] = false;
                    for (const Address& a : where) permit(a);
                    p.candidates = std::move(where);
                    if (p.relay_at.ip && std::find(p.candidates.begin(), p.candidates.end(), p.relay_at) == p.candidates.end())
                        p.candidates.push_back(p.relay_at); // (its own word of it, maybe newer than the host's)
                }
            }
            break;
        case kStart:
            if (from == host_seat && !is_host && !started) {
                StartInfo info;
                info.seats = r.u8();
                info.clock = static_cast<int64_t>(r.u64());
                for (uint8_t s = 0; s < info.seats; ++s) {
                    info.names.push_back(r.str());
                    info.eeprom.push_back(r.bytes());
                    info.backup.push_back(r.bytes());
                }
                for (uint8_t s = 0; s < info.seats && s < kMaxSeats; ++s) {
                    cabinets[s].open = r.u8() != 0;
                    cabinets[s].from = r.u64();
                }
                info.internet = r.u8() != 0;
                if (!r.ok()) break;
                info.my_seat = my_seat;
                seats = info.seats;
                for (uint8_t s = 0; s < seats && s < kMaxSeats; ++s) // (a spectator has no roster: the names from here)
                    if (peers[s].name.empty()) peers[s].name = info.names[s];
                const auto now = Clock::now();
                for (uint8_t s = 0; s < seats; ++s)
                    if (s != my_seat && peers[s].present) peers[s].connected = true, peers[s].heard = now;
                if (late) late_start = info; // (and every board's state next)
                else begin(info);
            }
            break;
        case kState: { // every board as the host has them: a game joined in progress, or ours put back in step
            const uint64_t frame = r.u64();
            std::vector<uint8_t> state = r.bytes();
            if (from != authority() && from != host_seat) break;
            if (!r.ok()) break;
            take_state(from, frame, std::move(state), false);
            break;
        }
        case kShareAt: { // (the host: every board's state to be taken here at this frame, for a joiner: Session::share_capture)
            const uint64_t at = r.u64();
            if (!r.ok() || (from != authority() && from != host_seat)) break;
            if (at > share_asked) share_at = at, share_asked = at; // (its datagram copies too: once)
            break;
        }
        case kSharePlan: { // (the host's plan of a joiner's state in chunks: to the joiner, and to its helpers)
            const uint64_t frame = r.u64();
            const uint32_t raw_size = r.u32(), n = r.u32();
            if (!r.ok() || n == 0 || n > 4096) break;
            std::vector<PlanChunk> plan(n);
            for (PlanChunk& p : plan)
                p.offset = r.u32(), p.size = r.u32(), p.ref = static_cast<int32_t>(r.u32()), p.hash = r.u64(), p.packed = r.u32(), p.owner = r.u8();
            std::vector<uint8_t> joiners(r.u8());
            for (uint8_t& j : joiners) j = r.u8();
            if (!r.ok() || (from != authority() && from != host_seat)) break;
            bool sound = true; // (each chunk inside the state, its reference an earlier chunk of the same size or none)
            for (uint32_t i = 0; i < n && sound; ++i) {
                const PlanChunk& p = plan[i];
                sound = p.size > 0 && p.size <= (4u << 20) && uint64_t{p.offset} + p.size <= raw_size &&
                        (p.ref < 0 || (static_cast<uint32_t>(p.ref) < i && plan[static_cast<std::size_t>(p.ref)].ref < 0));
            }
            if (!sound || raw_size > kMaxRoomState) break;
            if (std::find(joiners.begin(), joiners.end(), my_seat) != joiners.end()) { // (ours: the joiner's)
                if (!(late && !started && late_start)) break;
                ShareIn& s = share_in;
                s = ShareIn{};
                s.on = true, s.frame = frame, s.raw_size = raw_size, s.from = from, s.plan = std::move(plan);
                s.raw.assign(raw_size, 0), s.have.assign(n, false), s.asked_host.assign(n, false);
                std::set<uint8_t> senders;
                for (const PlanChunk& p : s.plan) s.total += p.packed, senders.insert(p.owner);
                s.progress = s.planned = Clock::now();
                for (const uint8_t o : senders) s.heard[o] = s.progress;
                state_size = static_cast<uint32_t>(s.total);
                log("every board's state at frame " + std::to_string(frame) + " coming in " + std::to_string(n) + " chunks (" +
                    std::to_string(s.total / 1024) + " KB) from " + std::to_string(senders.size()) + " players");
            } else if (frame == share_asked) { // (a helper's: its chunks of it, once its own state of that frame is taken)
                ShareOut& o = share_out;
                if (o.frame != frame) o = ShareOut{}, o.frame = frame;
                o.plan = std::move(plan), o.joiners = std::move(joiners), o.planned = true;
                share_send_helper();
            }
            break;
        }
        case kShareChunk: { // (the joiner: a chunk of its state)
            const uint64_t frame = r.u64();
            const uint32_t i = r.u32();
            std::vector<uint8_t> packed = r.bytes();
            if (r.ok()) share_chunk(frame, i, packed);
            break;
        }
        case kShareCant: { // (the joiner: a helper's chunks that differ from the host's: asked of the host)
            const uint64_t frame = r.u64();
            std::vector<uint32_t> chunks(r.u32());
            if (!r.ok() || chunks.size() > 4096) break;
            for (uint32_t& i : chunks) i = r.u32();
            if (r.ok() && share_in.on && frame == share_in.frame) share_ask(chunks);
            break;
        }
        case kShareWant: { // (the host: chunks a joiner hasn't had from its helpers)
            const uint64_t frame = r.u64();
            std::vector<uint32_t> chunks(r.u32());
            if (!r.ok() || chunks.size() > 4096) break;
            for (uint32_t& i : chunks) i = r.u32();
            if (!r.ok() || frame != share_out.frame) break;
            for (const uint32_t i : chunks)
                if (i < share_out.mine.size()) send_chunk(from, frame, i, share_out.mine[i].packed);
            break;
        }
        case kWantReport: { // (a joiner saw the game's error just after its join: a report of ours, the room's history in it)
            const uint64_t frame = r.u64();
            const std::string why = r.str();
            if (r.ok() && cb.report_wanted) cb.report_wanted(from, frame, why);
            break;
        }
        case kWantState: // (out of step, or a joiner watching fallen far behind: our boards' state wanted)
            if (from >= seats) break;
            log((peers[from].name.empty() ? "seat " + std::to_string(from + 1) : peers[from].name) + " asks for every board's state");
            peers[from].wants_state = true, peers[from].state_whole = true;
            if (cb.state_wanted) cb.state_wanted();
            break;
        case kWantBoard: { // (one board a PC: our own board's state at the end of a frame, for the asker's shadow of it)
            const uint64_t frame = r.u64();
            const bool whole = r.u8() != 0;
            if (!r.ok() || from >= seats) break;
            uint64_t& last = peers[from].board_wanted_last;
            if (last != ~0ull && frame <= last) break; // (its other copy: send_urgent)
            last = frame;
            if (cb.board_wanted) cb.board_wanted(from, frame, whole);
            break;
        }
        case kStatus: { // (its machine and how it plays: the overlay's)
            Session::Status s;
            s.platform = static_cast<Session::Status::Platform>(std::min<uint8_t>(r.u8(), 4));
            s.boards = static_cast<Session::Status::Boards>(std::min<uint8_t>(r.u8(), 2));
            s.net = static_cast<Session::Status::Net>(std::min<uint8_t>(r.u8(), 2));
            s.delay = static_cast<int16_t>(r.u16());
            s.auto_delay = r.u8() != 0;
            if (r.ok() && r.left() > 0) s.catch_up = static_cast<int8_t>(std::min<int>(r.u8(), 101) - 1);
            if (r.ok() && r.left() > 0) s.watching = r.u8() != 0;
            if (r.ok() && r.left() > 0) { // (the room timing plan's: its rollback room, its round trips)
                s.room = static_cast<int8_t>(static_cast<int>(r.u8()) - 1);
                s.floor = static_cast<int8_t>(r.u8());
                const uint8_t n = r.u8();
                for (uint8_t k = 0; k < n && r.ok(); ++k) {
                    const auto ms = static_cast<int16_t>(r.u16());
                    if (k < kMaxSeats) s.trips[k] = ms;
                }
                const uint8_t nl = r.left() > 0 ? r.u8() : 0;
                for (uint8_t k = 0; k < nl && r.ok(); ++k) {
                    const auto ms = static_cast<int16_t>(r.u16());
                    if (k < kMaxSeats) s.jitter[k] = ms;
                }
                if (r.ok() && r.left() > 0) s.relayed = r.u8();
            }
            Address relay_at;
            if (r.ok() && r.left() >= 6) relay_at.ip = r.u32(), relay_at.port = r.u16();
            if (!r.ok() || from >= seats) break;
            peers[from].relay_known = true;
            if (Peer& p = peers[from]; relay_at.ip && relay_at.port && !(p.relay_at == relay_at)) {
                // (its relay's address: another way to it, for our routes and for those the host tells of it)
                std::erase(p.candidates, p.relay_at);
                p.relay_at = relay_at;
                if (std::find(p.candidates.begin(), p.candidates.end(), relay_at) == p.candidates.end()) p.candidates.push_back(relay_at);
                permit(relay_at);
                detail(who_is(from) + " can be reached through its relay");
            }
            // (a joiner too slow to meet the room watching it, its seat kept: said here as it starts and ends, the
            // window's notices and seat list from SeatView)
            if (s.watching != peers[from].status.watching) {
                const std::string who = peers[from].name.empty() ? "seat " + std::to_string(from + 1) : peers[from].name;
                log(s.watching ? who + " is watching until their PC keeps up (the seat kept, the room plays on)"
                               : who + " stopped watching");
            }
            peers[from].status = s;
            break;
        }
        case kPlan: { // (the room timing plan: from the authority as this machine sees it; a later one from it replaces it)
            Session::Plan p;
            p.seq = r.u32();
            for (uint8_t s = 0; s < kMaxSeats; ++s) p.delay[s] = static_cast<int8_t>(r.u8()), p.offset[s] = static_cast<int8_t>(r.u8());
            if (!r.ok() || from >= seats) break;
            if (from != authority()) break; // (one from a machine that isn't the authority here (it changed meanwhile): not ours)
            if (plan_now && plan_now->seq >= p.seq && plan_from == from) break; // (an older one, or its other copy)
            plan_now = p, plan_from = from, plan_sent = std::max(plan_sent, p.seq);
            log("the room's timing plan " + std::to_string(p.seq) + " from seat " + std::to_string(from + 1) + ": " + plan_text(p));
            break;
        }
        case kAside: { // (it steps aside after this frame: its seat a joiner's from the next, kept for it; Session::step_aside)
            const uint64_t frame = r.u64();
            if (!r.ok() || from >= seats || !peers[from].present) break;
            Seat& c = cabinets[from];
            if (c.open && !c.until && c.from == frame + 1) break; // (its other copy: send_urgent)
            c = Seat{true, frame + 1, std::nullopt};
            events::add(events::Kind::idle, 0xFF, from, frame + 1);
            log((peers[from].name.empty() ? "seat " + std::to_string(from + 1) : peers[from].name) + " steps aside after frame " +
                std::to_string(frame) + ": too slow for the room, watching until their PC keeps up (the seat kept, idle)");
            expect_board(from, frame); // (one board: its board's state at that frame's end, as a parting's)
            if (cb.aside) cb.aside(from, frame);
            fill_open_to_mine();
            break;
        }
        case kParting: { // (it leaves after this frame, its board's state at its end to come: a shadow of it from it)
            const uint64_t frame = r.u64();
            if (!r.ok() || from >= seats) break;
            expect_board(from, frame);
            parting_seen[from] = true;
            const bool inputs_end = r.u8() == 1 && r.ok(); // (its inputs end at that frame: Impl::parting_at)
            parting_end[from] = inputs_end;
            if (cb.parting) cb.parting(from, frame, inputs_end);
            // (its inputs end there: its cabinet no player's from the next frame at once, as a step aside's (kAside), the
            // authority making its inputs of none and sending them on as anyone's. They waited for its goodbye (set_idle,
            // 20+ frames later): a spectator, given out frames only once every seat's are in, stood still ~0.5 s each time
            // a player left (net-cases g16o, 2026-12-02: 534 ms, kWatchLag frames before the parting))
            if (inputs_end && !cabinets[from].open) {
                cabinets[from] = Seat{true, frame + 1, std::nullopt};
                fill_open_to_mine();
            }
            break;
        }
        case kBoard: { // (its own board's state, as we asked)
            const uint64_t frame = r.u64();
            std::vector<uint8_t> state = r.bytes();
            if (!r.ok() || from >= seats) break;
            if (!boards_expected.erase({from, frame})) {
                log("a board's state from seat " + std::to_string(from + 1) + " at frame " + std::to_string(frame) + " not asked for: ignored");
                break;
            }
            if (cb.board) cb.board(from, frame, std::move(state));
            break;
        }
        case kBackup: { // (its own board's backup: the pages changed since its last, or whole)
            const uint64_t frame = r.u64();
            std::vector<uint8_t> backup = r.bytes();
            if (r.ok() && from < seats && cb.backup) cb.backup(from, frame, std::move(backup));
            break;
        }
        case kNode: { // (its own board's part of a link packet: tools::NodeCheck)
            const uint64_t seq = r.u64();
            std::vector<uint8_t> node = r.bytes();
            if (r.ok() && from < seats && cb.node) cb.node(from, seq, std::move(node));
            break;
        }
        case kWantBackup: // (ours whole next: it hasn't what the changes are from)
            if (from < seats && cb.backup_wanted) cb.backup_wanted(from);
            break;
        case kTake: { // (the authority) a player joined in progress takes its cabinet
            if (authority() != my_seat || from >= seats) break; // (it asks the authority again)
            if (cabinets[from].until) { // already handed over (asked again: the answer lost with a host that left)
                Writer w;
                w.u8(kTaken), w.u8(from), w.u64(*cabinets[from].until);
                send_reliable(from, w.out);
                break;
            }
            if (!cabinets[from].open) break;
            // (from the frame it asks for, if it asked for one: where a joiner still catching up will meet us, so
            // nobody waits for it; never earlier than our own choice, nor over a minute ahead)
            uint64_t asked = r.left() >= 8 ? r.u64() : 0;
            const uint64_t ours = streams[from].next() + kTakeMargin, here = streams[my_seat].next();
            // (with the joiner's frame and speed: the meeting worked out here too, from where the room really is. The
            // joiner's own guess is from the others' inputs it has, still behind the room while those sent as its state
            // was on its way come in: the room reached the frame first and waited for it, 0.6-1.4 s (2026-11-14, issue
            // 22's tests). Its time to us, and its speed varying, in the margin: half again and a second (a joiner measured
            // at 1.69x then averaged ~1.4x, another catching up on its PC: a tenth was 1.4 s short); the later of the two)
            if (asked && r.left() >= 12) {
                const uint64_t at = r.u64();
                // (the gain on the room as it goes, our own pace, not the game's: a joiner gaining on a slowed room is
                // slower than the game, and was given the latest frame allowed, ~40 s of watching, 2026-11-25)
                const double room = our_pace();
                const double rate = r.u32() / 1000.0, gain = rate - room;
                uint64_t meet = asked;
                if (gain >= 0.05 * kMeetGame && here > at) {
                    const double seconds = static_cast<double>(here - at) / gain;
                    meet = here + static_cast<uint64_t>((seconds * 1.5 + 1.0) * room);
                } else if (here > at) // (not gaining on us after all: as late as allowed (below), nobody waits)
                    meet = ours + kTakeAheadMost;
                log("seat " + std::to_string(from + 1) + " asks for its cabinet from frame " + std::to_string(asked) +
                    ", at frame " + std::to_string(at) + ", " + std::to_string(rate / kMeetGame).substr(0, 4) +
                    "x; we're at " + std::to_string(here) + ", " + std::to_string(room / kMeetGame).substr(0, 4) +
                    "x: from " + std::to_string(std::max(asked, meet)));
                asked = std::max(asked, meet);
                // (further off than we hand a cabinet over ahead: not yet, else it would be given at the limit and the
                // room wait there for it (2026-11-14: a joiner's guess 45 s, the room's 61 s, the room stood 4.3 s);
                // it asks again in kTakeRetry, nearer)
                if (asked > ours + kTakeAheadMost) {
                    log("seat " + std::to_string(from + 1) + "'s meeting too far off yet: not handed over");
                    break;
                }
            } else if (asked)
                log("seat " + std::to_string(from + 1) + " asks for its cabinet from frame " + std::to_string(asked) +
                    ", we're at " + std::to_string(here));
            // (a multiple of 32: rollback keeps every 32nd frame of each board, never thinned out within its window
            // (tools::rollback::kAlways), so every machine can read each board out as it was there once that frame is
            // settled, a joiner's frames settling last: copies of the boards made at the seat's frame, not whole backups
            // sent, tools::net_frame::JoinBases)
            const uint64_t chosen = asked > ours ? std::min(asked, ours + kTakeAheadMost) : ours;
            uint64_t x = (chosen + kSeatFrameEvery - 1) / kSeatFrameEvery * kSeatFrameEvery;
            // (tests: SPIKEOUT_TEST_SEAT_FRAME=SEAT:F, the authority's: seat SEAT (1-4) taken no sooner than frame F (a multiple
            // of 32), to take a cabinet at one moment of the game again and again: g10e's seat frame 1344, 2026-11-30; SEAT:F:G: only
            // a take from frame G on (a seat taken back, not the player's first take of it))
            if (static const char* v = std::getenv("SPIKEOUT_TEST_SEAT_FRAME"); v) {
                unsigned seat = 0;
                unsigned long long f = 0, since = 0;
                if (std::sscanf(v, "%u:%llu:%llu", &seat, &f, &since) >= 2 && seat == from + 1u && ours >= since) x = std::max<uint64_t>(x, f);
            }
            Writer w;
            w.u8(kTaken), w.u8(from), w.u64(x);
            send_all(w.out);
            taken(from, x);
            break;
        }
        case kPostpone: { // (the authority) a player won't reach the frame its cabinet is ours from: later, or cancelled
            const uint64_t old = r.u64(), asked = r.u64(), at = r.u64();
            const double rate = r.u32() / 1000.0;
            if (!r.ok() || from >= seats) break;
            const uint64_t here = streams[my_seat].next();
            Writer w;
            w.u8(kRetaken), w.u8(from), w.u64(old);
            // (only while the room is still well short of it (its inputs there not yet run anywhere: every machine within
            // a few frames of us), else it plays from there, late, as before)
            if (authority() != my_seat || !cabinets[from].until || *cabinets[from].until != old || here + kPostponeLead >= old) {
                log("seat " + std::to_string(from + 1) + " asks its cabinet's frame " + std::to_string(old) + " moved; we're at " +
                    std::to_string(here) + ": too near, not moved");
                w.u64(old);
                send_reliable(from, w.out);
                break;
            }
            const double room = our_pace(), gain = rate - room;
            const uint64_t ours = streams[from].next() + kTakeMargin;
            uint64_t x = 0; // (0: cancelled, the seat its player's to take again once gaining: watching meanwhile)
            if (asked && gain >= 0.05 * kMeetGame && here > at) {
                const double seconds = static_cast<double>(here - at) / gain;
                const uint64_t meet = std::max(asked, here + static_cast<uint64_t>((seconds * 1.5 + 1.0) * room));
                if (meet <= ours + kTakeAheadMost)
                    x = (std::max(meet, old + kSeatFrameEvery) + kSeatFrameEvery - 1) / kSeatFrameEvery * kSeatFrameEvery;
            }
            log("seat " + std::to_string(from + 1) + " won't reach its cabinet's frame " + std::to_string(old) + " (at " +
                std::to_string(at) + ", " + std::to_string(rate / kMeetGame).substr(0, 4) + "x; we're at " + std::to_string(here) +
                "): " + (x ? "from " + std::to_string(x) : std::string("not taken after all, watching")));
            w.u64(x);
            send_all(w.out);
            retaken(from, old, x);
            break;
        }
        case kRetaken: {
            const uint8_t s = r.u8();
            const uint64_t old = r.u64(), x = r.u64();
            if (r.ok() && s < seats) retaken(s, old, x);
            break;
        }
        case kTaken: {
            const uint8_t s = r.u8();
            const uint64_t x = r.u64();
            if (!r.ok() || s >= seats) break;
            // (tests: SPIKEOUT_TEST_TAKEN_LATE_MS=N, another's cabinet taken acted on N ms after it comes: the message
            // behind others on the way, past the frame it's taken from, as issue 24's tests had it once)
            static const int late_ms = std::getenv("SPIKEOUT_TEST_TAKEN_LATE_MS") ? std::atoi(std::getenv("SPIKEOUT_TEST_TAKEN_LATE_MS")) : 0;
            if (late_ms > 0 && s != my_seat) {
                taken_late.push_back({s, x, Clock::now() + std::chrono::milliseconds(late_ms)});
                break;
            }
            taken(s, x);
            break;
        }
        case kSuspect: {
            const uint8_t s = r.u8();
            if (!r.ok() || s >= seats || s == my_seat) break;
            Drop& d = drops[s];
            if (!d.suspected) d.since = Clock::now();
            d.suspected = true;
            Writer w;
            w.u8(kHave), w.u8(s), w.u64(streams[s].next());
            send_urgent(from, w.out);
            break;
        }
        case kHave: {
            const uint8_t s = r.u8();
            const uint64_t next = r.u64();
            if (r.ok() && s < seats) drops[s].answers[from] = next;
            break;
        }
        case kIdle: {
            const uint8_t s = r.u8();
            const uint64_t frame = r.u64();
            if (r.ok() && s < seats && s != my_seat) set_idle(s, frame);
            break;
        }
        case kHash: {
            const uint64_t frame = r.u64(), hash = r.u64();
            if (!r.ok()) break;
            if (auto it = my_hashes.find(frame); it != my_hashes.end()) {
                if (it->second != hash) {
                    if (cb.desync) cb.desync(from, frame);
                    out_of_step(from, frame);
                }
            } else {
                their_hashes[{frame, from}] = hash;
            }
            break;
        }
        case kCabinet:
            if (is_host && !started && from < seats && peers[from].present) {
                Peer& p = peers[from];
                p.eeprom = r.bytes();
                p.backup = r.bytes();
                p.cabinet = r.ok();
            }
            break;
        case kBye:
            if (!said_bye[from]) on_bye(from); // (its datagram may have come first)
            break;
        default: break;
        }
    }

    void on_inputs(uint8_t from, Peer& p, Reader& r) {
        const uint32_t their_time = r.u32(), echo = r.u32();
        const uint16_t held = r.u16();
        const auto sample = read_way(r, p.way);
        const uint8_t n = r.u8();
        if (!r.ok()) return;
        if (sample) p.line.on_echo(sample->first, sample->second, Clock::now()), p.echo_at = Clock::now();
        p.their_time = their_time, p.their_time_at = Clock::now();
        if (echo) p.rtt = static_cast<int>(now_ms() - echo) - held;
        for (uint8_t s = 0; s < n && s < kMaxSeats; ++s) p.acks[s] = r.u64();
        const uint8_t chunks = r.u8();
        for (uint8_t c = 0; c < chunks && r.ok(); ++c) {
            const uint8_t s = r.u8();
            const uint64_t first = r.u64();
            const uint8_t count = r.u8();
            if (!r.ok() || s >= seats || count * 4u > r.left()) return;
            events::add(events::Kind::inputs_in, from, s, first, count);
            const uint8_t* data = r.here();
            r.skip(count * 4u);
            if (watch_mode) { // (a spectator: kept, given out kWatchLag frames later: deliver_watched)
                Stream& st = streams[s];
                if (!st.known) st.known = true, st.first = first;
                for (uint8_t k = 0; k < count; ++k)
                    if (first + k == st.next()) {
                        InputBytes in;
                        std::memcpy(in.data(), data + 4 * k, 4);
                        st.frames.push_back(in);
                    }
                continue;
            }
            // (none kept before our game has started: a joiner's come before it even reads that it joined in progress, and
            // its streams start at the state's frame; unacknowledged, they come again. Joined in progress, the state not
            // here yet: its frame is where we start)
            if (!started || history_waits()) continue;
            // Our own: only a cabinet taken in progress, its frames before it was ours (none).
            if (s == my_seat && !late) continue;
            if (s == from && drops[s].suspected) continue; // (frozen while its drop is settled)
            Stream& st = streams[s];
            if (!st.known) st.known = true, st.first = first;
            for (uint8_t k = 0; k < count; ++k) {
                const uint64_t f = first + k;
                if (f != st.next()) continue;
                if (s == my_seat && mine_from && f >= *mine_from) break;
                InputBytes in;
                std::memcpy(in.data(), data + 4 * k, 4);
                st.frames.push_back(in);
                if (cb.input) cb.input(s, f, in);
            }
            settle_open(s);
            if (s == my_seat) flush_pending();
        }
        if (watch_mode) return deliver_watched();
        fill_open_to_mine(); // (a new authority's, catching up)
        // Anything new to pass on goes out soon; our acks too.
        for (uint8_t s = 0; s < kMaxSeats; ++s)
            if (peers[s].present) peers[s].inputs_due = true;
    }

    // ---- Drops ----

    // A player dropped: its cabinet no player's from `frame` (its inputs
    // none from there, made by the authority: Seat), free to be taken again.
    void set_idle(uint8_t s, uint64_t frame) {
        if (peers[s].dropped) return;
        // (its cabinet open already from an earlier frame (its parting's, kParting): from there still. The drop's frame is
        // the furthest any machine has of its inputs, the authority's none since the parting among them: started again
        // from there, the frames between the authority's last and it were never made, and a spectator stood 0.5 s
        // (net-cases g16o, 2026-12-02: open from 5031, dropped "from 5063", made to 5055))
        const Seat& was = cabinets[s];
        if (parting_end[s] && was.open && !was.until && was.from <= frame) frame = was.from;
        const bool was_ours = started && is_host && host_seat == my_seat;
        peers[s].connected = false, peers[s].dropped = true;
        events::add(events::Kind::idle, 0xFF, s, frame);
        drops[s].suspected = true;
        const bool silent = !said_bye[s] && !parting_seen[s] && !parting_end[s];
        lost_at[s] = silent ? Clock::now() : Clock::time_point{};
        cabinets[s] = Seat{true, frame, std::nullopt, !parting_end[s]};
        log((peers[s].name.empty() ? "seat " + std::to_string(s + 1) : peers[s].name) + " dropped: idle from frame " +
            std::to_string(frame) +
            (drops[s].since == Clock::time_point{} ? std::string() : " (" + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - drops[s].since).count()) + " ms after it went quiet here)"));
        if (cb.idle) cb.idle(s, frame);
        // The seat free again (a new player may join it): this player is gone.
        Peer& p = peers[s];
        gone_name[s] = p.name, gone_country[s] = p.country;
        gone_from[s] = p.candidates, gone_from[s].push_back(p.address), gone_until[s] = Clock::now() + std::chrono::seconds(10);
        p = Peer{};
        p.dropped = true; // (its datagrams, if any still come, ignored; a new player resets it)
        drops[s] = Drop{};
        fill_open_to_mine();
        // The host gone from a game in progress: the room goes on, hosted by
        // the lowest seat still connected (the authority, the same on every
        // machine): it lets players in (welcome, roster, the start, the
        // boards' state), and is found on the networks (beacons) and the lobby
        // (the frontend, Session::hosting).
        // A player joining the game in progress, not started yet (its boards' state still to come from the host gone):
        // the next host followed and asked for it (any machine answers kWantState); none of the game's start had come
        // yet (no late_start): nothing to join from, left saying why, rather than waiting for good (net-cases g11e)
        if (!started && late && !watch_mode && !is_host && s == host_seat) {
            host_seat = authority();
            if (late_start && host_seat != my_seat && host_seat < seats) {
                want_state = false;
                log("the host left while we joined: asking " +
                    (peers[host_seat].name.empty() ? "seat " + std::to_string(host_seat + 1) : peers[host_seat].name) +
                    ", the room's host now, for every board's state");
                Writer w;
                w.u8(kWantState);
                send_reliable(host_seat, w.out);
            } else if (!room_closed) {
                room_closed = true;
                log("the host left before the game came: can't join this time (the host closed the room)");
            }
            return;
        }
        if (started && s == host_seat) {
            host_seat = authority();
            if (host_seat == my_seat) {
                is_host = true;
                targets_asked = Clock::time_point{}; // (the networks to announce it on, at once)
                if (silent && hold_alone && nobody_else()) {
                    // Silent, and nobody else left here: our own connection as likely as the host's (issue 52). The game
                    // stands still (Session::held) while the frontend asks the lobby whether the room goes on without
                    // us; until then no room of ours is announced, nor its spectators taken from it.
                    const Session::Lost l = lost_with(s);
                    lost_all = l;
                    owner.lost_ = true, owner.held_ = true;
                    log("lost the connection to " + (l.several ? std::string("everyone in the room") : l.who) +
                        ": the game stands still while the room is looked for");
                } else {
                    adopt_watchers();
                    log("the host left: this machine hosts the room now (port " + std::to_string(socket.port()) + ")");
                }
            } else {
                log("the host left: " + (peers[host_seat].name.empty() ? "seat " + std::to_string(host_seat + 1) : peers[host_seat].name) +
                    " hosts the room now");
            }
        }
        // Our own room's last player gone silent: theirs or ours, the lobby asked (Session::lost), the game going on.
        if (was_ours && silent && hold_alone && !lost_all && nobody_else() && !watcher_heard()) {
            Session::Lost l = lost_with(s);
            l.ours = true;
            lost_all = l;
            owner.lost_ = true;
            log("lost the connection to " + (l.several ? std::string("everyone in the room") : l.who) +
                ": the lobby asked whether the room goes on without us");
        }
    }

    // Who went as seat `s` did, the last one heard (Session::Lost).
    Session::Lost lost_with(uint8_t s) const {
        Session::Lost l;
        l.who = gone_name[s].empty() ? "seat " + std::to_string(s + 1) : gone_name[s];
        for (uint8_t o = 0; o < seats; ++o)
            if (o != s && o != my_seat &&
                ((peers[o].present && !peers[o].dropped && !said_bye[o]) ||
                 (lost_at[o] != Clock::time_point{} && Clock::now() - lost_at[o] < std::chrono::seconds(5))))
                l.several = true;
        return l;
    }

    // (a spectator heard just now: our own connection works)
    bool watcher_heard() const {
        for (const Watcher& w : watchers)
            if (w.present && Clock::now() - w.heard < std::chrono::seconds(2)) return true;
        return false;
    }

    // (no other player heard from: none present but those going silent too)
    bool nobody_else() const {
        for (uint8_t o = 0; o < seats; ++o)
            if (o != my_seat && peers[o].present && peers[o].connected && !peers[o].dropped && !drops[o].suspected) return false;
        return true;
    }

    // A cabinet a player has from frame `x` (taken in a game in progress).
    void taken(uint8_t s, uint64_t x) {
        if (cabinets[s].until) return;
        cabinets[s].until = x;
        events::add(events::Kind::taken, 0xFF, s, x);
        log("seat " + std::to_string(s + 1) + " taken from frame " + std::to_string(x));
        if (s == my_seat) {
            mine_from = x;
            stepped = false;
            take_wanted = false;
            pending_local.erase(pending_local.begin(), pending_local.lower_bound(x)); // (kept before it was known: not ours)
            flush_pending();
        }
        fill_open_to_mine();
        if (cb.taken) cb.taken(s, x);
    }

    // A seat's frame moved later (kRetaken: `old` the frame it had, `x` the new; x <= old: the move refused, too near):
    // the authority fills its cabinet to x as an open one's, its player's inputs from x.
    void retaken(uint8_t s, uint64_t old, uint64_t x) {
        if (s == my_seat) postpone_pending = false;
        if (x == 0 && cabinets[s].until && *cabinets[s].until == old) { // (cancelled: the seat a joiner's again, watching)
            cabinets[s].until.reset();
            log("seat " + std::to_string(s + 1) + "'s cabinet not taken after all (frame " + std::to_string(old) +
                "): its player not gaining on the room, watching until their PC keeps up (the seat kept)");
            if (s == my_seat) late = true, mine_from.reset(), take_wanted = false, take_cancelled = true;
            fill_open_to_mine();
            if (cb.untaken) cb.untaken(s);
            return;
        }
        if (!cabinets[s].until || *cabinets[s].until != old || x <= old) {
            if (s == my_seat) {
                if (x <= old) log("our cabinet's frame not moved (the room too near it): ours from frame " + std::to_string(old));
                flush_pending();
            }
            return;
        }
        cabinets[s].until = x;
        events::add(events::Kind::taken, 0xFF, s, x);
        log("seat " + std::to_string(s + 1) + "'s cabinet moved from frame " + std::to_string(old) + " to " + std::to_string(x) +
            ": its player still catching up (the room plays on)");
        if (s == my_seat) {
            mine_from = x;
            pending_local.erase(pending_local.begin(), pending_local.lower_bound(x)); // (not ours now: the authority's fills)
            flush_pending();
        }
        fill_open_to_mine();
        if (cb.taken) cb.taken(s, x); // (every machine: its hold and its copies as a seat taken from x)
    }

    // Stepped aside (step 7), our own inputs given to aside_after: from here a joiner of our own seat, as one joined in
    // progress before its cabinet is taken (late, no mine_from): the authority fills our cabinet from the next frame (we
    // take those as anyone's), our own inputs kept until it is ours again (kTake, kTaken), the seat kept for us.
    void become_joiner() {
        if (!aside_after) return;
        aside_after.reset();
        late = true, mine_from.reset(), take_wanted = false;
        if (!history_from) history_from = streams[my_seat].first; // (our streams go on as they are: none waits for a state)
        log("stepped aside: watching from here, our cabinet idle and kept for us");
    }

    // Our cabinet, asked of the authority (not ourselves: one moment with
    // no one else connected; asked again once someone is).
    void ask_take(Clock::time_point now) {
        const uint8_t a = authority();
        take_asked = a, take_sent = now;
        if (a == my_seat || a >= seats) return;
        Writer w;
        w.u8(kTake);
        if (take_at) { // (the frame we'll have caught up by: none, the authority's choice)
            w.u64(take_at);
            if (take_frame && take_rate > 0) { // (where we are now, by our speed (asked again later: moved on), and it)
                const double since = std::chrono::duration<double>(now - take_measured).count();
                w.u64(take_frame + static_cast<uint64_t>(take_rate * since));
                w.u32(static_cast<uint32_t>(take_rate * 1000.0));
            }
        }
        send_reliable(a, w.out);
    }

    // Our boards differ from the authority's: ask it for its state.
    void out_of_step(uint8_t from, uint64_t key) {
        if (is_host || from != authority() || want_state || !started) return;
        if (state_at && key / kMaxSeats <= *state_at) return; // (before the state we run on from)
        want_state = true;
        log("out of step with " + (peers[from].name.empty() ? "the host" : peers[from].name) + ": asking for its boards");
        Writer w;
        w.u8(kWantState);
        send_reliable(from, w.out);
    }

    // Who makes the empty cabinets' inputs, settles drops and hands cabinets
    // over: the room's host while it's there; else the lowest seat still
    // connected, leaving out a player who joined the game in progress and
    // hasn't its cabinet yet (it isn't running the game with the others).
    uint8_t authority() const {
        auto connected = [&](uint8_t s) {
            return !parting_seen[s] && (s == my_seat || (peers[s].present && peers[s].connected && !drops[s].suspected));
        };
        // (a seat playing now: not open (empty, a joiner's, or one stepped aside, until its stream has reached the frame
        // it was handed over at: settle_open, the same point on every machine). A host stepped aside (step 7) is too slow
        // to fill the empty cabinets or hand them over, and asks the authority for its own back; given it back, it was
        // the authority again at once while its frames to that one were still nobody's to fill: every machine waited for
        // good, 2026-11-26, issue22.ps1 -SlowWho host. Was `open && !until`: a joiner taken counted as playing early too)
        if (host_seat < seats && connected(host_seat) && !cabinets[host_seat].open) return host_seat;
        for (uint8_t s = 0; s < seats; ++s)
            if (connected(s) && !cabinets[s].open) return s;
        return my_seat;
    }
    // A seat's stream past the frame it was handed over at (kTaken's): its player's from there, not open, here as on the
    // authority (fill_open) and every other machine.
    void settle_open(uint8_t s) {
        Seat& c = cabinets[s];
        if (c.open && c.until && streams[s].known && streams[s].next() >= *c.until) c.open = false;
    }

    // (a joiner or spectator: how much of the coming state the host's channel holds: in order, and the pieces beyond a gap)
    std::size_t state_received() const {
        if (host_seat >= kMaxSeats) return 0;
        const Reliable& rel = peers[host_seat].rel;
        std::size_t bytes = rel.assembling.size();
        for (const auto& [seq, piece] : rel.early) bytes += piece.second.size();
        return state_size ? std::min<std::size_t>(bytes, state_size) : bytes;
    }
    // A spectator let in, the game not here yet: how far it has come, every 15 s (nothing at all said why it waited,
    // issue #9).
    void watch_wait_told(Clock::time_point now) {
        if (late && !started && now - watch_told >= std::chrono::seconds(15)) {
            watch_told = now;
            const auto waited = std::chrono::duration_cast<std::chrono::seconds>(now - watch_since).count();
            log("still waiting for the game from the host after " + std::to_string(waited) + " s: " +
                std::to_string(state_received() / 1024) + " KB of " +
                (state_size ? std::to_string(state_size / 1024) + " KB" : std::string("its size not told yet")) +
                (state_received() == 0 ? " (nothing has come: the host's machine may be slow to send it, or its network blocks it)" : ""));
        }
    }
    void check_drops() {
        const auto now = Clock::now();
        // (an empty seat's inputs are the authority's to make: its machine quiet, those seats quiet too, rollback's long
        // window going on over them as over its own seat. Else every machine waited for them until the drop: 2.6 s when a
        // host vanished, net-cases g20e, 2026-11-27)
        const uint8_t auth = authority();
        const bool auth_quiet = auth < seats && auth != my_seat && peers[auth].present && !peers[auth].dropped && now - peers[auth].heard > kQuietAfter;
        for (uint8_t s = 0; s < seats; ++s) { // (quiet or heard again: told as it changes)
            Peer& p = peers[s];
            const bool quiet = (s != my_seat && p.present && !p.dropped && now - p.heard > kQuietAfter) ||
                               (s != my_seat && !p.present && cabinets[s].open && auth_quiet);
            if (quiet != quiet_told[s]) {
                quiet_told[s] = quiet;
                if (cb.quiet) cb.quiet(s, quiet);
            }
        }
        for (uint8_t s = 0; s < seats; ++s) {
            Peer& p = peers[s];
            if (s == my_seat || !p.present || p.dropped) continue;
            // (a joiner still taking in every board's state: a slow line's or relay's acknowledgements can lag)
            // (heard: any datagram from it, its session's thread's, which goes on while its game stalls; a game going
            // on: a second of silence)
            const auto quiet = state_left(p) > 0 ? kDropAfter * 5 : started ? kDropInGame : kDropAfter;
            if (now - p.heard > quiet && !drops[s].suspected) {
                drops[s].suspected = true, drops[s].since = now; // (its inputs frozen here)
                const auto ms = [&](Clock::time_point t) { return std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(now - t).count()); };
                const std::string who = p.name.empty() ? "seat " + std::to_string(s + 1) : p.name;
                if (said_bye[s]) { // (a goodbye: its "heard" set long ago on purpose, so it goes now; not hours of silence)
                    log(who + " said goodbye: its cabinet let go");
                    continue;
                }
                log(who + " isn't answering (heard " + ms(p.heard) +
                    " ms ago; our inputs to it " + ms(p.inputs_sent) + " ms ago, " + std::to_string(p.rel.out.size()) +
                    " reliable pieces waiting; " + std::to_string(datagrams_in) + " datagrams in, " + std::to_string(send_failures) +
                    " sends failed, in all" + (send_errors.empty() ? "" : ": system errors " + send_errors_text()) + ")");
            }
        }
        if (authority() != my_seat) return;
        for (uint8_t s = 0; s < seats; ++s) {
            Drop& d = drops[s];
            if (s == my_seat || !peers[s].present || !d.suspected || d.announced) continue;
            if (d.asked_by != my_seat) { // ask the others how far they have its inputs
                d.asked_by = my_seat;
                d.answers.clear(), d.asked.clear();
                for (uint8_t o = 0; o < seats; ++o)
                    if (o != s && peers[o].present) d.asked.insert(o); // (those send_all_urgent reaches)
                Writer w;
                w.u8(kSuspect), w.u8(s);
                send_all_urgent(w.out, s);
            }
            uint64_t x = streams[s].next();
            bool all = true;
            std::string waiting; // (who hasn't answered: said once a second while the drop waits, for reports)
            std::vector<uint8_t> unanswered;
            for (uint8_t o = 0; o < seats; ++o) {
                if (o == my_seat || o == s || !peers[o].present || peers[o].dropped || drops[o].suspected) continue;
                const auto it = d.answers.find(o);
                if (it == d.answers.end()) all = false, waiting += " seat " + std::to_string(o + 1), unanswered.push_back(o);
                else x = std::max(x, it->second);
            }
            for (const uint8_t o : unanswered) // (one joined since the question went: asked now, not at the next second's asking
                if (d.asked.insert(o).second) { // again: a host leaving as a player joined held every machine 1 s, net-cases g21o, 2026-11-28)
                    Writer w;
                    w.u8(kSuspect), w.u8(s);
                    send_urgent(o, w.out);
                }
            if (!all || streams[s].next() < x) { // (still to hear, or the frames still to come)
                const auto now_said = Clock::now();
                if (now_said - d.said >= std::chrono::seconds(1)) {
                    d.said = now_said;
                    // (asked again, those who haven't answered: the question went once, at the drop's start, so a
                    // player joined since was never asked and one whose answer was lost never asked again, and the
                    // drop waited for them for good: issue 22's tests, 2026-11-14, a room stood 18-46 s)
                    for (const uint8_t o : unanswered) {
                        Writer w;
                        w.u8(kSuspect), w.u8(s);
                        send_urgent(o, w.out);
                    }
                    log("seat " + std::to_string(s + 1) + "'s drop waits: " +
                        (!all ? "no answer yet from" + waiting : "its frames to " + std::to_string(x) + " (here to " +
                                                                     std::to_string(streams[s].next()) + ")"));
                }
                continue;
            }
            d.announced = true;
            Writer w;
            w.u8(kIdle), w.u8(s), w.u64(x);
            send_all_urgent(w.out, s);
            set_idle(s, x);
        }
    }

    // ---- The loop ----

    void begin(const StartInfo& info) {
        start_info = info;
        started = true;
        events::add(events::Kind::started, 0xFF, info.my_seat, info.seats, info.state_frame ? *info.state_frame : 0);
        owner.started_ = true;
        log("the game starts: " + std::to_string(info.seats) + " cabinets" + (info.state_frame ? " (joined in progress)" : ""));
        if (cb.started) cb.started(info);
    }

    void run() {
        while (!stop) {
            socket.wait(1);
            // The networks this machine is on, asked of the system now and then,
            // outside the lock (it takes milliseconds: a board would wait for it).
            if (is_host && Clock::now() - targets_asked > std::chrono::seconds(5)) {
                auto targets = broadcast_addresses(kDiscoveryPort);
                std::lock_guard guard(lock);
                beacon_targets = std::move(targets);
                targets_asked = Clock::now();
            }
            std::lock_guard guard(lock);
            // (at most ~10 ms of reading a turn, then the rest of the turn: acknowledgements, paces, sends. Draining until
            // nothing was left, a joiner taking a state from two players at once read for seconds, acknowledged nothing,
            // and both senders' windows stood full, 2026-11-24)
            const auto read_from = Clock::now();
            std::size_t read = 0;
            // (tests: SPIKEOUT_TEST_LATENCY_IN=MS, what comes held that long too: with SPIKEOUT_TEST_LATENCY a link far
            // both ways, as real ones are. Held one way only, the far player's inputs came the whole round trip late
            // while the room's timing plan (half a round trip each way, docs/room-timing.md) gave it half that: net-cases
            // g24o rolled back 372 times, 2026-11-28)
            // (now the download of the simulated line, src/net/test_line.hpp, its speed and queue too)
            while (auto d = socket.receive()) {
                ++datagrams_in, ++read;
                if (test_line.deaf_to > 0) { // (tests: this machine's internet gone, TestLine::deaf_from)
                    const double t = std::chrono::duration<double>(Clock::now() - cuts_from).count();
                    if (t >= test_line.deaf_from && t < test_line.deaf_to) continue;
                }
                traffic::received.fetch_add(d->data.size() + 28, std::memory_order_relaxed);
                if (line_down.any()) {
                    if (const auto due = line_down.pass(d->data.size(), Clock::now())) held_in.push_back({*due, std::move(*d)});
                } else
                    received(*d);
                if ((read & 31) == 0 && Clock::now() - read_from > std::chrono::milliseconds(10)) break;
            }
            while (!held_in.empty() && held_in.front().due <= Clock::now()) {
                UdpSocket::Datagram d = std::move(held_in.front().d);
                held_in.pop_front();
                received(d);
            }
            static const bool loop_log = std::getenv("SPIKEOUT_PACE_LOG") != nullptr; // (tests: a turn's reading held long)
            if (loop_log && Clock::now() - read_from > std::chrono::milliseconds(300))
                log("network turn: " + std::to_string(read) + " datagrams read in " +
                    std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - read_from).count()) + " ms");
            const auto now = Clock::now();
            send_held(now); // (tests: SPIKEOUT_TEST_LATENCY's, due)
            if (lost_all && lost_all->ours && (!nobody_else() || watcher_heard())) { // (someone back: the room goes on as it was)
                lost_all.reset();
                owner.lost_ = false, owner.held_ = false;
                log("heard from the room again: it goes on here");
            }
            if (is_host && !leaving && !lost_all && now - last_beacon > kBeaconEvery) beacon(now);
            if (waiting_to_join() && now - last_join > kJoinRetry) ask_to_join(now);
            // Routers opened to players joining, our address asked of STUN, the relay kept.
            if (!punches.empty() && now - last_punch > std::chrono::milliseconds(200)) {
                last_punch = now;
                std::erase_if(punches, [&](const Punch& p) { return now > p.until; });
                const Writer w = header(kPunch, session, my_seat);
                for (const Punch& p : punches)
                    for (const Address& a : p.to) send(a, w);
            }
            if (stun_server && !public_address && stun_tries < 10 && now - stun_sent > std::chrono::milliseconds(300)) {
                ++stun_tries;
                stun_sent = now;
                stun_id = stun::new_transaction();
                socket.send_to(*stun_server, stun::binding_request(stun_id));
            }
            if (turn) turn->tick(turn_send());
            if (watch_mode) { // (a spectator: the host only; gone quiet, or gone and no new host greeting us: it ends)
                if (my_watch != kNoSeat && !leaving) {
                    Peer& h = peers[host_seat];
                    if (now - watch_acked >= std::chrono::milliseconds(50)) send_watch_acks();
                    pump_reliable(host_seat, h);
                    if (watch_one_board) watch_punch(now);
                    watch_wait_told(now);
                    if (!room_closed && now - h.heard > kDropAfter + std::chrono::seconds(7)) {
                        room_closed = true;
                        log("the host isn't answering: watching ended");
                    }
                } else if (leaving && my_watch != kNoSeat) {
                    pump_reliable(host_seat, peers[host_seat]);
                }
                continue;
            }
            if (is_host && !leaving) serve_watchers(now);
            if (my_seat != kNoSeat && !leaving) routes(now); // (a route lost: its others tested)
            if (started && !leaving) check_drops();
            if (my_seat != kNoSeat && !leaving && my_status != Session::Status{} && now - status_sent > kStatusEvery) send_status();
            if (take_wanted && !mine_from && !leaving && (authority() != take_asked || now - take_sent > kTakeRetry))
                ask_take(now);
            for (auto it = taken_late.begin(); it != taken_late.end();) // (tests: a cabinet's taking acted on late)
                if (now >= it->due) {
                    const TakenLate t = *it;
                    it = taken_late.erase(it);
                    taken(t.seat, t.frame);
                } else
                    ++it;
            // (before the start, a host gone quiet: the room is gone. Not one that said goodbye: a game in progress goes on
            // without it, and a joiner follows the room's next host once the others have dropped it (drop's path, "the
            // host left while we joined"). Its goodbye cleared its time heard, so this closed the room at once, before
            // that: the joiner gone, net-cases g21e, 2026-11-28)
            if (!started && !is_host && my_seat != kNoSeat && !room_closed && peers[host_seat].present && !said_bye[host_seat] &&
                now - peers[host_seat].heard > kDropAfter) {
                room_closed = true;
                log("the host isn't answering: the room is closed (seat " + std::to_string(host_seat + 1) + ", quiet " +
                    std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(now - peers[host_seat].heard).count()) + " ms)");
            }
            if (is_host && !started) // before the start, a player gone quiet frees the seat
                for (uint8_t s = 1; s < seats; ++s)
                    if (peers[s].present && now - peers[s].heard > kDropAfter) {
                        log(peers[s].name + " left");
                        peers[s] = Peer{};
                        send_all(roster_message());
                    }
            pace_uplink(now);
            share_check(now); // (a joiner's chunks not come: asked of the host)
            for (uint8_t s = 0; s < kMaxSeats; ++s) {
                Peer& p = peers[s];
                if (s == my_seat || !p.present || p.dropped) continue;
                if (leaving) { // (gone: nothing more but the goodbye, Session::leave; a goodbye lost, quiet: dropped in 3 s)
                    continue;
                }
                if ((p.inputs_due || inputs_pending(s, p)) && now - p.inputs_sent >= kInputResend) send_inputs(s, p);
                else if (now - p.inputs_sent >= kKeepAlive) send_inputs(s, p);
                pace(p, now);
                // (its own pace, and with the old pace the uplink's for every player together; each new pace sees our
                // uplink's queue itself, in every player's delay)
                pump_reliable(s, p, &p.pace, old_pace() ? &uplink : nullptr);
            }
            if (!is_host && !leaving) pump_spectators(now); // (a player's backups to spectators on one board: last)
            if (!is_host && !started && my_seat == kNoSeat && leaving) break;
        }
    }

    std::vector<Address> my_candidates() const {
        std::vector<Address> out;
        // Tests: SPIKEOUT_TEST_RELAY_ONLY=1 offers only our relay address
        // (two machines on one network would otherwise never use it).
        static const bool relay_only = std::getenv("SPIKEOUT_TEST_RELAY_ONLY") != nullptr;
        if (relay_only) {
            if (turn && turn->relayed()) out.push_back(*turn->relayed());
            return out;
        }
        for (uint32_t ip : local_addresses()) out.push_back({ip, socket.port()});
        if (public_address) out.push_back(*public_address);
        if (turn && turn->relayed()) out.push_back(*turn->relayed());
        return out;
    }

    void beacon(Clock::time_point now) {
        last_beacon = now;
        Writer w = header(kBeacon, session, my_seat);
        uint8_t taken = 1; // (ours, and the players present)
        for (uint8_t s = 0; s < seats; ++s) taken = static_cast<uint8_t>(taken + (s != my_seat && peers[s].present ? 1 : 0));
        w.u64(build), w.str(game_name), w.u8(seats), w.u8(taken), w.u8(started ? 1 : 0), w.u16(socket.port());
        w.u8(static_cast<uint8_t>(watcher_count()));
        w.u8(stage), w.u8(area); // (the game's stage and area, Session::set_stage: shown in the list)
        w.u8(difficulty);        // (the room's difficulty + 1, Session::set_difficulty: release 6; older builds stop before it)
        in_beacon = true;
        for (const Address& a : beacon_targets) send(a, w);
        in_beacon = false;
        const bool was = announcing.failing();
        announcing.round(std::any_of(beacon_targets.begin(), beacon_targets.end(), [](const Address& a) { return !a.loopback(); }));
        if (announcing.failing() != was)
            detail(was ? "the room's announcements get out again" : "the room's announcements reach no one on this network");
    }
    // The host leaving: off the lists (kClosed; said several times, as the goodbye).
    void say_closed() {
        if (!is_host) return;
        Writer w = header(kClosed, session, my_seat);
        w.u16(socket.port());
        for (const Address& a : beacon_targets) send(a, w);
    }

    // This session's player, told to the host with each join (a join asked
    // again isn't taken for another player). One a session, not a process:
    // tests run several players in one.
    uint64_t player_id() { return my_player; }
    const uint64_t room_key = uint64_t{std::random_device{}()} << 32 ^ std::random_device{}(); // (Session::room_key)
    const uint64_t my_player = std::random_device{}() * 0x9E3779B97F4A7C15ull ^ std::random_device{}() ^
                            static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());

    bool open() {
        if (socket.is_open()) return true; // (opened to find our addresses first: Session::listen)
        if (!socket.open(0)) return false;
        thread = std::thread([this] { run(); });
        return true;
    }
};

// ---- Discovery ----

bool Discovery::open() { return socket_.open(kDiscoveryPort, true); }

void Discovery::closed(uint64_t session, uint16_t port) {
    closed_[{session, port}] = Clock::now();
    if (const auto it = games_.find(session); it != games_.end() && it->second.info.host.port == port) games_.erase(it);
}

std::vector<GameInfo> Discovery::poll() {
    const auto now = Clock::now();
    while (auto d = socket_.receive()) {
        Reader r(d->data.data(), d->data.size());
        if (r.u8() != 'S' || r.u8() != 'K' || r.u8() != kProtocol) continue;
        const uint8_t type = r.u8();
        if (type != kBeacon && type != kClosed) continue;
        GameInfo g;
        g.session = r.u64();
        r.u8(); // (seat)
        if (type == kClosed) {
            const uint16_t port = r.u16();
            if (r.ok()) closed(g.session, port);
            continue;
        }
        g.build = r.u64();
        g.name = r.str();
        g.seats = r.u8(), g.taken = r.u8(), g.started = r.u8() != 0;
        const uint16_t port = r.u16();
        if (!r.ok() || closed_.contains({g.session, port})) continue; // (closed: a beacon from before, come after)
        g.watchers = r.left() ? r.u8() : 0;
        g.stage = r.left() ? r.u8() : 0;
        g.area = r.left() ? r.u8() : 0;
        g.difficulty = r.left() ? r.u8() : 0;
        g.host = {d->from.ip, port};
        // The same game heard on several networks (this machine's loopback
        // and its LAN): keep one address, preferring loopback. (At the same port: the room's next host, on another
        // machine, isn't at the last one's address here.)
        auto it = games_.find(g.session);
        if (it != games_.end() && it->second.info.host.loopback() && !g.host.loopback() && it->second.info.host.port == port) g.host = it->second.info.host;
        games_[g.session] = {g, now};
    }
    std::erase_if(closed_, [&](const auto& c) { return now - c.second > std::chrono::seconds(10); });
    std::vector<GameInfo> out;
    for (auto it = games_.begin(); it != games_.end();) {
        if (now - it->second.at > std::chrono::seconds(3)) {
            it = games_.erase(it);
        } else {
            out.push_back(it->second.info);
            ++it;
        }
    }
    return out;
}

// ---- Session ----

Session::Session(Callbacks callbacks, uint64_t build) : impl_(std::make_unique<Impl>(*this, std::move(callbacks), build)) {}

void Session::set_test_line(const TestLine& line) {
    std::lock_guard guard(impl_->lock);
    impl_->set_line(line);
    impl_->cuts_from = impl_->epoch; // (a bench's: from its own start)
}

Session::~Session() {
    leave();
    impl_->stop = true;
    if (impl_->thread.joinable()) impl_->thread.join();
}

bool Session::host(const std::string& name, uint8_t seats) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    m.is_host = true;
    m.game_name = m.my_name = name;
    m.seats = std::clamp<uint8_t>(seats, 2, kMaxSeats);
    m.my_seat = 0;
    std::mt19937_64 rng(std::random_device{}() ^ static_cast<uint64_t>(Clock::now().time_since_epoch().count()));
    m.session = rng() | 1;
    if (!m.open()) {
        error_ = m.socket.error();
        return false;
    }
    return true;
}

bool Session::join(const GameInfo& game, const std::string& name) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (game.build != m.build) {
        error_ = "a different game or build";
        return false;
    }
    m.is_host = false;
    m.game_name = game.name;
    m.my_name = name;
    m.session = game.session;
    m.seats = game.seats;
    m.host_address = game.host.ip || game.candidates.empty() ? game.host : game.candidates.front();
    m.host_candidates = game.candidates;
    for (const Address& a : game.candidates) m.permit(a);
    if (!m.open()) {
        error_ = m.socket.error();
        return false;
    }
    m.joining = true;
    return true;
}

bool Session::listen() {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (!m.open()) {
        error_ = m.socket.error();
        return false;
    }
    return true;
}

uint16_t Session::port() const { return impl_->socket.port(); }

uint64_t Session::session_id() const {
    std::lock_guard guard(impl_->lock);
    return impl_->session;
}

std::vector<std::string> Session::players() const {
    const Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    std::vector<std::string> out;
    for (uint8_t s = 0; s < m.seats; ++s)
        out.push_back(s == m.my_seat ? m.my_name : m.peers[s].present ? m.peers[s].name : std::string());
    return out;
}

bool Session::all_seats_taken() const {
    const Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (m.my_seat == kNoSeat) return false;
    for (uint8_t s = 0; s < m.seats; ++s)
        if (s != m.my_seat && (!m.peers[s].present || (m.is_host && !m.peers[s].cabinet))) return false;
    return true;
}

std::size_t Session::ready_players() const {
    const Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    std::size_t n = 1;
    while (n < m.seats && m.peers[n].present && m.peers[n].cabinet) ++n;
    return n;
}

void Session::set_cabinet(std::vector<uint8_t> eeprom, std::vector<uint8_t> backup) {
    std::lock_guard guard(impl_->lock);
    impl_->my_eeprom = std::move(eeprom);
    impl_->my_backup = std::move(backup);
}

std::pair<std::vector<uint8_t>, std::vector<uint8_t>> Session::cabinet() const {
    std::lock_guard guard(impl_->lock);
    return {impl_->my_eeprom, impl_->my_backup};
}

void Session::hold_when_alone(bool on) {
    std::lock_guard guard(impl_->lock);
    impl_->hold_alone = on;
}

std::optional<Session::Lost> Session::lost() const {
    std::lock_guard guard(impl_->lock);
    return impl_->lost_all;
}

void Session::go_on() {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (!m.lost_all) return;
    const bool ours = m.lost_all->ours;
    m.lost_all.reset();
    if (!ours) m.adopt_watchers();
    m.log(std::string("going on without them: this machine ") + (ours ? "still hosts" : "hosts") + " the room" + (ours ? "" : " now") +
          " (port " + std::to_string(m.socket.port()) + ")");
    lost_ = false, held_ = false;
}

void Session::stand_still() {
    std::lock_guard guard(impl_->lock);
    if (impl_->lost_all) held_ = true;
}

uint64_t Session::room_key() const { return impl_->room_key; }

std::string Session::refused() const {
    std::lock_guard guard(impl_->lock);
    return impl_->refused;
}

void Session::set_country(const std::string& country) {
    std::lock_guard guard(impl_->lock);
    impl_->my_country = two_letters(country);
}

void Session::set_status(const Status& status) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (status == m.my_status) return;
    m.my_status = status;
    if (m.my_seat != kNoSeat && !m.leaving) m.send_status(); // (changed: at once; else with the next repeat)
}

std::string Session::game_name() const {
    std::lock_guard guard(impl_->lock);
    return impl_->game_name;
}

void Session::start(StartInfo info) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (!m.is_host || m.started) return;
    // Every cabinet powered on: those with a player (its cabinet in) and
    // those standing empty (Seat: none of the inputs, until one is taken).
    info.seats = m.seats;
    info.my_seat = 0;
    info.names.clear(), info.eeprom.clear(), info.backup.clear();
    for (uint8_t s = 0; s < m.seats; ++s) {
        Impl::Peer& p = m.peers[s];
        const bool player = s == 0 || (p.present && p.cabinet);
        if (s != 0 && !player) p = Impl::Peer{};
        m.cabinets[s] = Impl::Seat{s != 0 && !player, 0, std::nullopt};
        info.names.push_back(s == 0 ? m.my_name : player ? p.name : std::string());
        info.eeprom.push_back(s == 0 ? m.my_eeprom : player ? p.eeprom : std::vector<uint8_t>());
        info.backup.push_back(s == 0 ? m.my_backup : player ? p.backup : std::vector<uint8_t>());
    }
    m.start_info = info;
    m.send_all(m.roster_message());
    m.send_all(m.start_message(info));
    for (Impl::Watcher& v : m.watchers) // (spectators in the room before the start: from power-on with the players)
        if (v.present) v.rel.queue(m.start_message(info));
    m.begin(info);
}

void Session::local_input(uint64_t frame, const InputBytes& in) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (m.my_seat == kNoSeat || !m.started) return;
    events::add(events::Kind::local, 0xFF, m.my_seat, frame);
    if (m.parting_at && frame > *m.parting_at) return; // (past our parting: none, as the others have them)
    if (m.aside_after && frame > *m.aside_after) m.become_joiner(); // (stepped aside: from here a joiner of our own seat)
    // A cabinet joined in progress: our inputs kept until the frame it's ours from is known (kTaken), since with an
    // input delay we make them before then and the first of them may be ours (thrown away, those frames were never
    // filled: every machine waited for them for good); the ones before it dropped then (Impl::taken).
    if (m.late && !m.mine_from) {
        m.pending_local[frame] = in;
        while (m.pending_local.size() > 1200) m.pending_local.erase(m.pending_local.begin()); // (a long wait: the latest)
        return;
    }
    if (m.late && frame < *m.mine_from) return; // (not ours: none, as the others have it)
    if (m.mine_from && (m.postpone_pending || !m.streams[m.my_seat].known || m.streams[m.my_seat].next() < *m.mine_from)) {
        m.pending_local[frame] = in; // (the frames before it, none, still to come)
        return;
    }
    m.append_local(frame, in);
    m.fill_open(frame + kOpenAhead); // (the authority: the cabinets no player has, a little past ours)
    for (uint8_t s = 0; s < kMaxSeats; ++s) { // out at once
        Impl::Peer& p = m.peers[s];
        if (s != m.my_seat && p.present && !p.dropped) m.send_inputs(s, p);
    }
}

void Session::send_state(uint64_t frame, std::vector<uint8_t> state) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    Writer w;
    w.u8(kState), w.u64(frame), w.bytes(state);
    for (uint8_t s = 0; s < kMaxSeats; ++s) {
        Impl::Peer& p = m.peers[s];
        if (s == m.my_seat || !p.present || !p.wants_state) continue;
        p.wants_state = false, p.state_whole = false;
        Writer size; // (its size first: the receiver's progress, Session::join_progress)
        size.u8(kStateSize), size.u32(static_cast<uint32_t>(w.out.size()));
        m.send_reliable(s, size.out);
        p.state_first = p.rel.next_seq;
        m.send_reliable(s, w.out);
        p.state_end = p.rel.next_seq, p.state_going = true;
        m.log("every board's state (frame " + std::to_string(frame) + ", " + std::to_string(state.size() / 1024) + " KB) to " +
              (p.name.empty() ? "seat " + std::to_string(s + 1) : p.name));
    }
    bool watchers = false;
    for (Impl::Watcher& v : m.watchers) { // (a spectator: its inputs from the frame after it)
        if (!v.present || !v.wants_state) continue;
        m.give_watcher_state(v, frame, w.out);
        m.log("every board's state (frame " + std::to_string(frame) + ", " + std::to_string(state.size() / 1024) + " KB) to " +
              v.name + ", watching");
        watchers = true;
    }
    if (watchers) m.watch_kept = {frame, std::move(w.out), Clock::now()}; // (for another spectator soon: Impl::kWatchReuse)
}

std::vector<uint8_t> Session::share_capture(uint64_t frame) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    std::vector<uint8_t> helpers;
    bool joiner = false; // (a player waiting for the state: spectators get it whole, as before)
    for (uint8_t s = 0; s < kMaxSeats; ++s) {
        const Impl::Peer& p = m.peers[s];
        if (s == m.my_seat || !p.present || p.dropped || !p.connected) continue;
        if (p.wants_state) {
            if (p.state_whole) return {}; // (one running already wants it: whole, from here)
            joiner = true;
            continue;
        }
        if (s < m.seats && p.status.boards == Status::Boards::every && m.view(s).state == SeatView::State::playing) helpers.push_back(s);
    }
    static const bool off = [] { // (tests: SPIKEOUT_NO_SHARE=1 sends the state whole from the host, as before, to compare)
        const char* e = std::getenv("SPIKEOUT_NO_SHARE");
        return e && *e && *e != '0';
    }();
    if (!joiner || helpers.empty() || off) return {};
    m.share_host_frame = frame, m.share_helpers = helpers;
    Writer w;
    w.u8(kShareAt), w.u64(frame);
    for (const uint8_t s : helpers) m.send_urgent(s, w.out); // (as datagrams too: to be had before they reach that frame)
    m.log("every board's state for a joiner at frame " + std::to_string(frame) + ": " + std::to_string(helpers.size()) +
          " other player(s) asked to send parts of it");
    return helpers;
}

uint64_t Session::share_frame() const {
    std::lock_guard guard(impl_->lock);
    return impl_->share_host_frame;
}

uint64_t Session::chunk_hash(const uint8_t* data, std::size_t size) {
    uint64_t h = 0xcbf29ce484222325ull; // (FNV-1a, 8 bytes at a time)
    std::size_t i = 0;
    for (; i + 8 <= size; i += 8) {
        uint64_t v;
        std::memcpy(&v, data + i, 8);
        h = (h ^ v) * 0x100000001b3ull;
    }
    for (; i < size; ++i) h = (h ^ data[i]) * 0x100000001b3ull;
    return h;
}

std::vector<Session::ShareChunk> Session::share_chunks(const std::vector<uint8_t>& raw) {
    // Each board's state starts with this tag (m3::State::tag, its NUL written too).
    static constexpr char kTag[] = "spikeout save state 1";
    constexpr std::size_t kTagSize = sizeof kTag, kChunk = 1u << 20;
    std::vector<std::size_t> boards;
    for (std::size_t i = 0; i + kTagSize <= raw.size();) {
        const auto* at = static_cast<const uint8_t*>(std::memchr(raw.data() + i, 's', raw.size() - i));
        if (!at) break;
        const std::size_t k = static_cast<std::size_t>(at - raw.data());
        if (k + kTagSize <= raw.size() && std::memcmp(at, kTag, kTagSize) == 0) {
            boards.push_back(k);
            i = k + kTagSize;
        } else {
            i = k + 1;
        }
    }
    std::vector<ShareChunk> out;
    std::vector<std::pair<std::size_t, std::size_t>> parts; // (from, to)
    if (boards.empty()) {
        parts.emplace_back(0, raw.size());
    } else {
        if (boards[0] > 0) parts.emplace_back(0, boards[0]);
        for (std::size_t b = 0; b < boards.size(); ++b) parts.emplace_back(boards[b], b + 1 < boards.size() ? boards[b + 1] : raw.size());
    }
    const bool first_is_board = !boards.empty() && boards[0] == 0;
    std::size_t first_board = boards.empty() ? parts.size() : (first_is_board ? 0 : 1); // (the part the others go against)
    std::vector<int32_t> first_chunks; // (the first board's chunk by its place in the board)
    for (std::size_t pi = 0; pi < parts.size(); ++pi) {
        const auto [from, to] = parts[pi];
        for (std::size_t o = from, k = 0; o < to; o += kChunk, ++k) {
            ShareChunk c;
            c.offset = static_cast<uint32_t>(o), c.size = static_cast<uint32_t>(std::min(kChunk, to - o));
            c.hash = chunk_hash(raw.data() + o, c.size);
            std::span<const uint8_t> ref;
            if (pi == first_board) {
                first_chunks.push_back(static_cast<int32_t>(out.size()));
            } else if (pi > first_board && k < first_chunks.size()) {
                const ShareChunk& r = out[static_cast<std::size_t>(first_chunks[k])];
                c.ref = first_chunks[k];
                ref = std::span<const uint8_t>(raw.data() + r.offset, r.size);
            }
            c.packed = compress_against(std::span<const uint8_t>(raw.data() + o, c.size), ref);
            out.push_back(std::move(c));
        }
    }
    return out;
}

void Session::share_state(uint64_t frame, uint32_t raw_size, std::vector<ShareChunk> chunks) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    std::vector<uint8_t> joiners;
    for (uint8_t s = 0; s < kMaxSeats; ++s) {
        Impl::Peer& p = m.peers[s];
        if (s == m.my_seat || !p.present || !p.wants_state) continue;
        p.wants_state = false, p.state_whole = false;
        joiners.push_back(s);
    }
    m.share_host_frame = 0;
    if (joiners.empty() || chunks.empty()) return;
    std::vector<uint8_t> senders{m.my_seat}; // (the host and its helpers, chunk by chunk to the one with the least so far)
    for (const uint8_t s : m.share_helpers)
        if (m.peers[s].present && !m.peers[s].dropped) senders.push_back(s);
    Impl::ShareOut& o = m.share_out;
    o = Impl::ShareOut{};
    o.frame = frame, o.joiners = joiners, o.planned = o.sent = true;
    std::vector<std::size_t> load(senders.size(), 0);
    o.plan.resize(chunks.size());
    for (std::size_t i = 0; i < chunks.size(); ++i) {
        Impl::PlanChunk& p = o.plan[i];
        p.offset = chunks[i].offset, p.size = chunks[i].size, p.ref = chunks[i].ref, p.hash = chunks[i].hash;
        p.packed = static_cast<uint32_t>(chunks[i].packed.size());
        const std::size_t k = static_cast<std::size_t>(std::min_element(load.begin(), load.end()) - load.begin());
        p.owner = senders[k], load[k] += p.packed;
    }
    o.mine = std::move(chunks);
    Writer w;
    w.u8(kSharePlan), w.u64(frame), w.u32(raw_size), w.u32(static_cast<uint32_t>(o.plan.size()));
    for (const Impl::PlanChunk& p : o.plan)
        w.u32(p.offset), w.u32(p.size), w.u32(static_cast<uint32_t>(p.ref)), w.u64(p.hash), w.u32(p.packed), w.u8(p.owner);
    w.u8(static_cast<uint8_t>(joiners.size()));
    for (const uint8_t j : joiners) w.u8(j);
    for (const uint8_t j : joiners) m.send_reliable(j, w.out);
    for (std::size_t k = 1; k < senders.size(); ++k) m.send_reliable(senders[k], w.out);
    std::size_t mine = 0, total = 0;
    for (uint32_t i = 0; i < o.plan.size(); ++i) {
        total += o.plan[i].packed;
        if (o.plan[i].owner != m.my_seat) continue;
        for (const uint8_t j : joiners) m.send_chunk(j, frame, i, o.mine[i].packed);
        ++mine;
    }
    m.log("every board's state (frame " + std::to_string(frame) + ", " + std::to_string(raw_size / 1024) + " KB, " +
          std::to_string(total / 1024) + " KB packed in " + std::to_string(o.plan.size()) + " chunks) to " + std::to_string(joiners.size()) +
          " joiner(s): " + std::to_string(mine) + " chunks from here, the rest from " + std::to_string(senders.size() - 1) +
          " other player(s)");
}

bool Session::state_wanted() const {
    const Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    for (const Impl::Peer& p : m.peers)
        if (p.present && p.wants_state) return true;
    for (const Impl::Watcher& v : m.watchers)
        if (v.present && v.wants_state) return true;
    return false;
}

uint64_t Session::take_share_capture() {
    std::lock_guard guard(impl_->lock);
    return std::exchange(impl_->share_at, 0);
}

uint64_t Session::share_helper_frame() const {
    std::lock_guard guard(impl_->lock);
    return impl_->share_asked;
}

void Session::share_offer(uint64_t frame, std::vector<ShareChunk> chunks) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (frame != m.share_asked) return;
    Impl::ShareOut& o = m.share_out;
    if (o.frame != frame) o = Impl::ShareOut{}, o.frame = frame;
    o.mine = std::move(chunks);
    m.share_send_helper(); // (the plan here already: at once; else as it comes)
}

void Session::ask_report(uint64_t frame, const std::string& why) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    const uint8_t host = m.host_seat;
    if (host >= kMaxSeats || host == m.my_seat || (m.my_watch == kNoSeat && !m.peers[host].present)) return; // (a spectator: to the host)
    Writer w;
    w.u8(kWantReport), w.u64(frame), w.str(why.substr(0, 200));
    m.send_reliable(host, w.out);
    m.log("the game's error just after our join: the host asked for a report of its own (the room's history)");
}

void Session::ask_fresh_state() {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (m.want_state || !m.started || m.watch_mode) return; // (a host too: stepped aside, step 7, it asks the authority)
    const uint8_t a = m.authority();
    if (a >= kMaxSeats || a == m.my_seat) return;
    m.want_state = true;
    m.log("far behind the room while watching: asking " + (m.peers[a].name.empty() ? std::string("the host") : m.peers[a].name) +
          " for its boards again");
    Writer w;
    w.u8(kWantState);
    m.send_reliable(a, w.out);
}

void Session::want_board(uint8_t seat, uint64_t frame, bool whole) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (seat >= kMaxSeats || seat == m.my_seat || !m.peers[seat].present) return;
    Writer w;
    w.u8(kWantBoard), w.u64(frame), w.u8(whole ? 1 : 0);
    m.expect_board(seat, frame);
    // (as datagrams too: behind a backup's pieces in the reliable channel it came seconds late, the asked machine
    // already past the frame and standing for the asker's inputs meanwhile, 2026-11-23)
    m.send_urgent(seat, w.out);
}

bool Session::sending() const {
    const Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    for (uint8_t s = 0; s < kMaxSeats; ++s)
        if (s != m.my_seat && m.peers[s].present && !m.peers[s].dropped && !m.peers[s].rel.out.empty()) return true;
    return false;
}

bool Session::step_aside(uint64_t frame) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (!m.started || m.watch_mode || m.leaving || m.my_seat == kNoSeat || m.aside_after || (m.late && !m.mine_from)) return false;
    const Stream& mine = m.streams[m.my_seat];
    if (mine.known && frame + 1 < mine.next()) return false; // (our inputs past it gone out already: a later frame)
    m.aside_after = frame, m.stepped = true;
    m.cabinets[m.my_seat] = Impl::Seat{true, frame + 1, std::nullopt};
    events::add(events::Kind::idle, 0xFF, m.my_seat, frame + 1);
    m.log("stepping aside after frame " + std::to_string(frame) + ": this PC too slow for the room");
    Writer w;
    w.u8(kAside), w.u64(frame);
    m.send_all_urgent(w.out);
    return true;
}

void Session::send_plan(const std::array<int8_t, kMaxSeats>& delay, const std::array<int8_t, kMaxSeats>& offset) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (!m.started || m.watch_mode || m.authority() != m.my_seat) return;
    // (the same as in use: sent again as it is, its number kept (a joiner, or a new authority's room, has none yet))
    const bool same = m.plan_now && m.plan_from == m.my_seat && m.plan_now->delay == delay && m.plan_now->offset == offset;
    Plan p = same ? *m.plan_now : Plan{};
    if (!same) p.seq = ++m.plan_sent, p.delay = delay, p.offset = offset;
    m.plan_now = p, m.plan_from = m.my_seat;
    if (!same) m.log("the room's timing plan " + std::to_string(p.seq) + " (ours, the authority's): " + m.plan_text(p));
    Writer w;
    w.u8(kPlan), w.u32(p.seq);
    for (uint8_t s = 0; s < kMaxSeats; ++s) w.u8(static_cast<uint8_t>(p.delay[s])), w.u8(static_cast<uint8_t>(p.offset[s]));
    m.send_all(w.out);
}

std::optional<Session::Plan> Session::plan() const {
    std::lock_guard guard(impl_->lock);
    return impl_->plan_now;
}

bool Session::authority_here() const {
    std::lock_guard guard(impl_->lock);
    return impl_->started && !impl_->watch_mode && impl_->my_seat != kNoSeat && impl_->authority() == impl_->my_seat;
}

uint64_t Session::room_signature() const {
    const Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    uint64_t h = m.is_host ? m.my_seat : m.host_seat;
    for (uint8_t s = 0; s < kMaxSeats; ++s) {
        const Impl::Seat& c = m.cabinets[s];
        h = h * 64 + (m.peers[s].present ? 1u : 0u) + (c.open ? 2u : 0u) + (c.until ? 4u : 0u) + (m.peers[s].dropped ? 8u : 0u) +
            (m.said_bye[s] ? 16u : 0u) + (s == m.my_seat ? 32u : 0u);
    }
    return h;
}

bool Session::stepped_aside() const {
    std::lock_guard guard(impl_->lock);
    return impl_->stepped;
}

bool Session::state_asked() const {
    std::lock_guard guard(impl_->lock);
    return impl_->started && impl_->want_state;
}

void Session::announce_parting(uint64_t frame) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (m.my_seat < kMaxSeats && m.streams[m.my_seat].known && m.streams[m.my_seat].next() > frame + 1)
        m.log("parting after frame " + std::to_string(frame) + ", our inputs sent to " + std::to_string(m.streams[m.my_seat].next() - 1) +
              " already: the others wait for the drop past it");
    else
        m.parting_at = frame;
    Writer w;
    if (m.my_seat < kMaxSeats) m.parting_seen[m.my_seat] = true;
    w.u8(kParting), w.u64(frame), w.u8(m.parting_at ? 1 : 0);
    m.send_all(w.out);
}

void Session::send_board(uint8_t seat, uint64_t frame, std::vector<uint8_t> state) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (seat >= kMaxSeats || seat == m.my_seat || !m.peers[seat].present) return;
    Writer w;
    w.u8(kBoard), w.u64(frame), w.bytes(state);
    m.send_reliable(seat, w.out);
}

void Session::send_backup(uint8_t seat, uint64_t frame, std::vector<uint8_t> backup) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    Writer w;
    w.u8(kBackup), w.u64(frame), w.bytes(backup);
    if (seat >= kWatcherBase && seat < kWatcherBase + kMaxWatchers) { // (a spectator on one board: its channel, capped)
        const uint8_t id = static_cast<uint8_t>(seat - kWatcherBase);
        Reliable* rel = m.is_host && m.watchers[id].present ? &m.watchers[id].rel : !m.is_host && m.bulk[id].present ? &m.bulk[id].rel : nullptr;
        if (rel) rel->queue(w.out), rel->backup_end = rel->next_seq;
        return;
    }
    if (seat >= kMaxSeats || seat == m.my_seat || !m.peers[seat].present || m.peers[seat].dropped) return;
    m.send_reliable(seat, w.out);
    m.peers[seat].rel.backup_end = m.peers[seat].rel.next_seq;
}

bool Session::backup_through(uint8_t seat) const {
    const Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (seat >= kWatcherBase && seat < kWatcherBase + kMaxWatchers) {
        const uint8_t id = static_cast<uint8_t>(seat - kWatcherBase);
        const Reliable* rel = m.is_host && m.watchers[id].present ? &m.watchers[id].rel : !m.is_host && m.bulk[id].present ? &m.bulk[id].rel : nullptr;
        return !rel || rel->through(rel->backup_end);
    }
    if (seat >= kMaxSeats || !m.peers[seat].present) return true;
    return m.peers[seat].rel.through(m.peers[seat].rel.backup_end);
}

void Session::send_node(uint64_t seq, std::vector<uint8_t> node) {
    // (a datagram of its own, twice, not the reliable channel: there it waited behind a one-board backup's pieces, a
    // second and more, past what rollback can go back for; one lost leaves that packet unchecked)
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    Writer w = header(kNodeData, m.session, m.me());
    w.u64(seq), w.bytes(node);
    for (uint8_t s = 0; s < kMaxSeats; ++s)
        if (s != m.my_seat && m.peers[s].present && m.peers[s].connected && !m.peers[s].dropped)
            for (int k = 0; k < 2; ++k) m.send_peer(m.peers[s], w);
}

void Session::send_voice(uint8_t seat, const std::vector<uint8_t>& data) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (m.watch_mode || m.my_seat == kNoSeat || seat >= kMaxSeats || seat == m.my_seat || data.empty()) return;
    const auto& p = m.peers[seat];
    if (!p.present || !p.connected || p.dropped) return;
    Writer w = header(kVoice, m.session, m.me());
    w.out.insert(w.out.end(), data.begin(), data.end());
    m.send_peer(p, w);
}

std::vector<Session::VoiceDatagram> Session::take_voice() {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    std::vector<VoiceDatagram> out(std::make_move_iterator(m.voice_in.begin()), std::make_move_iterator(m.voice_in.end()));
    m.voice_in.clear();
    return out;
}

uint8_t Session::own_seat() const {
    std::lock_guard guard(impl_->lock);
    return impl_->watch_mode ? kNoSeat : impl_->my_seat;
}

bool Session::seated() const {
    std::lock_guard guard(impl_->lock);
    return !impl_->late || impl_->mine_from.has_value();
}

void Session::set_stage(uint8_t stage, uint8_t area) {
    std::lock_guard guard(impl_->lock);
    impl_->stage = stage, impl_->area = area;
}

void Session::set_difficulty(uint8_t difficulty) {
    std::lock_guard guard(impl_->lock);
    impl_->difficulty = difficulty;
}

Session::JoinTries Session::join_tries() const {
    const Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    return {m.knocks + m.knocks_relay > 0, m.join_text()};
}

bool Session::greeted() const {
    std::lock_guard guard(impl_->lock);
    return impl_->is_host || impl_->my_seat != kNoSeat || impl_->my_watch != kNoSeat;
}

void Session::hold_inputs(uint64_t frames) {
    std::lock_guard guard(impl_->lock);
    impl_->send_hold = frames;
}

void Session::preload_history(uint64_t first, const std::vector<std::vector<InputBytes>>& frames) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    for (uint8_t s = 0; s < m.seats && s < frames.size(); ++s) {
        Stream& st = m.streams[s];
        st.known = true, st.first = first, st.frames = frames[s];
    }
    if (m.send_hold && m.my_seat < kMaxSeats) m.set_at.assign(m.streams[m.my_seat].frames.size(), Clock::time_point{});
}

void Session::want_backup(uint8_t seat) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (seat >= kMaxSeats || seat == m.my_seat || !m.peers[seat].present) return;
    Writer w;
    w.u8(kWantBackup);
    m.send_reliable(seat, w.out);
}

void Session::take_seat(uint64_t at, uint64_t frame, double rate) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (!m.late || m.mine_from || m.my_seat == kNoSeat || m.take_wanted) return;
    const auto now = Clock::now();
    m.take_wanted = true;
    m.take_at = at, m.take_frame = frame, m.take_rate = rate, m.take_measured = now;
    m.ask_take(now);
}

bool Session::postpone_seat(uint64_t at, uint64_t frame, double rate) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (!m.late || !m.mine_from || m.postpone_pending || m.my_seat == kNoSeat) return false;
    const uint8_t a = m.authority();
    if (a == m.my_seat || a >= m.seats) return false;
    m.postpone_pending = true;
    Writer w;
    w.u8(kPostpone), w.u64(*m.mine_from), w.u64(at), w.u64(frame), w.u32(static_cast<uint32_t>(std::max(0.0, rate) * 1000.0));
    m.send_reliable(a, w.out);
    m.log("our cabinet's frame " + std::to_string(*m.mine_from) + " out of reach: asked to move it" +
          (at ? " to " + std::to_string(at) : std::string(" (not gaining: not taken after all)")));
    return true;
}

bool Session::postpone_pending() const {
    std::lock_guard guard(impl_->lock);
    return impl_->postpone_pending;
}

bool Session::take_cancelled() {
    std::lock_guard guard(impl_->lock);
    return std::exchange(impl_->take_cancelled, false);
}

uint64_t Session::seat_from() const {
    std::lock_guard guard(impl_->lock);
    return impl_->late && impl_->mine_from ? *impl_->mine_from : 0;
}

bool Session::seat_pending() const {
    std::lock_guard guard(impl_->lock);
    return impl_->late && impl_->take_wanted && !impl_->mine_from;
}

uint64_t Session::inputs_known(uint8_t seat) const {
    std::lock_guard guard(impl_->lock);
    return seat < kMaxSeats ? impl_->streams[seat].next() : 0;
}

bool Session::fills_inputs(uint8_t seat, uint64_t frame) const {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (seat >= kMaxSeats) return false;
    if (seat == m.my_seat) return true;
    if (m.authority() != m.my_seat) return false;
    const auto& c = m.cabinets[seat];
    return c.open && frame >= c.from && (!c.until || frame < *c.until); // (as fill_open has them)
}

void Session::feed_inputs(uint64_t frame, const std::function<void()>& first) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (first) first();
    if (!m.cb.input) return;
    for (uint8_t s = 0; s < m.seats; ++s) {
        const Stream& st = m.streams[s];
        if (!st.known) continue;
        for (uint64_t f = std::max(frame, st.first); f < st.next(); ++f)
            m.cb.input(s, f, st.frames[static_cast<std::size_t>(f - st.first)]);
    }
}

void Session::report_hash(uint64_t frame, uint64_t hash) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    m.my_hashes[frame] = hash;
    while (m.my_hashes.size() > 64) m.my_hashes.erase(m.my_hashes.begin());
    for (auto it = m.their_hashes.begin(); it != m.their_hashes.end();) {
        if (it->first.first == frame) {
            if (it->second != hash) {
                if (m.cb.desync) m.cb.desync(it->first.second, frame);
                m.out_of_step(it->first.second, frame);
            }
            it = m.their_hashes.erase(it);
        } else if (it->first.first + 4096 < frame) {
            it = m.their_hashes.erase(it);
        } else {
            ++it;
        }
    }
    if (m.watch_mode) return; // (a spectator's boards are its own business: nobody waits on them)
    Writer w;
    w.u8(kHash), w.u64(frame), w.u64(hash);
    m.send_all(w.out);
}

void Session::leave() {
    Impl& m = *impl_;
    {
        std::lock_guard guard(m.lock);
        if (m.leaving || !m.socket.is_open()) return;
        m.leaving = true;
        m.say_closed();
        Writer w;
        w.u8(kBye);
        m.send_all(w.out);
        // A player's goodbye: its datagram, a few times, and nothing else (0.1.0-preview5.1, issue 22's tests: its whole
        // reliable queue, hundreds of backup pieces, was sent again three times here, filling a slow upload; the
        // goodbye's datagrams were lost behind it, the reliable one waited its turn, and the others, still hearing those
        // pieces, waited 15-46 s for inputs that would never come. Now nothing more is sent after leaving: a goodbye
        // lost, its silence drops it in kDropInGame. The reliable goodbye stays queued, for whoever has room for it.)
        for (uint8_t s = 0; s < kMaxSeats; ++s)
            if (s != m.my_seat && m.peers[s].present && !m.peers[s].dropped) {
                if (m.my_watch == kNoSeat) m.send_peer(m.peers[s], header(kGoodbye, m.session, m.me()));
                else m.pump_reliable(s, m.peers[s]); // (a spectator's: reliable, as before)
                if (const std::size_t queued = m.peers[s].rel.out.size(); queued > 1)
                    m.log("goodbye to " + m.peers[s].name + ": " + std::to_string(queued) +
                          " reliable pieces left unsent (the goodbye goes as datagrams)");
            }
        if (m.is_host) // (the spectators: theirs too; with a game in progress they wait for the room's next host)
            for (Impl::Watcher& v : m.watchers) {
                if (!v.present) continue;
                v.rel.queue(w.out);
                for (int k = 0; k < 3; ++k) {
                    for (auto& f : v.rel.out) f.ever_sent = false;
                    m.pump_reliable(0, v);
                }
            }
    }
    // (the goodbye's datagram again, spaced: a moment's full line drops all sent at once; ~0.3 s here, whoever calls
    // leave() may close the session right after. Each round also lets out what a test's latency holds.)
    for (int round = 0; round < 5; ++round) {
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        std::lock_guard guard(m.lock);
        if (!m.socket.is_open()) break;
        const auto now = Clock::now();
        for (uint8_t s = 0; s < kMaxSeats; ++s)
            if (s != m.my_seat && m.peers[s].present && !m.peers[s].dropped && m.my_watch == kNoSeat)
                m.send_peer(m.peers[s], header(kGoodbye, m.session, m.me()));
        m.say_closed();
        m.send_held(now);
    }
    std::lock_guard guard(m.lock);
    if (m.turn) m.turn->release(m.turn_send()); // (the relay's allocation given back, after the goodbyes: the next run may have one)
}

void Session::vanish() {
    Impl& m = *impl_;
    m.stop = true;
    if (m.thread.joinable()) m.thread.join();
    std::lock_guard guard(m.lock);
    m.leaving = true; // (no goodbye from the destructor)
}

void Session::find_public_address(const Address& stun_server) {
    std::lock_guard guard(impl_->lock);
    impl_->stun_server = stun_server;
    impl_->stun_tries = 0;
}

std::optional<Address> Session::public_address() const {
    std::lock_guard guard(impl_->lock);
    return impl_->public_address;
}

void Session::use_relay(const std::vector<Address>& turn_servers, const std::string& username, const std::string& password) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (turn_servers.empty()) return;
    m.turn.emplace(turn_servers, username, password);
    for (const auto& p : m.peers) { // (the players known so far may send to it)
        if (!p.present) continue;
        m.permit(p.address);
        for (const Address& a : p.candidates) m.permit(a);
    }
    for (const auto& v : m.watchers) {
        if (!v.present) continue;
        m.permit(v.address);
        for (const Address& a : v.candidates) m.permit(a);
    }
    for (const Address& a : m.host_candidates) m.permit(a);
    for (const Address& a : m.knocked) m.permit(a);
    for (const Impl::Punch& p : m.punches) // (players on their way in)
        for (const Address& a : p.to) m.permit(a);
}

std::string Session::relay_error() const {
    std::lock_guard guard(impl_->lock);
    return impl_->turn && impl_->turn->failed() ? impl_->turn->error() : std::string();
}

bool Session::relay_asked() const {
    std::lock_guard guard(impl_->lock);
    return impl_->turn && !impl_->turn->failed() && !impl_->turn->relayed();
}

void Session::host_at(const std::vector<Address>& addresses) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (!m.waiting_to_join()) return;
    for (const Address& a : addresses) {
        m.permit(a);
        if (std::find(m.host_candidates.begin(), m.host_candidates.end(), a) == m.host_candidates.end() && m.host_candidates.size() < 16)
            m.host_candidates.push_back(a);
    }
    m.last_join = Clock::time_point{}; // (asked at once)
}

std::optional<Address> Session::relay_address() const {
    std::lock_guard guard(impl_->lock);
    return impl_->turn ? impl_->turn->relayed() : std::nullopt;
}

std::vector<Address> Session::candidates() const {
    std::lock_guard guard(impl_->lock);
    return impl_->my_candidates();
}

void Session::expect(const std::vector<Address>& addresses) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    for (const Address& a : addresses) m.permit(a);
    m.punches.push_back({addresses, Clock::now() + std::chrono::seconds(15)});
    m.last_punch = Clock::time_point{};
}

void Session::expect(const std::vector<Address>& addresses, const std::string& country) {
    expect(addresses);
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    std::erase_if(m.countries_said, [](const Impl::CountrySaid& c) { return c.until < Clock::now(); });
    const std::string letters = two_letters(country);
    m.countries_said.push_back({addresses, letters, Clock::now() + std::chrono::seconds(60)});
    // (they may have come in before the lobby's word of them, on a quick line: their flag then, and told to the others)
    if (letters.empty() || !m.is_host) return;
    const auto fill = [&](auto& p) {
        const auto there = [&](const Address& a) {
            return a.same_place(p.address) || std::any_of(p.candidates.begin(), p.candidates.end(), [&](const Address& b) { return a.same_place(b); });
        };
        if (!p.present || !p.country.empty() || std::none_of(addresses.begin(), addresses.end(), there)) return false;
        p.country = letters;
        return true;
    };
    bool filled = false;
    for (uint8_t s = 0; s < m.seats; ++s)
        if (s != m.my_seat && fill(m.peers[s])) filled = true;
    for (auto& v : m.watchers) fill(v);
    if (filled) m.send_all(m.roster_message());
}

std::array<bool, kMaxSeats> Session::relayed() const {
    const Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    std::array<bool, kMaxSeats> out{};
    for (uint8_t s = 0; s < kMaxSeats; ++s) {
        const auto& p = m.peers[s];
        out[s] = p.present && p.reached && Impl::by_relay(p, p.address);
    }
    return out;
}

std::array<Session::PeerTiming, kMaxSeats> Session::timing() const {
    const Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    const auto now = Clock::now();
    std::array<PeerTiming, kMaxSeats> out{};
    for (uint8_t s = 0; s < kMaxSeats && s < m.seats; ++s) {
        out[s].next = m.streams[s].next();
        out[s].delay = s == m.my_seat ? m.my_status.delay : m.peers[s].status.delay;
        if (s == m.my_seat || !m.peers[s].present || m.peers[s].dropped) continue;
        out[s].rtt = m.peers[s].rtt;
        out[s].quiet_ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(now - m.peers[s].heard).count());
        const uint64_t own = m.peers[s].acks[s];
        if (own != Impl::kNothingYet && m.peers[s].their_time_at != Clock::time_point{}) {
            out[s].own = own;
            out[s].own_age_ms =
                static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(now - m.peers[s].their_time_at).count());
        }
        out[s].playing = !m.cabinets[s].open;
    }
    return out;
}

std::array<int, kMaxSeats> Session::round_trips() const {
    const Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    std::array<int, kMaxSeats> out{};
    for (uint8_t s = 0; s < kMaxSeats; ++s) out[s] = s == m.my_seat ? 0 : m.peers[s].present ? m.peers[s].rtt : -1;
    return out;
}

Session::SeatView Session::Impl::view(uint8_t s) const {
    SeatView v;
    using State = SeatView::State;
    const auto& p = peers[s];
    const auto& cab = cabinets[s];
    if (s == my_seat) {
        v.state = State::me, v.name = my_name, v.country = my_country, v.status = my_status;
    } else if (p.present && !p.dropped) {
        v.name = p.name, v.country = p.country, v.round_trip = p.rtt, v.status = p.status, v.player = p.player;
        // (a parting player's cabinet open from its last frame on (kParting) but still playing here until its goodbye)
        v.state = cab.open && !cab.until && !parting_seen[s] ? State::joining : State::playing;
        if (p.reached)
            v.link = by_relay(p, p.address) || (my_seat < kMaxSeats && !private_address(p.address.ip) && (p.status.relayed >> my_seat & 1))
                         ? SeatView::Link::relay
                     : private_address(p.address.ip) ? SeatView::Link::lan
                                                     : SeatView::Link::direct;
        // (direct to our own public address: two PCs behind one router, met through the lobby: the router's loop-back)
        v.same_public = v.link == SeatView::Link::direct && public_address && public_address->ip == p.address.ip;
        if (v.state == State::joining) {
            if (const std::size_t left = state_left(p); left > 0) { // (the state on its way: the pieces it has acknowledged)
                const uint32_t all = p.state_end - p.state_first;
                v.joining = SeatView::Joining::receiving;
                v.progress = all ? static_cast<int>(100 * (all - left) / all) : 0;
            } else if (p.status.watching) {
                v.joining = SeatView::Joining::watching, v.progress = 0;
            } else if (p.status.catch_up >= 0) {
                v.joining = SeatView::Joining::catching_up, v.progress = p.status.catch_up;
            }
        }
    } else if (!gone_name[s].empty() || said_bye[s]) {
        v.state = State::gone, v.name = gone_name[s], v.country = gone_country[s], v.left = said_bye[s];
    } else {
        v.state = State::open;
        if (s < start_info.names.size() && !cab.open) v.name = start_info.names[s]; // (before the drop is known)
    }
    return v;
}

bool Session::joining(uint8_t seat) const {
    const Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    return seat < kMaxSeats && seat != m.my_seat && m.peers[seat].present && m.cabinets[seat].open && !m.cabinets[seat].until &&
           !m.parting_seen[seat]; // (a parting player's cabinet open early, kParting: leaving, not joining)
}

Session::JoinProgress Session::join_progress() const {
    const Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    JoinProgress out;
    if (m.is_host || m.leaving) return out;
    if (m.watch_mode) { // (a spectator: let in, then the game coming, as a joiner's; shown on its loading screen too)
        if (m.my_watch == kNoSeat) out.stage = JoinProgress::Stage::asking;
        else if (m.late && !m.started) out.stage = JoinProgress::Stage::receiving, out.bytes = m.state_received(), out.total = m.state_size;
        return out;
    }
    if (m.joining && m.my_seat == kNoSeat) {
        out.stage = JoinProgress::Stage::asking;
    } else if (m.late && !m.started) {
        out.stage = JoinProgress::Stage::receiving;
        out.bytes = m.state_received(), out.total = m.state_size;
        if (m.share_in.on) out.bytes = m.share_in.bytes; // (in chunks from several players: those come)
    } else if (m.late && m.started && !m.mine_from) {
        out.stage = JoinProgress::Stage::seating;
    }
    return out;
}

std::array<Session::SeatView, kMaxSeats> Session::seats() const {
    const Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (m.watch_mode) return m.watch_view; // (a spectator: as the host sees them)
    std::array<SeatView, kMaxSeats> out{};
    for (uint8_t s = 0; s < m.seats && s < kMaxSeats; ++s) out[s] = m.view(s);
    return out;
}

std::size_t Session::watching() const {
    std::lock_guard guard(impl_->lock);
    return impl_->is_host ? impl_->watcher_count() : impl_->watching_count;
}

void Session::set_watch_one_board(bool one) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (!m.watch_mode || m.watch_one_board == one || m.my_watch == kNoSeat) return;
    m.watch_one_board = one;
    Writer w;
    w.u8(kWatchMode), w.u8(one ? 1 : 0);
    m.send_reliable(m.host_seat, w.out);
}

std::vector<uint8_t> Session::backup_watchers() const {
    const Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    std::vector<uint8_t> out;
    for (uint8_t i = 0; i < kMaxWatchers; ++i)
        if (m.is_host ? m.watchers[i].present && m.watchers[i].wants_backups : m.bulk[i].present)
            out.push_back(static_cast<uint8_t>(kWatcherBase + i));
    return out;
}

bool Session::spectator() const {
    std::lock_guard guard(impl_->lock);
    return impl_->watch_mode;
}

bool Session::watch(const GameInfo& game, const std::string& name) {
    {
        std::lock_guard guard(impl_->lock); // (before the first join goes out)
        impl_->watch_mode = true;
    }
    return join(game, name);
}

bool Session::unannounced() const {
    const Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    return m.is_host && m.announcing.failing();
}

bool Session::hosting() const {
    const Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    return m.is_host;
}

bool Session::remove(uint8_t seat, uint64_t player) {
    Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    if (!m.is_host || m.started || m.leaving || seat >= m.seats || seat == m.my_seat) return false;
    Impl::Peer& p = m.peers[seat];
    if (!p.present || p.dropped || !player || p.player != player) return false; // (gone meanwhile, or someone else there now)
    if (m.removed_players.size() >= 64) m.removed_players.pop_front();
    m.removed_players.emplace_back(player, p.address);
    Writer w = header(kRemoved, m.session, m.my_seat);
    w.u64(player);
    for (int i = 0; i < 3; ++i) m.send_peer(p, w); // (three times: one may be lost; the host's quiet closes its room anyway)
    m.log(p.name + " removed by the host");
    m.gone_from[seat] = p.candidates, m.gone_from[seat].push_back(p.address), m.gone_until[seat] = Clock::now() + std::chrono::seconds(10);
    p = Impl::Peer{};
    m.send_all(m.roster_message());
    return true;
}

bool Session::removed() const {
    std::lock_guard guard(impl_->lock);
    return impl_->removed;
}

uint8_t Session::host_seat() const {
    const Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    return m.is_host ? m.my_seat : m.host_seat;
}

bool Session::room_closed() const {
    const Impl& m = *impl_;
    std::lock_guard guard(m.lock);
    return m.room_closed;
}

} // namespace net
