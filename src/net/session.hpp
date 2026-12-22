// A network play session, Mode B (docs/netplay.md): every machine runs every
// cabinet (board), only the players' inputs go between them, and each
// board reads each frame's inputs once every player's are in (delay-based:
// a player's inputs are set a few frames ahead, `input delay`, so they can
// arrive in time; 0 is as the arcade, a frame held until they do).
//
// Seats are the cabinets: seat 0 (shown as 1) is the host's and the link's
// master; others take the next free seat as they join. Games are found by
// LAN discovery (a broadcast on every network this machine is on, kDiscoveryPort),
// never by an address a player types.
//
// Everything goes over UDP. Inputs: each machine sends every other machine
// the frames it has (its own seat's, and the others' it holds, so a drop
// can be settled) that they haven't acknowledged, again and again until
// they have. Control messages (joining, the start, drops, state hashes) go
// on a small reliable channel to each peer.
//
// A player who drops (nothing heard for kDropAfter, or a goodbye): the
// authority (the lowest seat still connected) tells everyone to stop
// taking that seat's inputs from it, asks how far each has them, waits
// until it has them as far as anyone, and announces the frame from which
// the seat's inputs are none: its character stands idle, and every machine
// runs the same frames.
//
// Every cabinet of a game is powered on at the start, whether a player has
// it or not (the host may start alone). A cabinet no player has (never
// taken, or its player dropped) gets inputs of none from the authority,
// sent as anyone's. A player may join the game in progress: the host sends
// it the start and every board's state (a linked save state, compressed),
// the inputs since come as usual, and once its boards have caught up it
// asks for the cabinet: the authority names a frame from which the inputs
// are the player's. A machine whose boards differ from the host's (the
// state hashes) gets every board's state the same way and runs on from it.
//
// Thread-safe: the session runs its own network thread; the calls below
// can come from any thread, the callbacks come from the network thread.
#pragma once

#include "net/stun.hpp"
#include "net/udp.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace net {

constexpr uint16_t kDiscoveryPort = 47326;
constexpr uint8_t kProtocol = 22; // (22: a lost route's others tested (kProbe); 21: the host removes a player before the start (kRemoved); 20: team voice, its own datagrams (kVoice, net/voice_link.hpp); 19: the sound chips' state another shape (a joiner's cabinet comes with the host's); 18: the enemies' empty slots made the same on every cabinet at a join and an area's start (m3::games::reset_empty_enemies); 17: the Widescreen HUD's marks, a part's stacked rows together (a joiner's state, from several players, another build's); 16: a board's state asked for whole by a machine with no copy of it (kWantBoard's flag); 15: the Widescreen HUD's marks in the states (a joiner's state another build's shape; 13 on main, 15 once merged with 13-14); 14: every input and reliable datagram carries the sender's clock and the newest of the other's with its arrival (one-way delays: the pace kept in step with the line, net/pace.hpp); 13: a seat taken from a frame its catching-up player won't reach moved later or cancelled (kPostpone, kRetaken), the room never waiting for it; 12: the reliable channel's window sized to the line (its rate times its round trip, 256 to 2048 pieces), the acknowledgement naming every piece of it; 11: the room through the internet or not, in its start (StartInfo::internet: rollback on every machine of an internet room); 10: a vanished player's last input held kDropHeld frames, then none; 2: spectators; 3: selective acknowledgements, the state's size, catch-up in the status; 4: acknowledgements over the whole window, a joiner's state in chunks from several players; 5: the link as the hardware does it (m3::CommBoardOptions::cut_through): the cabinets run level, so games and their states aren't another build's; 6: a slow joiner watching, its seat kept (Status::watching), never taken anyway; 7: a slow player stepping aside to watch, its seat kept (kAside); 8: the room timing plan (kPlan; round trips and rollback room in kStatus); 9: a parting says its inputs end at its frame, kParting)
constexpr std::size_t kMaxSeats = 4;
constexpr std::chrono::milliseconds kDropAfter{3000};
// A player in a game going on, heard nothing from for this long, is let go (its cabinet idle from the furthest of
// its inputs any machine has). 1 s was tried (2026-11-05: the others held less) and dropped a machine that was only
// stalled (four games run flat out on one PC, each making a board whole from its backup at once): 3 s, as before.
constexpr std::chrono::milliseconds kDropInGame{3000};
// A player's machine heard nothing from for this long is quiet (Callbacks::quiet): its datagrams come every frame or
// so (a keep-alive at least every 100 ms), so a few of them missed in a row.
constexpr std::chrono::milliseconds kQuietAfter{150};
constexpr std::size_t kMaxWatchers = 4; // spectators a game (the owner's choice)
// A player vanished (dropped, no parting told): its last input held this many frames from the frame it is idle from, then
// none, on every machine (the session's fills, InputTable::hold_from, the backups' keeper): what every machine guessed for
// it meanwhile (InputTable::kGuessHeld), so a drop costs no going back. Was none at once: every vanish went back ~90
// frames and ran them again, a second's stand-still, net-cases g6vo, 2026-11-29
constexpr uint64_t kDropHeld = 8;
constexpr uint64_t kWatchLag = 120;     // frames a spectator runs behind the furthest inputs (about 2 s)

using InputBytes = std::array<uint8_t, 4>; // bank 0, bank 1, controls, controls 2 (as tools::Recording::Inputs)

// A game being offered, as discovery finds it.
struct GameInfo {
    uint64_t session = 0;
    uint64_t build = 0; // must equal ours to join (the same game, ROMs and build)
    std::string name;   // the host's
    uint8_t seats = 0, taken = 0;
    bool started = false;
    Address host;       // its game port
    std::vector<Address> candidates; // (from the lobby) every address it may be reached at
    uint8_t watchers = 0; // spectators (up to kMaxWatchers)
    uint8_t stage = 0, area = 0; // the game's stage and area as the host's game has them (0 not playing; Session::set_stage)
    uint8_t difficulty = 0; // the room's arcade difficulty + 1 (1 easiest - 5 hardest; 0 not known: an older build's)
};

// Listens for games on the networks this machine is on. A game is listed until its host says it has closed it (kClosed,
// as it leaves), or isn't heard for 3 s (its machine gone without a word).
class Discovery {
public:
    bool open(); // false: the port can't be had (error())
    const std::string& error() const { return socket_.error(); }
    // The games heard from in the last few seconds. Call it all the time, not only while a list shows: a beacon counts
    // as heard when it is read.
    std::vector<GameInfo> poll();
    // The game `session` is no longer hosted at port `port` (this machine's own, as it leaves it): off the list at once.
    // The same game at another port (the room's next host's) is listed as ever.
    void closed(uint64_t session, uint16_t port);

private:
    UdpSocket socket_;
    struct Heard {
        GameInfo info;
        std::chrono::steady_clock::time_point at;
    };
    std::map<uint64_t, Heard> games_;
    std::map<std::pair<uint64_t, uint16_t>, std::chrono::steady_clock::time_point> closed_; // (their last beacons, come late)
};

// What every machine starts its boards from: the same for all.
struct StartInfo {
    uint8_t seats = 0;  // boards
    uint8_t my_seat = 0;
    int64_t clock = 0;  // the boards' clocks at power-on (seconds, as Rtc72421::set_time)
    // By seat, each player's own cabinet as it was (Session::set_cabinet): its
    // settings EEPROM (128 bytes) and backup RAM (empty: blank, a new cabinet).
    std::vector<std::vector<uint8_t>> eeprom, backup;
    // A game joined in progress (or a machine put back in step): every
    // board as it was at the end of `state_frame` (a linked save state,
    // zstd-compressed), to run on from; the inputs from then on come as usual.
    std::optional<uint64_t> state_frame;
    std::vector<uint8_t> state;
    bool state_raw = false; // (`state` not packed: put together from chunks several players sent, Session's share)
    std::vector<std::string> names; // by seat
    // The room is the internet's (hosted through the lobby), as its host made it: every machine in it plays with
    // rollback, a joiner from the nearby list too (a far player may join it at any time, and rollback can't be switched
    // on in a game: one without waited for that player's inputs every frame). The host's choice, sent with the start.
    bool internet = false;
};

struct TestLine; // (net/test_line.hpp)

class Session {
public:
    struct Callbacks {
        std::function<void(const StartInfo&)> started;
        // Seat `seat`'s inputs set at the end of `frame` (each frame once, in order).
        std::function<void(uint8_t seat, uint64_t frame, const InputBytes&)> input;
        // Seat `seat` dropped: its inputs from `frame` on are none (its
        // character stands idle; the cabinet is free to be taken again).
        std::function<void(uint8_t seat, uint64_t frame)> idle;
        // A player's machine not heard from for kQuietAfter (true), or heard again (false), in a game going on: with
        // rollback its inputs are guessed further meanwhile (standing still, as the drop will have them), so the
        // game runs on rather than waiting for the drop. From the session's own thread.
        std::function<void(uint8_t seat, bool quiet)> quiet;
        // Another machine's boards differ from ours at the end of `frame`.
        std::function<void(uint8_t seat, uint64_t frame)> desync;
        // The host: a machine needs every board's state (a player joining
        // the game in progress, or one out of step): call send_state soon.
        std::function<void()> state_wanted;
        // Ours were out of step: every board as the host had them (run on
        // from there; the inputs since come again through `input`).
        std::function<void(const StartInfo&)> resync;
        // Seat `seat` is a player's from `frame` on (a cabinet taken).
        std::function<void(uint8_t seat, uint64_t frame)> taken;
        // (a seat's take cancelled before its frame (kRetaken to 0): open, its player watching, as before it asked)
        std::function<void(uint8_t seat)> untaken;
        // One board a PC: seat `seat` wants our own board's state at the end of `frame` (send_board), for its shadow
        // of it (`whole`: the asker has no copy of our board to put our backup on: the whole state, never "my backup");
        // and a seat's board's state, as we asked (want_board).
        std::function<void(uint8_t seat, uint64_t frame, bool whole)> board_wanted;
        std::function<void(uint8_t seat, uint64_t frame, std::vector<uint8_t> state)> board;
        // Seat `seat` is leaving after `frame`, its board's state at its end sent to all (Callbacks::board).
        // (`inputs_end`: its inputs end at `frame`, none from the next: held so at once, not waited for until its goodbye)
        std::function<void(uint8_t seat, uint64_t frame, bool inputs_end)> parting;
        // Seat `seat` stepped aside after `frame` (too slow for the room: docs/slow-players.md, step 7): its inputs none from
        // the next (the authority's, as an open seat's), the seat kept for it; its board's state at that frame's end to
        // come (Callbacks::board), as a parting's. It takes the seat back as a joiner does (Callbacks::taken).
        std::function<void(uint8_t seat, uint64_t frame)> aside;
        // One board a PC: seat `seat`'s backup of its own board at the end of `frame` (send_backup), and seat `seat`
        // wanting ours whole next (want_backup).
        std::function<void(uint8_t seat, uint64_t frame, std::vector<uint8_t> backup)> backup;
        std::function<void(uint8_t seat)> backup_wanted;
        // Seat `seat`'s own board's part of its link packet `seq` (send_node: packed as the sender chose).
        std::function<void(uint8_t seat, uint64_t seq, std::vector<uint8_t> node)> node;
        // The host: a joiner (or a spectator, kWatcherBase + its number) saw the game's Communication error just after its
        // join and asks for a report of ours (ask_report): its frame and what it saw
        std::function<void(uint8_t seat, uint64_t frame, std::string why)> report_wanted;
        std::function<void(const std::string&)> log; // what happened, for the frontend (the window's room page shows it)
        // Only for the log file, never shown to the player: a send that failed (the room goes on; unset: log's)
        std::function<void(const std::string&)> detail;
    };

    explicit Session(Callbacks callbacks, uint64_t build);
    ~Session();
    // Tests (tools/netbench.cpp): this session's own simulated line (src/net/test_line.hpp), in place of the
    // environment's; before host() or join().
    void set_test_line(const TestLine& line);

    // Offer a game of `seats` cabinets (2-4) as `name`; the host is seat 0.
    bool host(const std::string& name, uint8_t seats);
    // Join a game discovery (or the lobby) found, as `name`.
    bool join(const GameInfo& game, const std::string& name);
    // Watch it instead (a spectator: docs/netplay.md, "Spectators"): every board's inputs from the room's host, each
    // frame's given out kWatchLag frames after they're all in; no seat, nothing sent the players wait for. The start
    // (and, the game in progress, every board's state) come as a late joiner's; StartInfo::my_seat is 0xFF.
    // room_closed() once the host is gone and no new one greets it.
    bool watch(const GameInfo& game, const std::string& name);
    bool spectator() const;
    // A spectator running one board (docs/netplay.md, "Spectators on one board"): every player's own backups wanted
    // (Callbacks::backup, from each player's machine, at a speed that never holds the players back); false: every board.
    void set_watch_one_board(bool one);
    // A player: the spectators on one board its backups go to too, as send_backup's `seat` (kWatcherBase + their
    // number: 0x10-0x13), and Callbacks::backup_wanted's for one's whole.
    std::vector<uint8_t> backup_watchers() const;
    // Spectators of this game (the host's count: as it last told us).
    std::size_t watching() const;
    // Our game port opened before joining, to find our addresses first
    // (candidates(): STUN, the relay) and give them to the lobby.
    bool listen();
    const std::string& error() const { return error_; }
    uint16_t port() const; // the game port (a host's, for GameInfo::host)
    uint64_t session_id() const;

    // This player's cabinet (its settings EEPROM and backup RAM), before
    // hosting or joining: every machine starts this player's board from it.
    void set_cabinet(std::vector<uint8_t> eeprom, std::vector<uint8_t> backup);
    std::pair<std::vector<uint8_t>, std::vector<uint8_t>> cabinet() const; // (as given: another session's, for the same player)
    // This player's country (the lobby's welcome: Cloudflare's two letters; none on a LAN): its own seat's, and a
    // host's in the roster it sends (SeatView::country; a joiner's comes from the lobby through the host, expect).
    void set_country(const std::string& country);
    // The game's name (the host's: its player's name, or as the lobby listed it).
    std::string game_name() const;

    // The host: the players so far (seat, name), and starting the boards.
    std::vector<std::string> players() const;
    // Every seat taken, each player's cabinet in.
    bool all_seats_taken() const;
    // Seats 1.. that have joined and sent their cabinet.
    std::size_t ready_players() const;
    // Every seat's cabinet powered on (seats, names, cabinets and my_seat
    // filled in here). A seat nobody has taken yet stands empty, its
    // inputs none, until a player joins the game in progress and takes it.
    void start(StartInfo info);

    // ---- A game in progress ----
    // The host, asked (Callbacks::state_wanted): every board's state at
    // the end of `frame` (compressed), for the machines waiting for it.
    void send_state(uint64_t frame, std::vector<uint8_t> state);
    // A player joining's state in chunks from several players (item 4, 2026-11-24; docs/netplay.md "A joiner's state
    // from every player"): every player running every board takes the same state at the same frame, so each can send
    // a part of it, the host's upload no longer the join's limit. The host: those players (connected, playing, every
    // board) asked to take every board's state at `frame` (ahead of where they are), when a player waits for it; their
    // seats (none: the state sent whole as before).
    std::vector<uint8_t> share_capture(uint64_t frame);
    uint64_t share_frame() const; // (the host: the frame its helpers take; 0 none)
    // A chunk of a state: where it is in it, its raw bytes' hash, packed against the chunk `ref` (the first board's at
    // the same place in its board, the boards much alike: net::compress_against; -1 alone).
    struct ShareChunk {
        uint32_t offset = 0, size = 0;
        int32_t ref = -1;
        uint64_t hash = 0;
        std::vector<uint8_t> packed;
    };
    // The chunks of a state (`raw`, as assembled): each board's state (from its tag) in 1 MB chunks, those of the 2nd
    // board on against the 1st's; what comes before the first board alone. The same on every machine with the same state.
    static std::vector<ShareChunk> share_chunks(const std::vector<uint8_t>& raw);
    static uint64_t chunk_hash(const uint8_t* data, std::size_t size);
    // The host: its state of that frame in chunks: the plan (each chunk's place, reference, hash, packed size and sender:
    // the host and its helpers in turn) to the players waiting and to the helpers, the host's own chunks sent, all kept
    // for those a joiner asks for again (kShareWant).
    void share_state(uint64_t frame, uint32_t raw_size, std::vector<ShareChunk> chunks);
    // Whether a machine still waits for every board's state (a spectator: sent whole).
    bool state_wanted() const;
    // A helper: the frame the host asked for every board's state at (0 none; once).
    uint64_t take_share_capture();
    uint64_t share_helper_frame() const; // (the frame asked for, still: share_offer's)
    // A helper: its own chunks of that frame's state; those the plan gives it and whose hashes are the plan's sent to
    // the joiner (once the plan is here), the others said it can't (kShareCant: the host sends them).
    void share_offer(uint64_t frame, std::vector<ShareChunk> chunks);
    // One board a PC: ask seat `seat` for its own board's state at the end of `frame` (Callbacks::board); and send ours,
    // asked (Callbacks::board_wanted; compressed).
    // A joiner or spectator that saw the game's Communication error just after its join: the host asked to save a
    // problem report of its own (Callbacks::report_wanted), with its recording from the game's start: the error came
    // with the state, so the room's history before it is the joiner's report's missing half (reports 6919 and 7307,
    // 2026-11-24: neither could be replayed to a cause from the joiner's bundle alone). Once is enough: the caller's.
    void ask_report(uint64_t frame, const std::string& why);
    // A joiner watching (too slow to meet the room yet) fallen far behind it: every board's state asked of the
    // authority again, as a machine out of step does (Callbacks::resync then), rather than keeping every input since
    // (docs/slow-players.md, step 4). Once at a time; nothing for the host or before the game has started.
    void ask_fresh_state();
    // (`whole`: no copy of its board here to put its backup on (a player who joined in progress, its base still to come):
    // its whole state asked for, not "my backup", which couldn't be loaded here: net-cases g6o/g6vlo, 2026-12-08)
    void want_board(uint8_t seat, uint64_t frame, bool whole = false);
    void send_board(uint8_t seat, uint64_t frame, std::vector<uint8_t> state);
    // Leaving a game in progress: this machine's board's state at the end of `frame` will go to every other (send_board),
    // then the goodbye (leave), so that each runs its cabinet on whole from it (Callbacks::parting).
    void announce_parting(uint64_t frame);
    // Stepping aside (docs/slow-players.md, step 7: this PC too slow for the room, the room held for it): our inputs ours
    // to `frame` (at least as far as they have gone out), then our cabinet open (idle, filled by the authority) and kept
    // for us; this machine a joiner of its own seat from there (watching; take_seat when it keeps up). Our board's state
    // at the end of `frame` goes to the others as a parting's (send_board). False: not now (not playing, already aside,
    // or `frame` past our inputs sent).
    bool step_aside(uint64_t frame);
    // Stepped aside, our cabinet not ours again yet.
    bool stepped_aside() const;
    // Running, every board's state asked for (out of step, or watching far behind) and not come yet.
    bool state_asked() const;
    // The room as it is, in a number that changes whenever it does: the host, and each seat's player there or not, its
    // cabinet open or taken, dropped or gone (tools::net_frame::SlowPlay: a measure the room changed in let go).
    uint64_t room_signature() const;
    // Something sent on the reliable channel not yet acknowledged by every machine still there (a parting state: wait
    // for it before leaving).
    bool sending() const;
    // One board a PC: our own board's backup at the end of `frame` to seat `seat` (whole, or the pages changed since
    // the last sent it: tools::backup), so that the others can run it on from there if this machine is lost; and
    // asking seat `seat` for its whole next (ours of it is missing what its changes are from).
    void send_backup(uint8_t seat, uint64_t frame, std::vector<uint8_t> backup);
    // Every backup queued to seat `seat` (a player's, or a spectator's kWatcherBase + n) acknowledged: false while the
    // last is still on its way (its next is then held back and its changes sent together later: issue 30's pile).
    bool backup_through(uint8_t seat) const;
    void want_backup(uint8_t seat);
    // One board a PC's check: our own board's part of its link packet `seq` (packed: tools::NodeCheck) to every
    // other player, reliably, so that a machine making our board's packets (side runs) can compare its own with them.
    void send_node(uint64_t seq, std::vector<uint8_t> node);
    // Team voice (what is in it: net/voice_link.hpp): `data` to seat `seat`'s player, a datagram of its own, once (one
    // lost is lost: never the reliable channel, nothing waits for it). Players only, never a spectator.
    void send_voice(uint8_t seat, const std::vector<uint8_t>& data);
    struct VoiceDatagram {
        uint8_t seat = 0;
        std::vector<uint8_t> data;
    };
    // The voice datagrams come since the last call (at most kVoiceKept: the oldest go first).
    std::vector<VoiceDatagram> take_voice();
    static constexpr std::size_t kVoiceKept = 64;
    // Our seat (0xFF: none yet, or a spectator).
    uint8_t own_seat() const;
    // Tests: our own inputs sent to the others `frames` frames' time (1/60 s each) after they're set, as a slow
    // network's (the others, with rollback, run on on guesses meanwhile).
    void hold_inputs(uint64_t frames);
    // Tests (gamerun --net-history): every seat's inputs of frames first .. first + n - 1 as if this machine had
    // played them (a room that has run a while: what it sends a player joining it), the input callback not told
    // (its boards start from a state after them). Called once the game has started, before our first input.
    void preload_history(uint64_t first, const std::vector<std::vector<InputBytes>>& frames);
    // A player joined in progress, its boards caught up with the others':
    // its cabinet is its own from a frame the authority chooses (until
    // then, none; Callbacks::taken). `at`: the frame it asks for instead, where it will have caught up (still
    // catching up, faster than the game: tools::net_frame::CatchUp::take_at); the authority's own choice if later.
    // `frame` and `rate` (frames a second): where it is and how fast it runs, for the authority to work the meeting
    // out from where the room really is (the later of that and `at`).
    void take_seat(uint64_t at = 0, uint64_t frame = 0, double rate = 0);
    // Joined in progress: the frame our cabinet is ours from, once the authority has said (0: not yet, or not joined
    // in progress).
    uint64_t seat_from() const;
    // Joined in progress: our cabinet asked for, the authority's answer not here yet.
    bool seat_pending() const;
    // Our cabinet ours from seat_from(), which we won't reach before the room does (catching up slower than measured):
    // asked of the authority (kPostpone) to move it to `at` (a new meeting, as take_seat's, with `frame` and `rate`), or,
    // `at` 0 (not gaining on the room), not to hand it over after all: watching then, the seat kept, taken again by the
    // usual rules (take_cancelled says so, once). Too near for the room (kPostponeLead): refused, ours from there as
    // before. Our own inputs from seat_from() are held back until the answer. False: not asked (none to move, or one
    // asked already).
    bool postpone_seat(uint64_t at, uint64_t frame, double rate);
    bool postpone_pending() const;
    bool take_cancelled();
    // Seat `seat`'s inputs are in up to (not including) this frame.
    uint64_t inputs_known(uint8_t seat) const;
    // Whether this machine makes seat `seat`'s inputs of `frame` itself (its own; an empty cabinet's, as the
    // authority): never guessed (rollback's lazy snapshots don't wait for them).
    bool fills_inputs(uint8_t seat, uint64_t frame) const;
    // Every input from `frame` on, again through Callbacks::input (a
    // machine running on from a state, its table made afresh). `first`, if given, runs before them under the same
    // lock as the inputs coming in: the table cleared there, no input that comes meanwhile set before the older ones
    // (a table starts at the first frame set: one come between a clear and the feed left every frame before it out for
    // good, and the board waited for ever, net-cases -Players 4 g22e, 2026-12-03).
    void feed_inputs(uint64_t frame, const std::function<void()>& first = {});
    bool running() const { return started_; }
    // Our cabinet ours: from the start, or (joined in progress) once taken.
    bool seated() const;
    // Joining or watching: the host (or the room's new host) has let us in; hosting: true.
    bool greeted() const;
    // Not let in yet: whether the host's own packets come (it is there, the lobby told it of us: then only the way to it is
    // missing), and which ways were asked, for the log.
    struct JoinTries {
        bool host_heard = false;
        std::string text;
    };
    JoinTries join_tries() const;
    // The host: the game's stage, for the lists (the LAN's beacon, GameInfo::stage; the window's lobby update): 0 not
    // playing, 1-3 stages 1-3, 4 the final stage (the window reads it from the game: kStageNames there); `area` the game's area number (its table at 0xA1D24), 0 unknown.
    void set_stage(uint8_t stage, uint8_t area);
    // The host: the room's arcade difficulty + 1 (the master cabinet's setting, which linked play uses; 0 not known),
    // in the LAN's beacon (GameInfo::difficulty).
    void set_difficulty(uint8_t difficulty);

    // This machine's player's inputs, set at the end of `frame` (in order;
    // frames skipped hold the last).
    void local_input(uint64_t frame, const InputBytes& in);
    // The boards' hash at the end of `frame` (compared between machines).
    void report_hash(uint64_t frame, uint64_t hash);
    // Leave (a goodbye to the others).
    void leave();
    // Tests: stop at once without a goodbye, as a machine that crashed or
    // lost its network (the others drop it after kDropAfter).
    void vanish();

    // Rollback's time sync (tools::NetPlay::lead): by seat, its inputs in up to (not including) this frame, the round
    // trip (ms, -1: none) and how long since anything came from it (ms; -1: not a machine in the game).
    struct PeerTiming {
        uint64_t next = 0;
        int rtt = -1, quiet_ms = -1;
        int delay = -1; // (its input delay, as its status last said: `next` is that many frames past its game; -1: unknown)
        // Where that machine itself is: the next frame of its own inputs, as its last datagram said (every datagram
        // carries it, the backlog still on its way or not; 0: none yet), how long ago that came (ms, -1: never), and
        // whether its cabinet is a player's (not an open seat the authority fills). For the room's frame
        // (tools::NetPlay::room_frame): a joiner's catch-up judged against where the room is, not the inputs received.
        uint64_t own = 0;
        int own_age_ms = -1;
        bool playing = false;
    };
    std::array<PeerTiming, kMaxSeats> timing() const;
    // How it goes, for an overlay: round trip to each seat (ms, -1: none).
    std::array<int, kMaxSeats> round_trips() const;
    // What a player's machine is and how it plays, for the overlay (the network status list): sent to the others as
    // it changes (set_status) and every 2 seconds (a player who joins later has it soon).
    struct Status {
        enum class Platform : uint8_t { unknown, windows, macos, linux_os, android };
        enum class Boards : uint8_t { unknown, every, one };  // every board run here, or only its own (one board a PC)
        enum class Net : uint8_t { unknown, delay, rollback }; // inputs waited for, or guessed and gone back for
        Platform platform = Platform::unknown;
        Boards boards = Boards::unknown;
        Net net = Net::unknown;
        int16_t delay = -1;       // input delay, frames (-1: unknown)
        bool auto_delay = false;  // chosen by Auto
        int8_t catch_up = -1;     // joined in progress: percent caught up with the others (-1: not catching up)
        // joined in progress, too slow to meet the room: watching it, the seat kept (its character idle, the room
        // playing on) until this PC keeps up (docs/slow-players.md, step 4)
        bool watching = false;
        // The room timing plan (docs/room-timing.md): the most frames late this machine can guess without hitches
        // (-1: unknown; 0: no rollback), set by the program; and its round trip to each seat (ms, -1: none), filled in
        // by the session as it sends (its own measures), for the authority's plan.
        int8_t room = -1;
        // and the least input delay this machine wants for its own buttons (frames): raised while its re-runs after wrong
        // guesses stutter (each re-run frame is every cabinet's whole board here: costly), the plan never below it
        int8_t floor = 0;
        std::array<int16_t, kMaxSeats> trips{-1, -1, -1, -1};
        // and each seat's jitter here: how much later than usual its late buttons come (ms: the 95th percentile of their
        // lateness less its median, measured where they arrive; kNoJitter: not yet), set by the program: the margin the
        // authority adds to that way (docs/room-timing.md)
        static constexpr int16_t kNoJitter = INT16_MIN;
        std::array<int16_t, kMaxSeats> jitter{kNoJitter, kNoJitter, kNoJitter, kNoJitter};
        // and the seats it reaches through its own relay (a bit each), filled in by the session as it sends: to them it
        // comes from an address like any other (SeatView::link)
        uint8_t relayed = 0;
        bool operator==(const Status&) const = default;
    };
    // The room timing plan in use (docs/room-timing.md, tools/room_timing.hpp): each seat's input delay and offset
    // (frames its game runs ahead of the room's clock), as the authority last sent it (kPlan), `seq` its number.
    struct Plan {
        uint32_t seq = 0;
        std::array<int8_t, kMaxSeats> delay{}, offset{};
        bool operator==(const Plan&) const = default;
    };
    // The authority: a new plan to every machine (and this one's). Others: nothing.
    void send_plan(const std::array<int8_t, kMaxSeats>& delay, const std::array<int8_t, kMaxSeats>& offset);
    std::optional<Plan> plan() const;
    // This machine is the room's authority now (the plan's, the empty cabinets', the seats handed over).
    bool authority_here() const;
    void set_status(const Status& status);
    // Each seat of a game in progress, for an overlay.
    struct SeatView {
        enum class State : uint8_t {
            none,    // not in this game (beyond its seats)
            open,    // no player has taken it yet
            me,      // this machine's player
            joining, // a player joined in progress, catching up (the cabinet not theirs yet)
            playing, // a player's
            gone,    // its player dropped (or left: `left`); the character stands idle
        };
        State state = State::none;
        std::string name; // the player's (gone: the one who was)
        std::string country; // theirs, two lower-case letters ("" unknown)
        uint64_t player = 0; // (the host: which player is in the seat, for remove(); 0 elsewhere)
        bool left = false; // gone after saying goodbye
        int round_trip = -1; // ms (-1: not measured yet)
        Status status;       // as its machine last said (ours: set_status's)
        // How this machine reaches the player: on the same network (a private address: a LAN, a hotspot, this PC),
        // straight over the internet, or through the TURN relay (ours or theirs). none: ours, not reached yet, or a
        // spectator's view (the host's seats).
        enum class Link : uint8_t { none, lan, direct, relay };
        Link link = Link::none;
        bool same_public = false; // (direct, to this machine's own public address: one home's two PCs, through its router)
        // A player joining the game in progress (state joining): receiving the state (as far as this machine, the
        // host, has it acknowledged), then catching up (as its machine says), in percent; none: neither yet.
        enum class Joining : uint8_t { none, receiving, catching_up, watching };
        Joining joining = Joining::none;
        int progress = -1;
    };
    std::array<SeatView, kMaxSeats> seats() const;
    // Joining a game (this machine): asking (the host not answered yet), receiving its every-board state (bytes of
    // total), then seating (the state in: catching up and taking the cabinet, until it's ours); none otherwise.
    struct JoinProgress {
        enum class Stage : uint8_t { none, asking, receiving, seating };
        Stage stage = Stage::none;
        std::size_t bytes = 0, total = 0; // (receiving; total 0: not known yet)
    };
    JoinProgress join_progress() const;
    // A player joined in progress whose cabinet isn't theirs yet (catching up): sent no board backups meanwhile,
    // which they don't run on, and which, MBs, would hold up the messages behind them (their cabinet's handover).
    bool joining(uint8_t seat) const;
    // This machine hosts the room: from the start, or since the host left a
    // game in progress (host migration: the lowest seat still connected).
    bool hosting() const;
    // Every other player gone silent at once, none with a goodbye, the host among them: our own connection lost, or
    // theirs; nobody here can tell (issue 52). With hold_when_alone (an internet game whose room the frontend can look
    // up on the lobby: tools/room_return.hpp) the game is held: the frontend stops its frames while held(), and either
    // goes back to the room (another session, this one left) or calls go_on(), hosting the room from there as after
    // any host gone. Without it, or with anyone else still here: the host's change at once, as ever.
    // And the room's own host, losing its last players the same way: it can't tell their connection gone from its own.
    // Its game goes on while the frontend asks the lobby (lost(), not held()): stand_still() once the answer says its
    // own was gone, or none comes; go_on() when the room is ours still. A player back meanwhile settles it by itself.
    struct Lost {
        std::string who;      // the host's name (ours: the player's lost last)
        bool several = false; // others lost with it
        bool ours = false;    // we hosted the room
    };
    void hold_when_alone(bool on);
    bool lost_everyone() const { return lost_.load(std::memory_order_relaxed); } // (lost() has something; no lock)
    void stand_still();
    // A secret of this machine's, for the lobby alone: our room listed again over another connection (docs/netplay.md).
    uint64_t room_key() const;
    bool held() const { return held_.load(std::memory_order_relaxed); } // (no lock: asked each frame)
    std::optional<Lost> lost() const;
    void go_on();
    // Joining: why the host refused us ("": it didn't).
    std::string refused() const;
    // The host: its room's beacons reach no one (net::Announcing): a room on this network can't be found.
    bool unannounced() const;
    // The seat whose machine hosts the room now (host migration changes it; 0xFF: not known yet).
    uint8_t host_seat() const;
    // A player in a room whose game hadn't started: the host closed it (or
    // went quiet). The frontend leaves it.
    bool room_closed() const;
    // The host, before the start: the player in `seat` out of the room (`player`: the one shown, SeatView's; false: not
    // now, or someone else is there now). It is told (removed() there); the seat is free for another player.
    bool remove(uint8_t seat, uint64_t player);
    bool removed() const;

    // ---- Internet play (with the lobby, net::LobbyClient) ----
    // Our address as a STUN server sees it (our router's), found in the
    // background: another machine can try it.
    void find_public_address(const Address& stun_server);
    std::optional<Address> public_address() const;
    // A relay address on a TURN server (its short-lived credentials from the
    // lobby), for when routers won't let us through to each other.
    void use_relay(const std::vector<Address>& turn_servers, const std::string& username, const std::string& password);
    std::optional<Address> relay_address() const;
    // Why there is none ("" while it is being asked, or none was given).
    std::string relay_error() const;
    bool relay_asked() const; // (being asked now: its ports tried in turn, 3.5 s each)
    // Joining or watching, not let in yet: the host's addresses as the lobby has them now (asked again).
    void host_at(const std::vector<Address>& addresses);
    // Every address another machine may reach us at (this machine's own on
    // its networks, our router's, the relay's), with our game port.
    std::vector<Address> candidates() const;
    // The host: a player joining from these addresses (the lobby says):
    // datagrams to them now open our router to theirs.
    void expect(const std::vector<Address>& addresses);
    // And its country as the lobby has it (Cloudflare's; never what a game says of itself): the player's who
    // joins from one of those addresses, which the roster passes on to every machine.
    void expect(const std::vector<Address>& addresses, const std::string& country);
    // Seats reached only through a relay (ours or theirs), for an overlay.
    std::array<bool, kMaxSeats> relayed() const;

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
    std::string error_;
    std::atomic<bool> started_{false};
    std::atomic<bool> held_{false}, lost_{false};
};

} // namespace net
