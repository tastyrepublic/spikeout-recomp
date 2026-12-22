# Online play design

## How Spikeout multiplayer works on the arcade hardware

Each Spikeout cabinet is **one player**: one board, one joystick and four
buttons. Two to four players means two to four complete Model 3 boards,
linked through their network boards (mapped at `0xC0000000`). The game code
on each board exchanges state with the others every frame over that link.

So "four players on one PC" is not a mode the game has: it means running
four boards and a virtual link between them. See
[hardware-notes.md](hardware-notes.md#network-board-0xc0000000).

## Mode A: one board per player, link carried over the network

This is what Supermodel's `SimNetBoard` does: every PC runs one board, and
network board traffic is forwarded to the next cabinet in a ring over TCP.

- **Pros:** cheap (one board per PC); uses the game's own netcode; matches a
  known-working reference, so it's the right **first** milestone.
- **Cons:** the link expects cabinets on a local cable. Each frame waits for
  the neighbor's data, so it is effectively lockstep: fine on LAN or very low
  ping, stutters on ordinary internet connections.
- **Measured (2026-10-25):** the game tolerates about 4 ms of game time on
  the link one way (at 5 ms both cabinets stay on NETWORK CHECKING; see
  `fidelity.md`, network board), because the firmware makes several round
  trips each frame. Carried with the link's time kept exact (a packet
  arrives a fixed delay after it was sent, as `m3::LinkRing` does), the
  game would run the same whatever the network, but at most about
  (that delay) / (the network's delay) times real time: a wired LAN
  (0.2-0.5 ms) keeps up, a Wi-Fi hotspot (often 2-10 ms, with spikes)
  would not. So local play, hotspots included, goes through Mode B first,
  delay-based; Mode A waits (owner's decision).

## Mode B: rollback, every PC simulates all boards

Every PC runs **all** the linked boards (2–4) plus the virtual link inside
one process. Only controller inputs go over the network. Missing remote
inputs are predicted; when the real ones arrive and differ, every board is
restored to the last confirmed frame and re-simulated (GGPO style).

- **Pros:** responsive over the internet; spectators are easy (they receive
  confirmed inputs only); the same machinery gives local multiplayer on one
  PC (all inputs local, one window or split screen per player).
- **Cons:** N boards of CPU work per frame, more during rollback. Native
  recompiled code makes this realistic, and only the local player's board
  needs its graphics actually rendered — the others only need the Real3D
  state the CPU can observe.

### What Mode B needs from the runtime

1. **Determinism.** Same starting state + same inputs = bit-identical
   results on Windows, macOS and Linux, x86-64 and ARM64:
   - PowerPC floating point emulated exactly (rounding modes, `fres`/
     `frsqrte` estimates, fused vs. unfused multiply-add). Build with
     `-ffp-contract=off`, never fast-math.
   - No host time, thread scheduling or uninitialized memory reaching game
     state; the virtual link delivers data at fixed points in the frame.
   - Sound may run separately only if it never feeds back into the main CPU.
2. **Fast save/restore for N boards.** Per board: CPU registers
   (`ppc::CpuState`), 8 MB work RAM, backup and security RAM, Real3D/Tilegen
   memories, device registers, network board state. With 4 boards that's
   well over 32 MB, so saves must copy only dirty pages.
   **Measured (2026-10-25)**, a state of one board is 29.1 MB: work RAM
   8.4 MB, the Real3D's memories 17.8 MB, tile RAM, backup and security
   RAM 1.3 MB, the sound board 1.2 MB (left out for a board run without
   sound), the network board 0.2 MB. Compressed (zstd, its default level,
   75-140 ms) it is 2.8 MB (the title) to 5.0 MB (attract mode, frame
   3000). From one frame to the next only 3-28 KB change (30-85 4 KB
   pages of work RAM, 7-18 of the Real3D's); as a delta against the frame
   before, compressed, that is 6.5 KB (title) to 26 KB (attract), and
   108 KB over a second (60 frames). So a resync over a LAN or hotspot
   (whole states, compressed: 3-5 MB a board) takes a second or so, and
   rollback can keep a frame of every board in well under a megabyte if
   the bus and the Real3D note the pages they write.
   Linked boards' states (the packets on their way) work: see
   `fidelity.md`, network board.
3. **Render separation.** Re-simulated frames are never drawn or heard.
4. **Desync detection.** Peers exchange a state hash every N frames.

### Measured: four boards on one PC (2026-10-21)

Spikeout is one player per cabinet, linked lock-step every frame, so four
players are four boards, and Mode B runs all of them on every PC. On an
i7-8700K (6 cores), `gamerun`, 4 linked boards (board 0 master), attract
mode, emulation only:

| Run | Speed |
|---|---|
| 1 board, as now (2D drawn, sound boards run) | 1.95x real time |
| 1 board, `--no-2d --no-sound` | 4.34x |
| 4 boards taking turns (one thread at a time) | 0.35x |
| 4 boards, `--parallel` (at once, meeting every 8 lines) | 1.30x |
| 4 boards, `--parallel --no-2d --no-sound` | 2.53x |

- **Parallel boards** (`tools::Turns` parallel, `m3::LinkRing` deferred):
  every board runs a slice at once; what they send is held and handed on in
  board order when all have reached the slice's end, so a packet takes at
  least a slice (8 lines, about 0.33 ms) to arrive. The ring still comes up
  (status 1 `0x2081`-`0x2084`, about 1,375 packets each way in 17.8 s), and
  three runs gave identical reports (each board's CPU registers, cycles,
  EEPROM, network state). The slice length matters little (4 lines 1.21x,
  16-64 lines about 1.35x): the boards wait for the slowest at each meeting.
- **A remote cabinet needs no 2D or sound**: the tile generator's drawing and
  the sound and music boards only make pictures and sound, which the game
  never reads back. Without them the game's state is identical (the same
  report line for line) and a board runs more than twice as fast.

So on this PC a session (the local board drawn and heard, the others not)
runs at roughly 2x real time: enough for delay-based play (inputs sent a few
frames ahead, nothing re-run), and for rollback of a frame or so. Deeper
rollback, slower machines (a Steam Deck) and spectators re-running the game
need more: cheap save states, then profiling the game's own emulation.
Mode A (a board per device, at single-board cost) would suit weak devices,
but only on a wired LAN (see Mode A above), so it waits.

## Session model (Mode B), as built (2026-10-25)

Delay-based, every machine running every board; our own code, no netcode
library (`src/net/`, `tools/netplay.hpp`).

- **Seats:** the host's cabinet is seat 1, the link's master (link setting
  1); players take the next free seat as they join (slaves, setting 2); the
  ring goes in seat order. 2–4 players.
- **The start:** the host's Start powers every machine's boards on at once,
  from the host's clock. Each board starts from its own player's cabinet:
  every player's machine sends the host its settings EEPROM and backup RAM
  (the window: its first cabinet's) as it joins, and the start carries all
  of them to everyone. The country is set to the host's on every board, as
  linked cabinets must share one (a new cabinet, with no settings yet,
  starts as the host's). After the game each machine keeps its own
  player's board as its cabinet (its country back as it was), as a cabinet
  keeps what it played. Only machines with the same build (the ROMs
  sampled, the recompiled game, the protocol: `tools::build_id`) can join.
- **Boards:** all of them run in each process at once, meeting every 8
  lines, the link's packets a slice late (`gamerun --parallel`); only the
  local player's board draws its 2D and 3D and runs its sound.
- **Inputs:** each player's inputs set at the end of a frame (for the
  next, `tools::InputTable`), `input delay` frames ahead, and sent to every
  other machine (UDP, every frame not yet acknowledged sent again until it
  is, the others' passed on too). A board waits at the end of a frame until
  every player's inputs for the next are in. Input delay 0 is as the
  arcade (a frame waits for the network once, about a millisecond on a
  LAN); a setting gives 1–4, or Auto (chosen at the start from the round
  trip: 0 within about 8 ms one way; not yet adjusted during play).
- **Checks and recovery:** every 120 frames each board's main RAM hash
  goes to the others. A machine whose boards differ from the host's asks
  for every board's state (a linked save state, zstd-compressed: 2-9 MB
  for two boards), runs on from it unpaced until it has caught up, and the
  game goes on; the others only wait for its inputs meanwhile.
- **Drops:** a player not heard from for 3 s (or who says goodbye): the
  lowest seat still there stops everyone taking that seat's inputs from it,
  asks how far each has them, gets them as far as anyone has, and announces
  the frame from which the seat has none. Its character stands idle and the
  game goes on, the same on every machine; the cabinet is then free.
- **Empty cabinets, joining in progress:** every cabinet of a game is
  powered on at the start, as in an arcade, whether a player has it or not:
  the host can start alone, the others standing in attract mode. A cabinet
  no player has gets inputs of none from the authority (the lowest seat
  still connected), sent as anyone's. A player can join the game in
  progress (listed "playing" nearby and in the lobby while a cabinet is
  free): the host sends the start and every board's state, the inputs
  since come as usual, the new player's boards run unpaced until they have
  caught up, then the authority hands the cabinet over from a frame a
  little ahead (8 frames). The cabinet is played as it was set up (not
  from the joiner's own, which isn't kept afterwards either). Sound: the
  joiner's cabinet comes with the host's own sound board (since
  2026-10-30, below: "Decided and done"), its music the host's track; it
  had come with one that never ran, silent until a reload.
- **Finding games, on this network:** a host broadcasts on every network
  this machine is on (port 47326, once a second); "Join a game nearby"
  lists them. No internet needed (a LAN, one device's hotspot). A host
  leaving says so to the same networks (`kClosed`, with its port: the game
  may go on at its next host's), and every list drops the game at once; a
  host gone without a word leaves it 3 s after its last broadcast. The
  arcade link's rooms do the same (port 47327). Broadcasts getting out to
  no network for 3 s (no network; an iPad's Local Network permission off)
  are said in the room's Status; one address of several failing is only in
  the log (an iPad's 255.255.255.255, which iOS blocks: not sent there).
- **Finding games, on the internet:** the lobby, a Cloudflare Worker with
  one Durable Object (`lobby/src/index.js`, free plan; WebSocket hibernation
  so idle players cost nothing). Hosting gives a 6-letter code; a game is
  listed for anyone with the same build, or private (by its code only).
  Names only, no accounts. The lobby's address is fixed in the build
  (CMake's `SPIKEOUT_LOBBY_URL`), not the player's to change.
- **Connecting over the internet:** each machine learns its router's
  address from Cloudflare's STUN, and sends the lobby every address it may
  be reached at (its own, its router's); both sides send to all of the
  other's at once (the host as the lobby tells it of a joiner), which opens
  most home routers ("hole punching"), and keep to the first that answers.
  When routers won't allow that, Cloudflare's TURN relay: the lobby hands
  out short-lived credentials (its key kept in the Worker's secrets) and a
  machine takes a relay address the others can send to; a direct path is
  preferred as soon as one works. Mode B's traffic is a few KB a second a
  player, so a relay costs little.
- **The window:** Esc, Network play: players, input delay, host on this
  network or on the internet (listed or private), join a game nearby or on
  the internet (the lobby's list, or by code: a letter at a time, pads
  too). The lobby page shows the code, the seats and Start (the host) or
  Leave. In a network game the menu doesn't pause (the others play on;
  this player's controls are let go meanwhile), and save states, recording
  and the arcade settings are off.

How it was proven (2026-10-25, one PC):

- Two `gamerun` processes over this machine's network, found by LAN
  discovery, give the same reports for both boards and the same sound
  (both boards', byte for byte) as one `gamerun --boards 2 --parallel` with
  the same presses (board 1's reached the host only over the network); the
  same with `--input-delay 2`; and with a player who leaves at frame 1316,
  the host announces it idle from 1317 and plays on to the end.
- The same through the lobby run here (`wrangler dev`): a private game
  joined by its code, the same reports and sound again.
- Two windows: one hosts on this network, the other finds it nearby and
  joins; both play from power-on to frame 1500 with every hash check
  equal, each showing its own cabinet.
- Keeping each player's board after the game (two portable windows, each
  with its own cabinet files: the host export and coins, the joiner Japan
  and free play, with no saved data yet). The host leaves from the menu at
  about frame 970: it keeps seat 1's board as its cabinet; the joiner plays
  on with the host standing idle, then its window is closed: it keeps seat
  2's board, its settings back to Japan and free play (its board played as
  export, the host's country), and now has saved data of its own.

- Joining in progress (2026-10-26): the host starts alone (`gamerun
  --net-host ... --net-start-alone`), a second gamerun joins 8 s later,
  gets every board's state at frame 897 (4.6 MB packed) and takes cabinet
  2 from frame 957; its presses (coin and start at 2000-2060) reach the
  host only over the network. The host's run to frame 3000 is the same,
  reports and both boards' sound byte for byte, as one `gamerun --boards
  2 --parallel` with those presses (board 1 idle before them); the
  joiner's game state is the same too (its report differs only in
  gamerun's own counters, kept from where it began). Two windows: one
  starts alone, the other finds it "playing" nearby 15 s later, joins at
  frame 945 (5.3 MB), catches up in about a second and has cabinet 2 from
  frame 1008, every hash check equal.
- Recovery (2026-10-26): a 2-player gamerun game in which the joiner
  alone pokes a byte of board 0's RAM at frame 1500: both see the
  difference at frame 1560, the joiner gets every board's state at 1563
  and runs on; no check differs after, and the host's run is the same as
  the one-process reference, reports and sound byte for byte. In two
  windows (`SPIKEOUT_TEST_POKE=0:100800=5A@900` on the joiner's): the
  difference seen at frame 960 on both, the joiner put back in step at
  963 (5.8 MB), no check differing after.

- The lobby deployed (2026-10-26) to the owner's Cloudflare account,
  `wss://spikeout-lobby.spikeout-lobby.workers.dev/v1/lobby` (the build's
  `SPIKEOUT_LOBBY_URL`; its workers.dev subdomain registered by that first
  deploy). Two gamerun processes through it: a private game joined by its
  code, every hash check equal; two windows: one hosting a listed game on
  the internet, the other joining it from "Join on the internet".

- The relay (2026-10-26): the TURN key's two secrets set on the Worker
  (`npx wrangler secret put TURN_KEY_ID` and `TURN_KEY_API_TOKEN`, the
  values typed by the owner). The lobby now hands out credentials and
  each machine takes a relay address. With `SPIKEOUT_TEST_RELAY_ONLY=1` on
  the host (it offers only its relay address and takes only what comes
  through it), two gamerun processes play 600 frames all through
  Cloudflare's TURN, every hash check equal. Found doing so: the relay
  refuses a permission request naming a private address (a LAN one), so
  only public addresses are asked for, one a request.
  (`SPIKEOUT_NET_DEBUG=1` prints the relay's answers.)

Not done yet:
play between two different networks (hole punching and the relay are
tested only against Cloudflare's STUN from here); input delay adjusted
during play; spectators.

Built (the owner's design, 2026-10-26): a network status display in the
window, only in network games, with a "Network status" setting under
Show FPS (on by default; settings.ini `show_net`). It sits at the top
right under the FPS counter, in its style (yellow `#ffd34a`, black
outline). One row per seat: "1P YOU" (no ping), others with the round
trip in ms and, right of it, phone-style signal bars (4 under 40 ms
green, 3 to 80, 2 to 140 yellow, 1 over 140 red, none until measured;
tuned after the two-network test; narrow, the tallest as high as the
capitals, on the text's baseline: the owner's adjustments). No separate
messages: a row shows JOINING while a
player joining in progress catches up, JOINED (green) for 4 seconds then
its bars, LEFT for 4 seconds then OPEN (a goodbye), IDLE (grey) while a
player who went quiet is dropped, WAITING for a free seat while hosting
(OPEN to the others). From `net::Session::seats()`, 4 times a second
(`ui::Menu::set_net`). Seen working: WAITING, bars and ms, IDLE after a
joiner was stopped, a game joined by code. Not yet seen: JOINED and LEFT
on screen (they last 4 seconds).

Flags, the game's name, the delay, a speed in the lobby's list (2026-11-01,
the owner's design from mock-ups; uncommitted when written):
- Each seat's flag between the seat and the name ("2P [flag] ALEX"), as
  tall as the text's capitals; a seat without one keeps its room, so the
  names line up. The flags are vf3-recomp's (`assets/ui/flags.png` and
  `flags.rcss`, 48x36 sprites of flag-icons by Panayiotis Lipiridis, MIT:
  `assets/ui/flags-LICENSE.txt`; made by vf3-recomp's
  `tools/flags/make_flags.py`), embedded, and served to RmlUi by a file
  interface (`ui/menu.cpp`); the renderer reads PNG as well as BMP (SDL
  3.4's `SDL_LoadPNG_IO`).
- A player's country is only ever the lobby's (Cloudflare's, as VF3 does:
  never what a game says of itself). The lobby's welcome gives each player
  its own, `joiner` gives the host each joiner's (`Session::expect` with
  the country, matched by the addresses the lobby gave), and the host's
  roster passes every seat's on (a joiner keeps its own from its welcome).
  A game joined on a LAN has no lobby: its joiners have no flag.
- Above the seats in a game: its name and room ("ALEX · ROOM J7YKXP"; the
  name alone on a LAN) and a "DELAY nF" pill. A "ROLLBACK n" pill is drawn
  by `ui::NetPills` but not shown: network play has no rollback yet.
- The join list: each internet game's host flag, then on the right the
  same signal bars and "~N ms", an estimate the lobby makes from how far
  apart Cloudflare puts the two players (light in fibre over a route half
  as long again, plus 5 ms: Bangkok-Tokyo ~74, London-New York ~89;
  `estimate` in `lobby/src/index.js`), with no traffic to the host; the
  help line says it's an estimate and the real one shows in the game. The
  list is nearest first among waiting games, then among those in progress.
  Measuring it for real before joining was turned down: it would give
  every listed host's address to anyone browsing.
- Seen in the window against a local lobby (`wrangler dev`, which says
  every player is in GB at one place): the join list's flag, bars and
  "~5 ms"; in the game both seats' flags (the host's through the roster),
  the name and room line and the delay pill; on a LAN the host's flag and
  none for the joiner. The lobby with these changes isn't deployed.

The host leaving (2026-10-27, the owner's choices):
- Before the game starts, the room goes with the host: its goodbye (or
  silence for kDropAfter) closes it for the others (Session::room_closed),
  who leave it and see "THE HOST CLOSED THE ROOM" where the room's line
  was (gamerun: "the host closed the room", exit). Seen with two windows.
- In a game in progress, the room goes on (host migration): every machine
  takes the lowest seat still connected as the room's host (host_seat, the
  same rule as the authority). It welcomes players, sends the roster and
  the start, and the boards' state to a player catching up (any machine
  can), announces the room on its networks, and (the frontend, seeing
  Session::hosting) lists it on the lobby again. The others take room news
  from host_seat, not seat 1; a player joining learns it from the welcome;
  free seats, the old host's included, can be taken. The authority is now
  the room's host while it's connected (else the lowest connected seat,
  leaving out a player joined in progress who hasn't its cabinet yet: else
  the new player in seat 1 would have been in charge before catching up).
  Proved: unit tests (closing before the start; the host leaving, a player
  joining through the new host, its seat taken, inputs right), and gamerun
  on this network: the host left at frame 900, A hosted the room, B
  (started later) found it by name at A, took seat 1 from frame 2995, both
  to frame 4000, no hash check differing. And in two windows: the host
  closed, the joiner hosting the room.
- The lobby remembers a room in progress whose host went (30 minutes:
  ROOM_KEPT, Durable Object storage); a player of it, hosting it now, lists
  it again under the same code, name, seats and listing (`host` with
  `takeover: code`, matched by the room's session, which only its players
  know); else a new code. lobby/test: the takeover, and a stranger refused.
  Deployed by the owner (2026-10-27). Through it: H hosted privately
  (KKFXVU), A joined by the code, H left at frame 900, A hosted and listed
  it again ("on the lobby as KKFXVU (taken over)"), B joined by that same
  code, took seat 1 from frame 2991; no hash check differing anywhere.
  (Before the deploy it came back under a new code, and the old one found
  nothing: the fallback.)

Losing everyone at once (2026-12-19, issue 52's third problem, the owner's
choices):
- A player of an internet game who loses every other player at the same
  moment, with no goodbye, can't tell the host gone from its own connection
  gone. It was always taken for the host leaving: the player went on alone
  as the host of a second copy of the room, the real one often still there.
- Now (Session::held, asked for with hold_when_alone: only a player who
  joined by the room's code) its game stands still, dimmed, and the lobby
  is asked over a connection of its own whether the code still has that
  room (tools/room_return.hpp, tools/room_rejoin.hpp):
  - there: back in as a new player would, with another session beside the
    old game, which is left only once the room's game has come; what was
    played alone (the 3 s before the drop) goes;
  - gone, or its host not answering for 10 s while the lobby does: the game
    goes on here, this machine its host, listed under the old code if the
    lobby lets it go, else a new one;
  - full for 10 s: on here, under a new code;
  - no lobby: our own internet is down; asked again every 2 s for as long
    as it takes.
  "Continue without NAME", held 2 s (a press begun on that screen: Enter,
  Space, a pad's A or Start, a raw stick's button, the mouse or a finger on
  it), goes on alone at any moment, under a new code. The button is a pill
  that fills as the loading bars do, and names the key ("Hold ENTER to
  continue without NAME"; the pad's own name for A once a pad was used last);
  what going on means is said only while it's held, by the lobby's last
  answer: the room there, full, its host silent, or not known (offline). Not
  listed as it goes on ("YOU'RE OFFLINE, NOBODY CAN JOIN YET"): listed once
  the lobby answers, the code said then (the owner's choices, 2026-12-21).
- Never held: the host's goodbye; anyone else still heard (the room goes on
  at its next host, as above); a LAN game (no lobby to ask); a spectator.
  The room's own host: below.
- While held no room is announced on the LAN and the host's spectators
  aren't taken over; both from go_on() on.
- Also fixed: a lobby connection gone dead since the join left a new host's
  room on no list ("the lobby didn't answer"); another is made (list_again).
- gamerun does the same with the same code, but starts itself again rather
  than joining beside the old game (its boards are made once).
- Tests: unit tests (held, a goodbye, no lobby, a third player still here;
  each answer to its end), tools/room-return-tests.ps1 (gamerun and the
  window, through the real lobby: SPIKEOUT_TEST_LINE's cut, counted from
  the program's first session now, SPIKEOUT_TEST_LOBBY_DOWN=FROM-TO,
  SPIKEOUT_TEST_LOST_HOLD=SECONDS, gamerun --net-go-on SECONDS).

The host losing everyone (2026-12-20, the other side of the same cut; the
owner's choices):
- A host whose last players go silent can't tell their connection gone from
  its own either. Mostly it is theirs, so its game goes on while the lobby
  is asked (Session::Lost::ours, lost_everyone(); held() only once
  RoomReturn::stand_still()):
  - the room is still ours: on as it was, nothing shown; listed again under
    its code where our connection to the lobby died meanwhile;
  - no answer in 2 s: our internet is down; the game stands still, dimmed,
    as above, asked again for as long as it takes, then as here;
  - another machine hosts it now: into that room as a player, the old game
    left once the room's has come; its host silent, or the room full, 10 s:
    on here as the host;
  - a player heard again, or one joining, meanwhile: on at once.
- Several lost at once: asked again for 5 s, as the others' next host may
  not be listed yet.
- The lobby's `whose {session, key}`: the machines listing this session's
  room, how long each has (`ago`), but for the asker's own. Asked by the
  session, not the code: the old host's dead connection keeps the code on
  the lobby, so the next host gets a new one. Only a listing made since the
  loss counts (6 s of slack): a player who went on alone long before has the
  same session, and isn't the room.
- `host` with `takeover` and `key` (Session::room_key, random, told to the
  lobby alone): a machine's own room over a new connection, from its dead one.
- A lobby that doesn't know `whose` yet: on here, as before.
- Never: while a spectator or anyone else is still heard; a goodbye; a LAN
  game; arcade link.
- The host's lobby connection dying while its players stay (2026-12-20; the
  room was on no list until the host changed): the host pings it every 15 s;
  no answer in 10 s, or closed for 5 s, and the room is listed again under
  its code over a new connection, made beside the old one, the game waiting
  for nothing; no answer, again after 10, 20, 40, then every 60 s
  (tools/listing_check.hpp, ListingKeeper in tools/room_rejoin.hpp, the
  window's and gamerun's). Waiting rooms too, in the window. The lobby
  gives a host with a key its code back where nobody has it (a waiting room,
  or the lobby updated: nothing remembered). Tests: h7, h8, v7.
- Tests: unit tests, lobby/test, tools/room-return-tests.ps1 h2-h6 (gamerun)
  and v2-v6 (the window hosting); -LocalLobby runs lobby/ on this PC
  (SPIKEOUT_TEST_LOBBY=URL), SPIKEOUT_TEST_LOBBY_DEAD=1: a lobby connection
  cut stays dead, the lobby not told.

- Menus: entering a room puts its page straight over the main menu, made
  again (so "Your room" shows); leaving or closing makes it again too.
  Network play's Host and Join aren't there while in a room.

Being in a room, shown (2026-10-27, the owner's request): Esc closes the
menu without leaving the room (to change settings), so:
- the seat list shows from when a room is joined or hosted, not only in a
  game, with a line above it until the game starts: "ROOM (HOSTING)",
  "ROOM ABC123 (HOSTING)" on the internet, "ROOM (JOINED)" (that line
  stays with Network status off: it's the notice, the seats the status);
- the main menu's first item, while in a room, is "Your room" ("Hosting,
  1/2", "Joined, 2/2", "Playing as 2P"), selected when the menu opens;
  Enter goes to the room;
- the room page: "Start game" only for the host and only before the
  start; the leave item says what it does: "Close room" (the host before
  the start), "Leave room" (a player before it), "Leave game" (once
  playing: the others go on, this player's character idle).
Seen with two windows: the host alone, then joined (2P JOINED), the
joiner's ROOM (JOINED) with the host's ping, the menus before and after
the start.

Join by code (2026-10-26, the owner's choice): one box of the code's six
letters (`ui::CodeInput`), typed on the keyboard (Backspace deletes one,
Delete all, Ctrl+V pastes, Enter joins; letters a code never has, I, O,
0 and 1, are ignored), or picked from an on-screen keyboard of the 32
code letters with Delete and Join keys: the arrows, a pad (D-pad or
stick, A presses, Y deletes, Start joins, B back) or the mouse. Seen
working: typing, Backspace, moving and pressing keys on it, and joining
a private lobby game by its code; the owner tried both and they work.
Fixed with it: a host starting before every seat was taken told the lobby
all were ("taken" as the seat count), so joining it by code said "that
game is full"; now the seats with players (window and gamerun).

Leaving says goodbye (2026-10-26, checked each way): closing the window,
Alt+F4, the menu's Quit and Network play's Leave all send it (the window
calls Session::leave as its loop ends, or on Leave). Tested with a host
window and a joiner window, the joiner leaving each way: the host drops
the seat the same second, its game never stopping (57.5 frames a second,
60 the next while it caught up a few frames). Fixed doing so: with
Alt+F4 the host froze 3 s (dropped only when silence ran out) because
the leaving machine went on sending its inputs while it shut down and
the host took them as signs of life; now nothing heard after a goodbye
counts, and a machine that has said it sends nothing but the goodbye.
The host leaving (2026-10-27, the owner saw it Windows host, Linux joiner):
the joiner dropped the host's seat, then froze. The host's goodbyes come
a few times; one coming after the drop met the code for "the host before
its welcome", which marked it present and connected again before seeing
it dropped. Taken as there, the gone host was the authority again (the
lowest seat connected), so the joiner stopped making the empty cabinet's
inputs and nobody made them: its board waited for them (found by a long
wait reported: the dropped seat's inputs stopped two frames after the
drop). Now a dropped player's datagrams are ignored first. Two windows,
the host closed in a game: the joiner on at 57.5 frames a second.
Only a crash or a lost connection still waits for kDropAfter (3 s);
shortening that, or showing who is being waited for, is left until
rollback (the owner's call).

gamerun and the window start alike (2026-10-26). gamerun used to fill the
main board's RAM with 0xA5 at power-on (the window: zero), so a game
between them was out of step at the first hash check (frame 120) and put
back from the host's state. The game's pictures and sound were the same
either way (proved: a lone cabinet's 2400 GPU picture hashes and its
sound, two linked boards' pictures, each the same as with zero RAM), so
gamerun now starts at zero too: a window hosting and gamerun joining from
power-on, 2260 frames, no hash check differing.

The Network play menu (2026-10-26, the owner's layout): Join a game, Host
a game, Player name, Input delay. Join a game is one list of every game:
this network's first ("nearby", found by its broadcasts from when Network
play opens), then the internet lobby's listed ones ("internet"), each with
its players and "playing" for one in progress, then Join by code and
Refresh. A game in both (an internet host's broadcasts reach this network
too) shows once, nearby, by its session: the lobby's list now carries
each game's session (deployed 2026-10-26, version 4b4f8409; an older
lobby's list has none, and the game then shows twice). Host a game:
Players, Where (This network / Internet (listed) / Internet (private)),
Start hosting. Seen: a host on the internet and on this network listed
once, nearby, in another window's Join a game.

The lobby's list with many games (2026-10-26, deployed, version
7a976fcd): games still waiting for players first, then those in progress
with an empty cabinet, the newest first in each (`created` when hosted);
50 a message (`list {from}` -> `games {games, from, total}`), the window
offering "More games (51-100 of 230)" and "Earlier games" rather than a
cap (the owner's concern: every game stays reachable); each game with
its host's country as Cloudflare sees it (`request.cf.country`, two
letters: "(1/2, internet, GB)"), a hint for a near one. Tested in
lobby/test (the order, two pages of 52 games, the total) and on the live
lobby (a game under a made-up build listed with its country, GB here).
One Durable Object holds every player; a lobby per region would be the
next step if that ever gets crowded.

Player names (2026-10-26, the owner's choice): "Player name" in the
Network play menu, the same page as Join by code: up to 10 of A-Z, 0-9,
space, - _ . (typed lower case comes out upper case; anything else is left
out; Ctrl+V, the on-screen keyboard, OK). Kept in settings.ini
(`player_name`); none set: this computer's user name, cleaned the same
way (`tools::clean_name`); the others' names shown cleaned too (the
menu's font has only Latin letters). The game's name in the nearby list
and the lobby is the host's. Seen: a name typed (SPIKE1 X), kept, a game
hosted and found by it; - and . typed, / left out.

Open, the owner to decide (2026-10-26): joining a game in progress starts
without background music until the next scene change. Each PC runs sound
only for its own cabinet, so the host's state for the joiner's cabinet
has a sound board that never ran. Options put to the owner: (1) replay the
cabinet's recent sound commands (cheap; the music restarts from its
beginning); (2) the host runs every cabinet's sound board without playing
it, so the state it sends is exact (only the host pays, roughly a quarter
of a cabinet's run time each; option 1 if the host has left); (3) every PC
runs every cabinet's sound (exact always; every player pays). Suggested:
2, measured on 4 cabinets first.

**Decided and done (2026-10-30): (4) the host's own sound board, carried.**
With one board a PC in view, (2) can't work (the host won't run the
joiner's cabinet), so a fourth option was put and taken: when the window
captures every cabinet's state for another machine (a join, or a machine
put back in step), each cabinet whose sound it doesn't run carries its
own sound board (the window's capture, tools/spikeout.cpp). Why it's
right:
- In the game, every cabinet's music board plays the same track: `gamerun
  --music-hash N` (each board's music board, every N frames: a hash of its
  state, and what it plays: the stream's start and end, how far, the
  volume; `m3::Dsb2::now_playing`). Two cabinets both in the game
  (two-start.state with the both-players recording, frames 5100-7800): the
  same track and volume, the place the same or one MPEG frame apart
  (0x240 bytes, ~36 ms). The whole-state hashes differ (counters of each
  board's own history), so what plays is what's compared.
- A cabinet still waiting plays its own: from power-on (the linking
  repro), board 1 in attract and the select played its own tunes (stopped,
  the attract's, the select's a8135e) while board 0 played the stage's;
  as its player came in (~4400, 0x110000 set) its music board took the
  stage's track, at once and in step. So the game itself starts the shared
  track on a cabinet entering the game.
- Why a joiner had none: its cabinet in the host's state had no sound part,
  so it ran a sound board that had never run, and that board answered
  nothing (no select tune, no stage tune on entering, as two windows
  showed: stopped from the join at 4500 to 7800), the start-up exchange
  the main board makes only at power-on missing. Only a reload from the
  host gave it music.
- With the host's sound board carried (two windows on this PC,
  SPIKEOUT_NET_DEBUG=1, which now prints the shown cabinet's music every
  300 frames; J joins at 4500, coin and start, then put out of step at
  7080 by SPIKEOUT_TEST_POKE): J plays H's track from the join on, and on
  through its reload (7082) to the end. In the window each machine's music
  runs on its own audio device's clock, and the joiner's board ran
  unpaced while catching up, so J's place trailed H's by about a third of
  a second: the same track, about the same place.
- A cabinet still waiting when taken plays the host's track until its own
  game sends its tune (coin, the select, entering): it answers them now.
  A moment of the host's own sound effects may come along. The states sent
  grow by a sound board a cabinet (about 1.1 MB before packing; 11,990 KB
  packed for two cabinets against 11,943 before).

**Smaller states (2026-10-30).** Every cabinet's 8 MB of main RAM is mostly
the shared world, the same as the others', but 8 MB and more apart in the
state, beyond zstd's plain window (2 MB at level 3). `net::compress` now
packs with long-distance matching over a 2^27 window (128 MB, what a
reader takes by default: `ZSTD_decompress` unpacks it unchanged).
Measured on linked save states (a scratch tool): two cabinets 10,686 KB
packed plain, 5,803 KB long, packed as fast (151 ms, 152), unpacked
faster (31 ms, 19); four cabinets (`build/linkstudy/four2/four-8000.state`,
113,756 KB raw) 22,463 KB plain, 6,671 KB long (357 ms, 223 to pack).
Level 6 would save another 5% for half again the time; left at 3. In the
two-window test the state a joiner gets went from 11,990 KB to 5,981 KB,
the join, the music and a resync as before.

Seen in the same test (two windows on one PC, both with the ring model): joined
at frame 1991, seat taken at 2105, no hash check differed; 50-60 frames a
second with both windows running all three cabinets on one PC (about
15 ms of each 17.4 ms frame). Fixed then: leaving before catching up left
the next game unpaced (111 frames a second).

Testing it: `cd lobby && npm install && npm test` (the lobby, run here);
`gamerun ROMS --net-host NAME --seats 2 ...` and `gamerun ROMS --net-join
NAME ...` (two terminals), or with `--lobby ws://127.0.0.1:8790/v1/lobby`
and `wrangler dev --port 8790` for the internet path.

## Rollback: can it work here? (measured 2026-10-26)

Rollback runs ahead on guessed inputs and, when another player's real
input differs, goes back to a snapshot and runs the frames since again,
all before the next picture. With every PC running every cabinet, that
needs a snapshot of every board every frame and re-runs fast enough.
Measured with `gamerun --rollback-probe FRAME:N[:speed]`, frames 1800-2400
of the linked attract (the ring model), on the owner's i7-8700K (6 cores):

| boards | full save a board | plain copy a board | changed a frame a board (avg / worst) | re-run, nothing drawn, no sound |
|---|---|---|---|---|
| 1 | 30 ms | 5.5 ms | 412 KB / 1.5 MB | 340 a second (5.9x real time, 2.9 ms a frame) |
| 2 | 35 ms | 7 ms | 420 KB / 1.5 MB | 236 (4.1x, 4.2 ms) |
| 3 | 44 ms | 10 ms | 420 KB / 1.5 MB | 224 (3.9x, 4.5 ms) |
| 4 | 53 ms | 13 ms | 420 KB / 1.5 MB | 202 (3.5x, 4.9 ms) |

A board's state is 27 MB (main RAM, texture, culling and polygon RAM, the
tile generator's, the network board's...; 28 MB with sound). Saved whole,
as save states are (m3::State field by field), it takes longer than a
frame (17.4 ms): impossible every frame. But only about 1.5% of it changes
a frame (420 KB, 1.5 MB at worst), so a snapshot of the changed 4 KB pages
(and the small rest: CPU and devices) would be well under a millisecond a
board.

The budget a frame: 17.4 ms, less the frame itself (the window measured
about 7 ms for 3 cabinets, the shown one drawn) and the snapshots: about
10 ms left for re-runs, so about 2 frames with 4 cabinets, 2-3 with 2 (more
cores would not help much: the boards already run in parallel, the
re-run is one board's frame time, each board a thread). So:
- rollback of 1-2 frames fits in the frame, unseen;
- longer ones (a far player, a burst of wrong guesses) take 2-3 frames to
  catch up: a short hitch. GGPO-style rollback adds a small input delay
  (1-3 frames) for exactly this: at 100 ms round trip (3 frames one way),
  a delay of 2 leaves rollbacks of about 1 frame; at 200 ms (6 frames),
  about 4: hitches now and then with 4 cabinets;
- slower PCs have less room.

Verdict: feasible, with this work first (each measurable):
1. Snapshots of the changed pages: knowing which pages a frame wrote
   (a dirty bit a 4 KB page set by the bus's writes and DMA, or the OS's
   write watch, Windows' GetWriteWatch / Linux's soft-dirty bits) and the
   small state apart from the big memories; a ring of a few frames' pages
   to go back to. Proof: rolled back and run again, the same hashes.
2. Re-runs that draw and play nothing (the 2D, 3D and sound of the shown
   board only for the frame shown: gamerun --no-2d already does the 2D).
3. Sound: the game's sound commands from frames still to be confirmed held
   back (a few frames' delay on sound) or played and accepted as a glitch
   when wrong: to decide with the owner.
4. Rollback in the session: predicted inputs (each player's last), the
   frame to go back to when a real one differs, a small input delay with
   it (Auto from the round trip).
5. The game's own heavy moments: these numbers are the attract; a fight
   with many enemies may run slower. To measure in gameplay (the bot,
   save states) before tuning the delay.

Step 1 done (2026-10-26): `m3::Snapshots` (src/runtime/snapshots.*). A
board's big buffers (the 14 that save states walk with State::fixed: main,
security, tile and backup RAM; the Real3D's culling, polygon and texture
RAM; the network and sound boards' RAM) are now `m3::WatchedVector`s: on
Windows, memory allocated with MEM_WRITE_WATCH, so GetWriteWatch lists
the pages written since the last look, whoever wrote them (recompiled
code, DMA, the devices, the 68000s), at no cost to the writes (measured:
2M writes a frame as fast as plain memory; the list 0.08 ms for 27 MB;
comparing pages instead 3.8 ms). Linux and macOS have their own ways
(src/runtime/watched_memory.cpp, below). Each frame: the small
state (CPU, devices' registers: 64-87 KB) saved whole; for each page
written, its contents as at the last snapshot kept for that frame, then
the copy updated. Going back undoes the pages written since, then each
later frame's pages, newest first, and loads that frame's small state.

Proof (`gamerun --rollback-test FRAME:N:DEPTH:EVERY[:compare]`: a
snapshot every frame; every EVERY frames, back DEPTH frames and on again;
each frame's whole save-state hash kept the first time and compared each
time it's run again; after each going back, the big buffers' hash against
that frame's), every check equal:

| run | re-run frames checked | went back | snapshot a frame (avg / worst) | going back (avg / worst) |
|---|---|---|---|---|
| attract with sound, back 8 every 3 (overlapping) | 1584 | 198 x 8 frames | 0.55 / 3.2 ms (186 pages) | 1.7 / 4.1 ms |
| gameplay (the owner's state at frame 10044, a fight, punches pressed), back 6 every 4 | 894 | 149 x 6 | 0.54 / 2.5 ms (157 pages) | 1.1 / 2.8 ms |
| attract, comparing pages, back 4 every 5 | 240 | 60 x 4 | 7.3 / 19 ms | 15 / 38 ms |

So about 0.5 ms a board a frame against 30 ms for a save state. The
unit tests (tests/test_snapshots.cpp) check every way the system has, and
comparing, on a made-up board, back to every kept frame. The change of allocator changes
nothing in the game: 2400 frames' GPU pictures and the sound the same,
hash for hash. Re-run inputs come from the input table, which now keeps
the frames that may run again (during the test). Linked boards going back
together and re-runs that draw nothing: below (2026-10-28). Not yet: the
window.

Each system's own way (2026-10-27, the owner's choice: the fastest each
has, behind one interface, m3::watched):
- Windows: write watch (above).
- Linux 6.7 and later: userfaultfd's asynchronous write protection, the
  pages written listed (and protected again) by PAGEMAP_SCAN: the kernel
  notes them, no signals (the same Linux added for Wine's write watch).
  Checked once at startup (a page written, found, nothing else); if it
  isn't there or fails, write protection.
- Write protection (older Linux, macOS; Flycast's way for its GGPO
  rollback, core/hw/mem/mem_watch.h): the memory made read-only when a
  snapshot starts, the first write to each page after a snapshot caught
  (SIGSEGV / SIGBUS), noted, made writable; the next snapshot protects
  those pages again. Faults on Windows cost 3-8 us each (measured: 1-2.2 ms
  a frame for 160-400 pages, write watch 0.3-0.9 ms), so Windows keeps
  write watch. Nothing writes these buffers through a system call (a file
  read into one would fail): they're filled from the programs' own buffers.
  A debugger stops at each fault unless told (gdb: `handle SIGSEGV nostop
  noprint`). Memory isn't protected until a snapshot starts: runs without
  rollback pay nothing.

Measured on Linux (WSL 2, Ubuntu 24.04, kernel 6.6.87: no PAGEMAP_SCAN,
so write protection; built as CI does, warnings as errors), the same
rollback tests, every check equal:

| run | re-run frames checked | went back | snapshot a frame (avg / worst) | going back (avg / worst) |
|---|---|---|---|---|
| attract with sound, back 8 every 3 | 1584 | 198 x 8 frames | 0.70 / 2.5 ms | 4.4 / 12.5 ms |
| gameplay (state 10044), back 6 every 4 | 894 | 149 x 6 | 0.70 / 1.8 ms | 2.6 / 3.7 ms |

Going back costs more than on Windows (the pages put back fault again
before the memory is protected once more); it happens only when a guess
was wrong.

PAGEMAP_SCAN, after `wsl --update` (WSL 3.0.3, kernel 6.18.54; Microsoft's
WSL kernel has userfaultfd and PTE_MARKER_UFFD_WP on; unprivileged
userfaultfd is off there, UFFD_USER_MODE_ONLY is allowed): the startup
check passed, the unit tests ran it and write protection, and the same
rollback tests, every check equal, the fastest of the three:

| run | re-run frames checked | went back | snapshot a frame (avg / worst) | going back (avg / worst) |
|---|---|---|---|---|
| attract with sound, back 8 every 3 | 1584 | 198 x 8 frames | 0.35 / 1.3 ms | 1.7 / 4.1 ms |
| gameplay (state 10044), back 6 every 4 | 894 | 149 x 6 | 0.34 / 1.3 ms | 1.1 / 2.0 ms |
| attract, no sound, back 4 every 10 | 80 | 20 x 4 | 0.26 / 0.7 ms | 0.9 / 1.9 ms |

Cross-OS (the same build on Windows and Linux): whole save states, sound
included, the same byte for byte at frame 2400 of attract (--clock fixed)
and at frame 10650 of gameplay from the owner's state with punches
pressed. So Windows and Linux players on x86 compute the same game.
Not yet checked: macOS, and ARM CPUs (Apple Silicon).

Linked boards going back together, and re-runs that draw and play nothing
(2026-10-28; gamerun --rollback-test on `--boards N --parallel`, and its
`:quiet` and `:timed`). Each board keeps its own snapshots, at its own
point after each frame (as before). The link ring's part of each frame
(`m3::LinkRing::cut_state`: the packets on their way between the boards'
points, as a linked save state keeps them) is cut at the slices' meeting
once every board has saved that frame, all of them stopped. Going back is
done there too: every board's snapshot and the ring's cut of the same
frame put back, as a linked save state loads; each board then leaves the
meeting by going on from its own point. `:quiet`: the frames run again
draw nothing (2D, 3D, the widescreen sides, screenshots) and play nothing,
and the sound board is left out of the snapshots: it hears each frame
once, the first time (what a wrong guess does to the sound is step 3,
the owner's choice). `:timed`: nothing hashed, rollback's own costs alone.
Two boards linked through a player joining in progress (the linking
screen's repro: board 1 coins in at frame 2600, 15848 packets over the
link), back 7 frames every 10 from frame 3000 to 4200; and attract on one
board, back 7 every 10 from frame 2000 to 2600:

| run | checked | went back | the result |
|---|---|---|---|
| 2 boards | 840 frames a board, and the ring's part of 840 frames | 120 x 7, all the boards together | every check equal |
| 2 boards, `:quiet`, GPU pictures and sound | the same | the same | every check equal; each board's GPU hash and WAV the same as the run without the test |
| 1 board, `:quiet`, GPU pictures and sound | 420 | 60 x 7 | every check equal; the GPU hash and WAV the same as without |
| 1 board, `:quiet:timed` | - | 60 x 7 | re-runs at 278 frames a second (4.6x real time); going back 1.2 ms |
| 2 boards, `:quiet:timed` | - | 120 x 7 | re-runs at 221 frames a second each (3.7x); going back 1.4 ms for both and the ring |

So a re-run frame costs about 3.6 ms on one board and 4.5 ms with two
running at once (i7-8700K), against the 10 ms the budget above leaves: 2
frames of rollback fit in a frame for 2 cabinets, as estimated. The
4-cabinet number and gameplay's heavy moments are still to measure (step 5).

Network play between them (2026-10-27): the owner's Linux window (WSL,
WSLg) joined his Windows window's game from the nearby list (WSL's NAT
networking didn't stop it on one PC) and played about 8000 frames, no
hash check differing. The internet lobby didn't work on Linux ("the
lobby: Unsupported protocol"): Ubuntu 24.04's libcurl 8.5 has no
WebSockets, yet declares curl_ws_send, so CMake's check let it through
(CI's Linux builds too). Now CMake runs a tiny program asking the system's
curl for wss (cmake/curl_probe, cmake/curl_ws_check.cpp); without it, curl
8.15 is built with the project on OpenSSL (libssl-dev, now in CI's list;
on macOS Homebrew's openssl@3). Then: Linux hosting a private game through
the lobby, Windows joining by its code, 1500 frames, no hash check
differing on either side. The sound under WSLg stutters when the window is
resized: WSLg's audio goes to Windows over its remote-desktop channel;
not seen on Windows.

## Rollback in play (2026-11-02, uncommitted when written)

Step 4, every board on every PC (Mode B; one board a PC comes next). The
owner's choices: the sound plays at once (a frame run again plays nothing:
a rare wrong or doubled sound effect when a guess was wrong, no delay on
the sound); Mode B first.

- `InputTable::guess`: a board reads its inputs for a frame; not in yet
  and fewer than N frames past the last in (`--net-rollback N`), a guess:
  what that player held last (a dropped seat: none, as held). Each guess
  is kept; when that frame comes in different, the table notes the first
  frame guessed wrong. Further ahead than N: waited for, as before.
- `tools::rollback::Linked` (tools/rollback.hpp): each board's state kept
  after every frame by its written pages (`m3::Snapshots`, as the rollback
  test), the last snapshot asked at that frame's end (another state taken
  there would leave no cut); the ring's part cut where the boards meet,
  once all have saved the frame. A guess found wrong: there, every board
  and the ring put back to the frame before it (and each board's state
  where it started is kept too, for a first guess), each board leaving the
  meeting goes on from its own snapshot (`Rewound`), and the frames since
  run again with the inputs now in: drawing nothing (the window's 2D and
  GPU frame, the frame count it shows), playing nothing (the sound
  commands dropped), not paced; the texture RAM then taken afresh by the
  GPU.
- Only frames that won't run again leave the machine: the RAM hashes the
  machines compare (kept until every board's inputs up to that frame are
  in, none guessed wrong, and the board has run it again if it went back),
  the backups, every board's state for a player joining (its frame waited
  for, then saved if none was guessed wrong; else saved when it's run
  again). A linked save state of that frame takes the ring's part as the
  rollback cut it.
- gamerun `--net-rollback N`, `--net-hold-inputs N` (tests: this
  machine's inputs sent N frames late, `Session::hold_inputs`); the window
  `--net-rollback N` (one board off for now). Neither is on by default
  yet.

Proved (gamerun, two processes on localhost, from mash-5990.state, both
players mashing, input delay 0; each process's last run of every frame
compared with a run of both boards in one process):

| held back | rollback | went back (each process) | frames run again | result |
|---|---|---|---|---|
| 3 frames | 6 | 36, 35 | 190, 203 | 2,149 of 2,149 frames on each board, both processes; no hash check differing |
| 6 | 8 | 32, 31 | 265, 263 | the same |
| 4 | 8 | 36, 37 | 230, 246 | the same |

A snapshot 0.45 ms a board, going back 2.3-3.0 ms (both boards and the
ring). A byte poked on one machine is caught by the hash checks (1 on each
side), so they still run with rollback. A join in progress (player 2
leaving at 5,000, a new player joining, both holding inputs back): the
host's state of frame 5,425, the joiner and the host the same every frame
after (5,150 of 5,150). Two windows (`tools/onepc-window-test.ps1
-OneBoard none -Extra "--net-rollback 6"`): the host went back 8 times (24
frames), no hash check differing to frame 7,000.

A silent player and the drop's freeze. Guessed only a few frames ahead, a
silent player still stopped the game for the 3 seconds before the drop.
The owner's choice (2026-11-02): a window longer than that,
`tools::rollback::kWindow` = 210 frames (3.65 s), about 0.4-0.7 MB of
pages a board a frame (80-140 MB a board; memory only, a snapshot costs
the same 0.45 ms a frame however many are kept). A player not heard from
is guessed to hold what they held for 8 frames (`InputTable::kGuessHeld`),
then nothing pressed, which is what the drop makes them: the drop's idle
frames mostly match the guesses, and only the first few frames are run
again. A player who comes back within the window: the frames since run
again once.

Proved: gamerun with `--net-rollback 210`, player 2 gone at 5,000 without
a word (`--net-vanish-at`): the host went back once (7 frames) when the
drop came (idle from 4,998), and a new player joining after agreed with
the host every frame (4,438 of 4,438), the crashed player's own frames
too (10,000); no hash check differing. gamerun runs as fast as it can, so
there it waited 1.3 s at most (210 frames are 1.3 s at its speed). The
window at the game's own speed (`tools/onepc-window-test.ps1 -OneBoard
crash -Extra "--net-rollback 210"`, the joining window killed): the host
ran on at 17.35 ms a frame through the drop, nothing waited for; a gamerun
joining then got every board (frame 5,182) and agreed, no hash check
differing. On the way: the window's state for a joiner waited for every
seat's inputs of its frame, this machine's own too, which it sets after
(`InputTable::wait_all`'s `but`).

Time sync (2026-11-02, uncommitted when written). Without it a machine
with rollback ran on ahead of a slower one (or one stalled) as far as its
window, and each of the other's inputs then took it back that far (202
frames at once in the mixed test below). Now each machine reckons how far
ahead of each other machine it is from the inputs that have come
(`NetPlay::lead`: its own next frame less the other's, half the round trip
allowed; the same input delay assumed), leaving out any not heard from for
300 ms (gone silent: a crash; the game runs on with guesses for them). More
than 4 frames ahead: the window holds that frame a little later (a
twentieth of a frame for each frame ahead beyond, up to half a frame);
more than 8 behind the furthest on: that frame not paced (catching up).
gamerun, which runs as fast as it can, waits while more than 4 ahead.

Measured (two windows on one PC, rollback 210, 7,000 frames): the lead
between them stayed within -7 and +6 frames (without the sync's slowing
growing with the gap: up to 21); the one ahead slowed on 469 frames, none
ran unpaced; 8 rollbacks, 24 frames. gamerun: the mixed test went back once,
1 frame (time sync holding back 590 frames); held inputs (3 frames late,
window 210): 64 times, 233 frames, every frame the same as the reference;
the crash test: 5 times, 13 frames, the silent machine left out. Three
players from power-on (the third joining at 4,600, one machine 3 frames
late): 22,222 of 22,222 board-frames on each, 7 rollbacks each; four
players from four-8000.state (two mashing, two machines 3 frames late):
6,870 of 6,870 on each, 61-143 rollbacks of 3-4 frames, a snapshot 0.88 ms
for the four boards, going back 5-7 ms; no hash check differing anywhere.

Kept sparsely further back (2026-11-02, uncommitted when written): going
far back is rare (a drop, a long stall), so `m3::Snapshots::set_sparse`
keeps every frame for the newest 16 and beyond that only every 8th
(`rollback::kDense`, `kEvery`); a frame no longer kept has its pages merged
into the next kept one's (where both have a page, the older contents), so
going back past it gives the same. Going back then restores the nearest
kept frame at or before the one wanted and runs the few more frames again.
The oldest kept stays as it is (the run's start) until it is out of the
window. A unit test checks every kept frame against a copy, going back
anywhere in the window. gamerun, inputs held 40 frames late, time sync off
(`ROLLBACK_NO_SYNC=1`, rollbacks of up to 40 frames): the same frames as
keeping every one (`ROLLBACK_EVERY_FRAME=1`), every frame the reference's
but the last 40 (the run ending on guesses for them), and the memory 68-93
MB at most over the 210-frame window, where every frame kept was 340 MB
(39-41 frames kept, not 212). A joiner catching up takes no snapshots and
guesses nothing until caught up (every input of those frames is in).

Machines with rollback and machines without play together: each computes
the same game from the same inputs, however it gets there. Proved (gamerun,
power-on, both players joining, input delay 2): a host with rollback
(every board, window 210) and a joiner on one board, delay-based (held
whole until calm, then side runs): the host's boards and the joiner's own
the same as a plain run of both every frame (14,000 and 7,000), no hash
check differing. (The host went back once, 202 frames: gamerun runs as fast
as it can and the host ran far ahead of the slower one-board machine; at
the game's speed that can't build up.) So a slower PC or a tablet on one
board, waiting for inputs as before, can join players with rollback; only
it stutters when inputs are late, and it alone still waits out a silent
player's 3 seconds.

One board a PC with rollback (2026-11-02, uncommitted when written; gamerun
`--net-rollback N` with `--net-one-board`, `--one-board-held` and shadows
from the real boards). The cabinet module's own state (`Cabinets::Kept`:
its remotes, the players' fields by count, the ahead record, the view
tests' registers, the captured state; about 1.8 MB a remote cabinet) is
kept with the staying board's every kept frame and put back with it
(`Linked::attach_extra`); a board on side runs isn't a part of its own
(`Linked::set_active`): its network board is in the staying board's walk,
before the board's own state (`board_state` ends with its check that
nothing follows: after it, every going back during side runs stopped that
board, "save state: longer than this build's"). A switch between side
runs and whole happens only on a frame that won't be run again
(`Settings::settled`: every input in, none guessed wrong): around one
(a shadow asked, a hand-back) nothing is guessed (`Game::may_guess`, the
module's buttons too), a hand-back is asked only where every frame up to
it is in, and a shadow's frame is waited for (`Settings::wait_settled`:
the other machine's inputs for it come with time) and, guessed wrong,
asked again at once for a frame 30 on (the rules wouldn't ask again: what
wanted it is gone by). A board's state sent to another machine
(`NetPlay::take_board_requests`) is of a frame whose inputs are all in; one guessed
wrong is asked again and sent when the frame is run again. A board on
side runs going back re-syncs its turns (`Linked::rewound_to`); the
module isn't torn down while rolling (its kept frames hold its state).

Found on the way:
- The tests' late inputs (`--net-hold-inputs N`, `Session::hold_inputs`)
  held our frames back by count: sent once this machine reached N frames
  on. Around a switch every machine waits for the others' real inputs, so
  each waited for the other's next frame: no one went on. Now by time (N
  sixtieths of a second after each frame is set), as a network's latency.
- Four players from power-on (every player joining in turn, the fourth at
  6,400): the fourth cabinet's machine went wrong 67 frames after its
  hand-back (frame 8,490; with rollback, 3-9 frames after it, then right
  again), with or without rollback. The module keeps each player's fields
  by count (`players_at_`, and the view tests' registers `view_chars_`),
  dropping the oldest only; that cabinet ran alone in attract with its own
  count, higher, then joined the link and took its count: the entries above
  the new count stayed, and when the count got there the record for
  cabinet 2 was made from attract's player (first word 0x40100408, not
  0x0100800D). Now every entry after the count written is dropped. From a
  state at 8,300 (the module new there) it never showed.
- The rollback report's memory figure added every board's kept frames from
  each board's thread (another's changing, or replaced by `set_active`):
  nonsense now and then (23,096,868 MB). Each board's own peak now, added.

Proved (gamerun, power-on, both players joining, every machine
`--one-board-auto --one-board-held --net-one-board 100 --net-rollback 210`,
one machine's inputs 3 frames late): two players, the slave's coin at
6,100 during side runs: 7,209 of 7,209 frames on each, its shadow from the
other machine's state at 6,129 and handed back at 6,428 as without
rollback, 6-8 rollbacks each, 175 MB at most (three runs, and one as if
600 MB were free: 154 frames, 142 MB); three players (the third joining at
4,600): 7,195 of 7,195 on each, 7-9 rollbacks, 270 MB; four (the fourth
joining at 6,400, players 2 and 4 late): 9,526 of 9,526 on each, 10-13
rollbacks, 370 MB, and the same without rollback. `tools/onepc-net-tests.ps1`
(every run) the same as before.

The memory a machine can give it (`rollback::fit_window`): at the start of
a game, the window shortened where the kept frames of every board (about
0.44 MB a board a frame, measured, and a copy of its big buffers, about 32
MB) wouldn't fit in a third of the memory free then
(`m3::memory_free_bytes`: Windows' available physical memory, Linux's and
Android's MemAvailable, macOS's and iOS's free and inactive pages), 30
frames at the least, said in a line. Each machine its own: the window is
only how far its guesses run ahead. Tests: `ROLLBACK_FREE_MB=N`.

Not yet: one board a PC with rollback in the window (it still turns one
board off with rollback); rollback by default and the menu; Auto input
delay with it.

## Joining in progress: the wait (2026-11-02, uncommitted when written)

The owner's report (a Linux window, WSL, joining a Windows window's game):
the player list said JOINING for about two minutes, the window showing an
old picture and taking no keys. A machine joining in progress runs every
board on from the host's state, unpaced, until it reaches the others
(`catching_up`), and only then asks for its cabinet. Measured (two windows,
the joiner coming in at ~5,370, a busy scene): it started 46 frames behind
and never caught up in 1,100 frames: drawing every frame on the way, it ran
no faster than the game. How long it takes doesn't depend on how long the
game has run (the state is ~9 MB either way), only on how far behind it
starts (packing, sending, loading the state) and how much faster than the
game it can run.

- Catching up draws nothing (the 2D, the GPU frame; the textures taken
  afresh after), the sound still played (the music goes on). The same join:
  caught up in 1.0 s at 1.5x the game's speed. The Linux window (WSL): 0.9 s
  at 1.9x, where drawing it ran at about 0.64x.
- A machine still joining sends no backups (`Session::seated`): its first
  backup is the whole board (5-9 MB) on the reliable channel, and its
  cabinet's request waited behind it (taken 196 frames after catching up;
  now 12).
- A loading screen meanwhile (`ui::Menu::set_loading`): JOINING THE GAME,
  how far behind it is; the game's picture hidden until it's real.
- A PC that can't run every board faster than the game even so (not
  gaining 30 frames in 5 seconds) takes its cabinet anyway: the others then
  wait at the cabinet's first frame for it, as for any slow player, once;
  then Auto may take it to one board. (Not tested yet: no machine here is
  that slow without drawing.)

The Linux window joining the Windows window's game now: the state at frame
4,764, caught up 1.0 s later (2.36x), its cabinet at 4,915.

The owner's other report, the joined player's character in the game but
not answering and its timer stopped, isn't network play: two linked boards
in one process with the windows' settings EEPROM and the same buttons give
the same pictures. Player 2 started just as player 1's time ran out (TIME
OVER); its cabinet went into the stage and stayed there, its timer at 90,
while player 1's went to its continue, game over and attract. With the
game's default settings player 1's time hadn't run out by then and player
2 played. Whether the arcade does this or the link's emulation does is
open (docs/fidelity.md).

## Joining over a slow line or a relay, its progress, each link's kind (2026-11-05)

The owner's report: two windows, both through the relay (`SPIKEOUT_TEST_RELAY_ONLY`), the host's list going
JOINING, WAITING, JOINING and the joiner staying in the lobby with nothing shown. The host sent the 1-5 MB state at
once (256 pieces a burst, no pace), heard nothing for 3 s, dropped the joiner, which joined again, the state larger
each time. Tried on one PC with gamerun (`relay-join.ps1` in build\speedcheck\scripts: a host started alone on the
lobby, a joiner by its code, `-Relay both|host|joiner|none`, `-Extra` options) and a new switch,
`SPIKEOUT_TEST_LINK=KB[,LOSS]` (this machine's uplink as a slow line: KB kilobytes a second, a second's queue at most,
LOSS percent lost; with `SPIKEOUT_TEST_LATENCY`). Found and fixed, in order:

- **No pace.** Each player's reliable channel now has one (`Impl::pace`, a `Cap` as the spectators'): from 1 MB/s (8
  MB/s to an address on the same network), up a quarter each busy second, halved when more than 5% of the pieces
  had to be sent again, or when a player's round trip rises 40 ms above its least (the uplink filling delays the
  inputs, which come first; the joiner itself left out while it takes in the state). Pieces are sent again after
  twice the round trip and 0.1 s (not 150 ms: a far one's, or one queued on a full line, isn't lost yet). Inputs
  aren't on the reliable channel and aren't paced.
- **Cumulative acknowledgements only**: one lost piece made its whole window come again, which the pace took for
  heavy loss (down to its 32 KB/s floor on a 300 KB/s line). Each acknowledgement now carries which of the 64 pieces
  after the gap have come (`Reliable::sack_bits`, `acked(ack, sack)`), and only the missing are sent again.
- **A joiner's inputs thrown away** until it knew its cabinet's first frame (`Session::local_input`): with an
  input delay and a far host, the first frames that turned out ours were made before kTaken came and dropped, so
  every machine waited for them for good (both stuck at the cabinet's first frame). Kept now, the ones before it
  dropped when it comes (`Impl::taken`). Possibly behind the earlier "buttons dead after joining".
- **Backups to a joiner**: every player sends its board's backups to the others (one board a PC), a newcomer the
  whole (1.5-3 MB); the joiner's kTaken waited behind them in its reliable channel (the host waited 38 s at the
  cabinet's first frame). None to a player still joining now (`Session::joining`; its base forgotten, so the first
  after is whole).
- A joiner still taking in the state is dropped after 15 s unheard, not 3.

Measured (two gamerun, 300 KB/s each way, 3% lost, 60 ms each way, `--input-delay 8`): before, never got in (or got
in and stalled for good); now joined, the cabinet taken, no hash check differing, the longest wait 11 s (gamerun
takes its cabinet before catching up, as its comment says; the window catches up first). Windows on that line: the
4.1 MB state at ~95 KB/s; on this PC's network, the 4.2 MB state, caught up and the cabinet taken within seconds.

**The progress shown** (the owner's design from mockups): the joiner's loading screen covers the whole join now,
not only the catching up: JOINING ROOM CODE (or THE GAME on a LAN), the host, the players and the link (ON THIS
NETWORK, DIRECT, THROUGH THE RELAY), the bar with "Receiving the game: 1.8 of 4.3 MB" (`Session::join_progress`:
the host sends the state's size first, kStateSize), then catching up, then taking the cabinet, the steps along the
bottom (JOINED > RECEIVING THE GAME > CATCHING UP > YOUR CABINET); the room page closes once for it (Esc opens the
menu over it). The host's list: RECEIVING 42% (the state's pieces it has acknowledged) then CATCHING UP 80% (the
joiner's status, `Status::catch_up`, by fives), with a small bar (`NetRow::progress`).

**Each player's link** (the owner's ask): the seat list's tag starts with LAN, DIRECT or RELAY
(`SeatView::link`: through our relay or theirs; else an address on a network of its own, RFC 1918, link-local or
this PC; else straight over the internet). Seen: LAN (windows on this PC). DIRECT and RELAY not yet on screen.

**What one PC can't test**: a machine straight to another's relay. Both "machines" have this PC's one internet
address, and data sent to a relay from it never came through (the permission for that address granted; no Data
indication ever arrived): very likely the relay refusing a peer at its client's own address. Relay to relay goes
through (the windows, both relay-only, got the state moving), though headless runs of it were unreliable. A second
network is needed for those (a VPN would give one, on a second device).

Debugging (`SPIKEOUT_NET_DEBUG=1`, stderr): each 5 s the bytes sent by datagram type, every seat's inputs known,
each peer's queue, pace, round trip and first piece; big reliable messages queued (type, size); the TURN client's
answers and permissions; the first 40 STUN/TURN datagrams in.

## Repeated host changes: found and fixed (2026-10-27)

The deep test (build\speedcheck\scripts\deep-test.ps1, gamerun, LAN): a
room of 4; H hosts and leaves at 900, A and B join at the start, C joins
after H left, A (hosting then) leaves at 1800, H joins again, B leaves at
2700 and joins again at once, the rest go on to 5000. It passed before and
after the fixes (every joiner seated, no hash check differing, every
process the same at the end), so on its own it doesn't show the report:
gamerun joins its seat at once and has no catch-up. Two faults found in
the code, each in the report's symptoms:

- Dead buttons: a late joiner asked for its cabinet (`kTake`) once, of
  whoever it took for the authority then. Reliable delivery gets it there,
  but a machine that isn't the authority (any more) drops it, and a host
  whose machine goes without a goodbye never answers: the joiner never had
  its seat, its inputs never went out. Proved by a unit test that failed
  so (tests/test_net.cpp, "a late joiner asking for its cabinet as the host
  leaves"; `Session::vanish` stops a session without a goodbye). Now asked
  again every 2 s and at once when the authority changes, until handed
  over; an authority asked again for a cabinet it has handed over answers
  again with the same frame.
- Frames a second differing, a joiner never catching up: the window ran
  fast from the host's state until its frame was within 4 of one other
  seat's inputs (seat 1, or 2 when it shows seat 1). After host changes
  that seat may be a cabinet whose player left, its inputs stopped where
  they did: the joiner stopped catching up far behind, took its seat (the
  others then waiting for its inputs) and ran on at the arcade's speed,
  never catching up. Now it catches up to the furthest of the other seats'
  inputs.

Also: a session's player id is the session's own now (it was the
process's: in a test with several players in one process, a second
player's join was taken for the first's asked again). The joining state is
plain zstd of every board: about 4 MB a few hundred frames in, 18-20 MB
by frame 2000 (the game's RAM and textures filled), whoever hosts; over
the internet that's several seconds of a join.

Not yet: the window test with two or three windows across host changes
(below, step 5), and the internet one.

## Open: repeated host changes (reported 2026-10-27)

The owner's report, two or more windows on the internet: after a few host
changes in a game in progress, a player who joined can't catch up, the
cabinets' frames a second differ, and sometimes the joiner's game buttons
do nothing while the menu keys still work. One host change was proven
(gamerun on the LAN and through the lobby, two windows); several in a row,
with joins and rejoins between them, never were.

Suspects, none checked in code yet:

- `Session::take_seat` sends `kTake` once, to `authority()` at that
  moment, with no retry. The receiver answers only if it thinks it is the
  authority and the cabinet is still open with no `until`. If the authority
  changes before `kTaken` arrives, or the machines disagree on it, the
  joiner's `mine_from` is never set and its inputs are dropped: buttons
  dead, menu keys fine (they never go through the network). A fix: resend
  until `kTaken`, to the current authority.
- The window's catch-up test (tools/spikeout.cpp, `catching_up`) compares
  our frame with `inputs_known` of seat 0, or 1 when we show seat 0. After
  host changes that seat may be the left host's idle cabinet (its stream
  made by the authority, maybe stalled or far ahead), so the joiner takes
  its seat too early or never and stays unpaced (`catching_up` runs fast):
  that would explain frames a second differing. A fix: the highest stream
  among the seats still played, or the frame of the state plus the inputs
  fed.
- `host_seat` and `authority()` can differ between machines for a moment
  (who's connected, `drops[].suspected`, a late joiner not yet seated);
  two machines both acting as host, or none, after several changes.
- `start_info` on a machine that itself joined in progress may be stale
  when it becomes the host and sends the start and state to the next joiner.
- A player rejoining a seat it left: `dropped`, `said_bye`, `gone_name`,
  `cabinets[s]` and the roster may keep the old player's values.

Deep test to write (gamerun first: the same every run, hashes to prove it;
the window after):

1. Four gamerun processes, private LAN room of 4 cabinets. H hosts, A and
   B join at the start. H leaves at frame 900; C joins; A (the new host)
   leaves at 1800; H joins again (a rejoin); B leaves at 2700 and joins
   again at once; go on to 5000. Then the same through the lobby (`-Lobby`,
   by the room code).
2. After every join, a key test: `--press` on the joiner (e.g. start and
   attack a few frames after its seat is taken) and check that the other
   machines' input table has its bits at that frame (log or
   `--net-trace`), and that the game reacts (a player on the map, the
   board's logic).
3. Proofs each run: no hash check differing (every 120 frames), every
   joiner logs its seat taken (`kTaken`), each process's pictures a second
   equal (gamerun `--renderer gpu --gpu-scale 1 --gpu-hash-frames`, count
   new pictures; never 0x1000A8 alone), and the same final hash on every
   process for the same frame.
4. Unit tests in tests/test_net.cpp for each case found (authority change
   while a `kTake` is in flight, rejoining the same seat, two changes in
   a row).
5. Windows: the same order with two or three windows
   (`SPIKEOUT_MENU_KEYS`, `SPIKEOUT_NET_DEBUG=1`), screenshots and logs.

Scripts (git-ignored, build\speedcheck\scripts; outputs to its out\):
migrate-test.ps1 (gamerun: H hosts 2 cabinets and leaves at 900, A goes
on, B joins; `-Lobby URL -Tag x`), hostleave-test.ps1 (two windows, the
host closes after the start), closed-room.ps1 (the host closes before the
start), room-shots.ps1, shot.ps1 (a window's picture by PrintWindow),
newpics.ps1 (new pictures counted), exit-test.ps1. The window tests run a
second copy of the window from build\speedcheck\pA (its own settings,
player name SPIKE1 X); the scripts copy build\spikeout.exe there first.

## What the cabinets send each other (investigated 2026-10-28)

The owner asked whether a PC could run only its own board (all four cost
too much on tablets). That depends on what the link carries, so it was
recorded: `gamerun --link-dump FILE` writes, for each data frame a board
sends, the sender's own part (its first 0x900 bytes, comm RAM
0x100-0x9FF, what its main board wrote that frame). Two boards, the
linking repro, then both players in one fight (frames 4600-5800, presses
on each board at known frames). Read with a scratch tool (not in the repo).

- The layout (the same through attract, joining, select and play): a
  header 0x000-0x0FF (counters changing every frame: 0x01C the logic
  counter, 0x058 the frame counter, 0x000 another), then four records of
  0x200 bytes (0x100, 0x300, 0x500, 0x700), one written each frame in turn:
  the last four frames.
- **Most of a record is the same on every cabinet.** Taking both boards'
  blocks at the same logic counter, about 100 of the ~120 bytes a record
  that change each frame are identical: every cabinet computes them itself
  (the game is lock-step: each runs the whole world). Several look like
  check values (16-bit words that jump every frame).
- **About 20 bytes a record are each cabinet's own:** 0x05 its buttons
  (0x40 right, 0x80 left, 0x01 beat, a frame after the press); 0x08-0x0B
  two 16-bit values that start moving a few frames after its player turns
  (its camera's angle, by the look: movement is relative to each player's
  own camera, so the others need it); 0x0E-0x0F, 0x11-0x13, 0x34-0x37,
  0x40-0x44, 0x5C, 0x68, 0x74 (slowly changing values and flags). The
  header has a few own bytes too (0x000-0x001, 0x014-0x015, 0x020,
  0x025-0x026, 0x042-0x047, 0x04C-0x04D, 0x058-0x059).

So a PC could run its own board alone, the link answered there (the
firmware's round trips stay local, unlike Mode A above), with only each
cabinet's own bytes travelling: a remote cabinet's block made from this
board's shared bytes and the remote's own bytes as received. Under
rollback the remote's own bytes would be guessed until they arrive: the
buttons change seldom, but the camera-like values change whenever that
player moves, so guessing them (the last ones, or carried on) would be
wrong more often than Mode B's guessed buttons. Computing them here
instead would mean running the game's own camera code for each remote
player (a change to the game's code).

**Tested (2026-10-28): a cabinet can be stood in for by its network board
and the block its main board writes.** `gamerun --link-record B:FILE`
logs every call a board's main board makes to its network board (syncs,
reads with the value read, writes, frame ends, gamerun's slice meetings);
`--link-standin B:FILE` runs that board's network board alone, from the
same state, driven by the log, its main board not run; both print board
0's main RAM hash every frame and its whole-state hash every 100. From a
linked state at frame 4700 of the fight above (`--save-state`), 1100
frames with presses on both boards: board 0 the same every frame (1100
RAM hashes, 11 whole-state hashes), and the stood-in network board gave
every one of the 1,271,600 reads the value it gave linked. In play the
main board's only writes are its block (0x900 bytes, 576 32-bit writes,
about 0.68 of a frame in, in one burst of 2,000 cycles); the rest is
reads and the clock. When it's written doesn't matter: the block held and
written at 2.0M, 2.4M or 2.8M main cycles after the frame's end (0.69,
0.83, 0.97 of a frame; `--link-standin-at CYCLES`), board 0 the same every
frame (the network board sends it only early in the next frame).

So with one board a PC, each remote cabinet is its network board (a small
68000) plus its block each frame, which is this board's shared bytes and
the remote's own; it could even send its whole block XORed with the one
predicted here (no need to know what each byte means). Guessing a
remote's own bytes until they arrive (`gamerun`-free scratch analysis,
frames 4600-5790): the buttons as the frame before 99.3% of frames; all
of a record's own bytes as before only 3-12%, or as before or carried on
at the same rate 22-39%. Almost all the misses are one 16-bit value,
record offset 0x0E-0x0F (wrong in 685 and 894 of 1189 frames on the two
boards); the camera-like 0x08-0x0B in 30-109, the rest under 70, the
buttons 8. What 0x0E is (a value that wobbles each frame) is the next
question: if the game's own code can compute it here, guesses would miss
about as seldom as Mode B's.

**What the own bytes are (2026-10-28).** Found with `--watch-write` (now
also printing r14), `--peek [B:]ADDR:LENGTH@FRAME[:N]` and `--ram-dump
B:LO-HI@FRAME:N FILE` (board 0's RAM each frame, searched for the values
board 1 sends, at the same logic counter ±2: a value found at the same
frame is computed on every board; found only 2 frames later, at the
received copies, it is that cabinet's alone). The block is copied each
frame (0x4E88, a copy adding a checksum) from main RAM 0x141000; each
record from the game's own at 0x140200 (r13 = 0x108000; players' objects
at 0x1A0000 + 0x4000 n, enemies' at 0x1B0000 + 0x4000 n). Record fields
(block offsets; the block's bytes are each 32-bit word reversed):
- 0x04-0x07: the cabinet's inputs (0x100100, bits moved): its own.
- 0x08-0x0B: its player's facing (player +0x2A, and +0x74 or +0x76),
  written by 0x55048. Computed by every board (board 0's copy of player
  2 the same, 100% of frames, before the record reaches it).
- 0x0E-0x0F: **its camera's heading**, camera object (pointer at
  0x104150, 0x11D480) +0x2A: written by 0x2C4DC each frame from the
  camera's position (+0x10-0x18) to the point it looks at (+0x404-0x40C)
  through an atan2 (0xC120); +0x28 the pitch. Moving that value doesn't
  turn the picture (the renderer uses the two points); every board puts
  it in that player's object (+0x3334) with the facing, two frames on:
  the stick moves each player relative to their own camera. Only that
  cabinet has its camera: its own, changing almost every frame as the
  camera eases after its player.
- 0x10-0x13: its player's state flags (player +0x00): computed by every
  board.
- 0x14-0xD7: a sync check entry for each character, the 4 players then
  the 8 enemies (0x747DC): its flags word, four status bytes and the sum
  of +0x74, +0x76, +0x3C, +0x3E and the position floats +0x380-0x388.
  The same on every board, but for the players not playing (their
  objects keep each board's own leftovers; constant) and the enemies'
  flags' low byte (bits 0x08 and 0x10, differing now and then between
  boards, a few values in 1100 frames: per cabinet, perhaps whether it's
  in that cabinet's view).
- 0xD8-0xDF: the logic counter and frame bits (the same on every board).
- The header: two per-cabinet counters (0x000, 0x058, one up each frame)
  and constants.

So in play a cabinet's own data is its buttons (seldom changing), its
camera's heading (every frame), a few enemy flag bits (seldom) and two
counters (one up a frame). Through a long fight (boss, players beaten
down; 4705-9690) the same list. Outside a shared game (a player joining,
CONTINUE?, game over, attract: the cabinets each on their own screens)
nearly the whole block is the cabinet's own: those phases would send it
whole. Not understood: 9000-9900 (players being knocked down) the shared
check words differed between the boards in about a quarter of frames
(the pairing by logic counter slipping, or a real difference).

**Tested (2026-10-28): a remote player's camera can be run here, exactly.**
`gamerun --camera-record 1:FILE` records board 1's camera (0x420 bytes
from 0x11D480) as each of its updates starts, with the logic counter;
`--camera-test 0:FILE` hooks board 0's camera update (0x2C4DC, a hook
added to kHooks for it) and runs the same game code once more on the
side, with a second camera in the camera's place: started from board
1's recorded camera at the first update, then run on by itself. The side
run has no scheduler and no interrupts, and RAM, the CPU and the clock
are put back after (`recomp::Context::set_aside` / `put_back`, a debug
aid), so board 0 runs on as without it: its main RAM hash the same every
frame, and its whole state every 100 (1100 frames, checked against the
recording run). The second camera's heading against board 1's at its
next update:

| run (from the fight state at 4700) | updates compared | heading the same, run on by itself | from the recorded camera each time |
|---|---|---|---|
| both players moving and punching, to 5800 | 1098 | 100% | 100% |
| player 2 moving, the boss coming in, players knocked down, to 9700 | 4998 | 100% | 100% |

So the camera's heading follows from the shared world and the camera's
own past alone: a PC can run each remote player's camera itself (the
game's own code, a second camera object for each), and the remote's own
data left to guess is its buttons, a few enemy flag bits and the two
counters. The whole 0x420 bytes copied matched only now and then (0.1-61%):
some of that range changes outside the update (not all of it the camera,
or the renderer's), but the heading never drifted. The update also writes
outside the camera: each character's +0x34A0-0x34BF (players' and
enemies' objects; one of the sync list's status bytes is +0x34A0: values
for that camera, made by the side run too) and the stack (0x73EE40-
0x73EFA0).

**Every check (2026-10-28): board 1's link data rebuilt from board 0
alone, exactly.**
- The shared check words: with each record paired by its own logic
  counter (+0xDC; the earlier pairing took only the newest slot and
  slipped), every character's checksum the same on both boards in 4959
  of 4960 game frames. The one left is player 2 dropping out (below).
- The enemy flags' low byte: bits 0x08 (on that cabinet's screen) and
  0x10 (just outside it), set by the view test 0x33A6C in each
  character's update (players from 0x51824, enemies from 0x52230): the
  character's position through the view matrix (0xBCEC, f20-f31) against
  the screen's edges (f12-f15, widened by f19). Board 0 uses board 1's:
  the stand-in's blocks with them all 0x03 (`--link-standin-patch
  enemy-flags`) changed board 0's RAM beyond the received copies
  (0x100033-0x10004F, 0x10009B, 0x103073, objects' flags). The view matrix
  is camera +0x640 (0x11DAC0), made after the update by 0x32578 (the
  camera's zone 0x4FDD4 at +0xAFC and +0x170, ..., the matrix): so the
  "camera" is 0xC00 bytes, and the side run is the update then 0x32578.
  Each view test run on the side with the second camera's matrix in
  f20-f31: the flags low byte as board 1's in 100.00% of 35,000
  character-frames (board 1's record of logic L carries the tests of
  L-2).
- The rebuild (scratch tool, not in the repo): each record of board 1 =
  board 0's of the same logic counter, with board 1's buttons (sent), the
  facing and flags from board 0's copy of player 2 (0x1A4000, `--ram-dump`),
  the second camera's heading and every character's view bits from the
  side runs (`--camera-test` writes them to FILE.view), the players not
  playing as board 1 had them when the test began; each header = board
  0's, board 1's two counters one up from its last and its constants.
  Byte for byte against board 1's real ones:

  | run | records exact | headers exact |
  |---|---|---|
  | from the fight state, player 2 moving, the boss, players knocked down (to 9700) | 4995 of 4995 | 4996 of 4996 |
  | from power-on, the second camera started just after player 2 joins (frame 4460) | 1527 of 1527 | 1528 of 1528 |

  So a joiner's camera need only be sent once, in the join state.
- The cost: the side runs' game code 0.35-0.81 ms a frame in the tests
  (two camera runs, the test's free one and its one-step check, and 7
  view tests), so about 0.4 ms a frame a remote player: against about 6
  ms for running its whole board.
- Out of the shared game: with nobody pressing anything, player 2 knocked
  out (frame ~9622, time running out) writes record +0x100 alone (0x08
  from 0x4C21C, then 0x04 and 0x14 from the link code 0x6EBCC / 0x6EDD4)
  and leaves the shared game for CONTINUE?: that is the one frame whose
  checksums differed (logic 8479), the second camera stops matching from
  there (logic 8482 on: board 1's own screen now), and header +0x04 is
  that cabinet's own in those phases. As with joining, a cabinet out of
  the shared game (knocked out, continue, game over, attract) would send
  its block whole until it is back in.
- Not tested: a stage's change (no two-player state reaches one: mashing
  punches on both boards cleared enemies but not the room before time
  ran out; the bot plays one board); a third and fourth player.

**Across a gate (2026-10-28): the camera also takes the game's events.**
The owner played a network game hosted alone (the window's F9 in network
play now saves every cabinet: spikeout-net-<frame>.state, which gamerun
--boards N --parallel --load-state runs on from) to "BREAK THE GATE!!",
stage 1; player 2 joined from it in gamerun (coin, start, the game
select, "HERE COMES A NEW PLAYER."), both broke the gate and went on
through two areas (frames 6250-8400). The second camera, run one step
from board 1's each time: 100%. Run by itself it went wrong at the gate:
code other than the camera's writes straight into "the camera" (board
0's), as the gate's script does (0x5D21C sets its mode, +0x48, to 8,
with 0x345EC and 0x372D4 setting its parameters, at the same game frame
on both boards). `--camera-test-mirror` passes such writes on to the
second camera (a write watch on the camera; the camera's own being the
update, from its hook until 0xC670 is called from 0x32514 just after it
returns, and the view routine, 0x32578, until the first view test: two
more observer hooks): the gate then right, 83.8% of frames by itself
(from 72.6%). But not every such event is shared: at logic 5485 0x5E550
writes camera +0xB80-0xB87 on board 0 with values board 1's camera
didn't get (a per-cabinet effect, perhaps a shake for its own player),
and from there and the next area (0x30154 sets mode 0x15 at 5614) the
second camera drifts. So running a remote player's camera means knowing,
for each kind of camera event, whether it is shared (copied) or that
player's own (to be made for the remote player): the events seen so far
0x5D21C, 0x345EC, 0x372D4 (the gate), 0x5E550, 0x30154; later stages
may have more.

How many there can be (2026-10-28). A scan of the recompiled code (every
function loading the camera pointer, `lwz rX, -16048(r13)`, and what it
stores through it; a scratch tool): 112 functions load it, 59 store into
the camera: about 10 the camera's own (setting it up, the update, the
view), about 10 only its flags word (+0x00), about 24 setting its mode
(+0x48, mostly a few lines each, as 0x5D21C: stage script commands), and
about 15 other fields (placing it and its target, and an area at
+0xB00-0xB9F, effects). Plus helpers given the pointer (0x345EC,
0x372D4). `gamerun --camera-events` counts, on every board, the writes
into the camera by code other than its own (the update's and the view
routine's times from their hooks, as for --camera-test-mirror), and with
two boards compares each writer's writes by game frame, offset and value:
- attract mode, 30,000 frames (the game's own demo play): 22 writing
  blocks, of them start-up (memory cleared, the camera set up at frame
  213) and 0xBE14 (0x32470's positions from player 1), so about 12 events:
  mode and placement (0x372D4, 0x345EC, 0x69E30, 0x6AD9C, 0x2C480) and the
  +0xB00 area (0x34348, 0x3442C, 0x4A1B0, 0x6B18C, 0x6B5DC/0x6B618 written
  every frame for long stretches, 0x6B6C8/0x6B6D8, 0x6C01C);
- the gate run (two players): 0x372D4, 0x5D21C and 0x5E550 the same on
  both boards (shared), 0x345EC not (18 writes on board 0, 3 on board 1:
  each cabinet's player's, it seems), 0xBE14 each board's own;
- the long fight: 0x32A80 nearly the same (112 against 114), 0xBE14.
So 0x5E550 (above) is shared: the drift after logic 5485 is something
else (0x345EC, or when the copied write lands). The +0xB00 area's
writers, seen in attract, are still to be classified in a two-player run. The empty enemy slots (enemies beaten before player 2
joined) keep different leftovers on each cabinet, as the empty player
slots do, until reused.

Debug aids added for these (gamerun): `--camera-trace N` (board 0's camera
updates and view tests: return address, r12, r14, the screen edges, the
view matrix and where it is in RAM), `--camera-test-from FRAME`,
`--link-standin-patch enemy-flags`; the hook list has 0x2C4DC and 0x33A6C
(observers: single-player's sound and save state the same, byte for
byte, with them).

### The camera events over the whole game, one player (2026-10-29)

The bot's run to the end (tools/spikebot.cpp, `--record-inputs`; docs/
bot.md) replayed by gamerun (`--load-state S --inputs FILE`: the bot's
buttons and RAM writes each frame, its RAM hash every 60 frames checked;
4 segments, every hash matched) with `--camera-events`. Segments (states
and inputs git-ignored, in build/bot and build/linkstudy): stage 1
(build/bot/bot-3500.state, build/linkstudy/stage1/inputs.bin, to frame
50904), seg2 (build/bot/fullrec2/owner-50707.state, seg2/inputs.bin, to
54639), seg3 (fullrec3/owner-62721.state, seg3/inputs.bin, to 72089), seg4
(fullrec4/owner-72989.state, seg4/inputs.bin, to 198905: the last stages,
the final boss, the ending). Between them the owner played (no inputs).

Three kinds of camera event, for one board per PC:
- **A. Stage script commands** (shared: the script runs the same on every
  cabinet; copied to the remote camera). The interpreter (0x5A980, a task:
  the task's +16 the current area's script, in the program image in RAM,
  walked from its start each frame) reads records: byte 0 the type (0 the
  end, 1 a condition, 2 an action), byte 1 the command, byte 2 the
  record's length. Conditions' handlers are at 0x8BA60 (22), actions' at
  0x8BAB8 (86). 11 actions write into the camera. Seen (the writing block,
  the action): 0x05 (0x5C73C; block 0x5C888, +0xB88/+0xB8A), 0x0A
  (0x5D21C, the gate's mode: +0x48, +0xC8, +0x514), 0x24 (0x5DB54,
  +0x400), 0x2B (0x5DE28, +0x154), 0x2D (0x5E004; 0x5E048,
  +0xAD4-0xAF4), 0x39 (0x5E230; 0x5E28C and 0x5E2B8,
  +0xB00/+0xB02/+0xB74), 0x40 (0x5E520, +0xB70/+0xB72), 0x4A (0x5E538;
  0x5E550, +0xB80-0xB86). **Never seen yet:** 0x09 (0x5D20C: +0x840),
  0x18 (0x5D81C: +0x400, the position +0x10/+0x14/+0x18, +0x28/+0x2A) and
  0x3F (0x5E48C: +0x404-0x40C and +0x10-0x18, floats, +0x28/+0x2A).
  Where the scripts use them (a scan of the program image for action
  records, each starting a chain of records that ends): 0x09 nowhere (no
  script uses it); 0x18 (4 bytes, no argument) at 0xAEA84, 0xAEE54,
  0xBFC70, 0xC00FC, 0xCC08C, 0xD31C4, 0xD3660; 0x3F (8 bytes: a pointer)
  at 0xB2A64 (0xB342C) and 0xB4EA0 (0xB5934). Which areas' scripts ran
  when (the task's +16, `--peek 11BA8C:8@FRAME:N` over the bot's run;
  0xAF288 between areas): 0xD44EC (stage 1's start, frame 3501), 0xD538C,
  0xD5C44, 0xD6476, 0xAEE28 (19609), 0xAE6C8, 0xA83DC, 0xA9238 (50708),
  0xAADD4, 0xAF85C, 0xD31A4 (66225), 0xCCDCC, 0xCEB8C, 0xCF724, 0xD0714,
  0xD1DBC, 0xD3DF4, 0xBFC50 (102655), 0xB2C08, 0xB7670, 0xB82DC, 0xB4800
  (123472), 0xBBAC8, 0xB3E84, 0xBC1F0, 0xBCE20, 0xC0C29, 0xCC06C
  (151913), 0xC367C, 0xC4888, 0xC7340, 0xC7688, 0xC8F60, 0xC9D84 (the
  final boss, 191314), 0xCC650, 0xCA878 (the ending, 195746). So 0x18 was
  seen after all: its handler only calls 0x37258 then 0x372D4 (the
  report names the writing block, not its caller), which wrote the camera
  the frame before the scripts holding 0x18 started (0xAEE28: 19608,
  0xD31A4: 66224, 0xBFC50: 102654, 0xCC06C: 151912). 0x37258 and 0x372D4
  are called from other code too: to sort them, the caller (LR) of each
  write is needed, a script's meaning shared. Each record's own script
  (its chain of records walked from a start in the table below): 0x3F's
  0xB2A64 in 0xB2A3C's, 0xB4EA0 in 0xB4E78's; 0x18's 0xAEA84 in 0xAEA58's,
  0xC00FC in 0xC00DC's, 0xD3660 in 0xD3640's: none of them a script the
  interpreter task above ran. Every script's start is in one table,
  0xA1D2C-0xA2028 (in twos and more: the area scripts above with the
  script before each, perhaps its set-up, which the task's +16 never
  showed; perhaps run by another task, or within a frame). Not yet known:
  which of the table's scripts are areas the bot never entered (the hidden
  route) and which are run some other way. Ways on: an observer hook at
  the action dispatch (0x5AB30: r31 the record, byte 1 the action) logs
  every action run, the definitive "seen"; the conditions (type 1 records)
  before an action say what makes it run; what writes the task's +16 from
  the table says which gate leads to which area.
  **Done (2026-10-30): `gamerun --script-actions`** (an observer hook at
  the dispatch's block, 0x5AB18; every record run, by its address, with its
  action, runs and first frame). Over the bot's recorded run (the four
  segments' `--inputs` replays, every RAM hash matched with the hook in;
  stage 1's inputs end at frame 23006, not 50904; seg2 logged none) the
  camera actions run: 0x05, 0x0A, 0x2D in every stage; 0x18 at 4 of its 7
  records (0xAEE54, 0xD31C4, 0xBFC70, 0xCC08C); 0x24, 0x2B, 0x39, 0x4A;
  0x40 only at the final boss (0xC92A0, 0xC94B8, 0xC9F7C, 0xCA204,
  0xCAB5C). Never: 0x09 (in no script) and 0x3F (both records in scripts
  this run's areas never were). So 0x18's other three and 0x3F are on the
  route not taken (the gates' other branches): runs through those would
  see them.
  **The sewer route (2026-10-30):** the bot broke the unmarked gate after
  Victor (spikebot `--unmarked-gate`, docs/bot.md "Gates, and the unmarked
  ones"; from `build/bot/fullrec/bot-31704.state`, recorded in
  `build/bot/sewer2`): Clint's concrete channels, three bosses at once
  (48504; Huey, Dewey and Louie by the guides), the two-arrow area
  (0xAB820 ran), back on the arrow route's walkways and the area at 120 45,
  then the story scene to a new stage at frame 59006 (the guides: stage 4,
  stage 3 skipped). Replayed with `--script-actions` (490 of 490 hashes):
  **0x18 at 0xD3660** ran (frame 59006, the stage change's script 0xD3640;
  the arrow route's change to stage 3 runs 0xD31C4).
  **The two-arrow area's other gate** (0xAB844's 0x07/0x08, where the
  sewer route broke 0x2B; `build/bot/branch-ab` from sewer2's 50916): two
  stage 2 areas the arrow route never has (0xAC45C, 0xACE9C), the
  basketball court (stage 2's last boss there; 0xAD030 ran: 0xAD054's
  area), the bonus round, then the mall stage (the guides' Astro Mall;
  Rikiya). Replayed to frame 87222 with `--script-actions` (605 of 605
  hashes): **0x3F at 0xB2A64** ran (frame 66459, the change to the mall:
  the set-up script 0xB2A3C), 0x18 at 0xBFC70 (seen before).
  **Route bit 0x0400** (found by reading the scripts, docs/bot.md "The
  route, read from the scripts": area 15's unmarked gate 0x0B/0x0C, broken
  from branch-ab's 61116; `build/bot/route57`, then `route57b` from 63520):
  stage change 57 then "Stage 3D, Astro Mall" (the branch's was 3C).
  Replayed (110 of 110 hashes): **0x18 at 0xC00FC** (frame 66011, the
  change's script 0xC00DC) and **0x3F at 0xB4EA0** (66462, area 24's set-up
  0xB4E78). Both 0x3F records now seen, and three of 0x18's four unseen;
  left: 0x18 at 0xAEA84 (area 22's script, which no go-to-area record
  names) and 0x09 (in no script).
  **Neither can run, by the code (2026-10-30).** An area starts from the
  byte -16365(r13); every store to it, and to the bytes feeding it
  (-7558, -16265), in the recompiled code: actions 0x00, 0x35/0x36 and
  0x01 (constants in the scripts: none is 22), the game flow 0x4BB74
  (starts what action 0x01 set), the area task's save and restore
  (0x72860 / 0x5A388: the area it was in, for a cabinet joining), a
  joining cabinet's copy from another (0x7327C, 0x60B04) and the stage
  ends' table (0x60A40: areas 83, 84, 85, 88 to their next stages). The
  area table lookup (0x5A94C) has those two callers only, and nothing
  points into area 22's scripts but the table itself. So area 22
  (0xAE9EC/0xAEA58) is never started: left-over content. Action 0x09
  (0x5D20C: the camera's +0x840 = 0) is called by nothing but the action
  table, and no record in the program image uses it (the one 0x0209
  pattern in all of RAM, at 0x4E6814, is in 3D data, not a script). Every
  camera action that can run has been seen.
- **B. The camera's own code** (run for the remote player: proven exact,
  `--camera-test`). 0xBE14 (+0x4A8-0x4BF, every frame) is each board's own.
- **C. Other code**, to sort as shared or that player's own: 0x32A80
  (+0xAC6), 0x33490 (+0xAC8-0xAE8), 0x345EC (+0xD2-0xD4: per player, from
  the gate run), 0x37258 (the position, +0x400), 0x372D4 (+0x48, +0x4A,
  +0x400, +0xAC6), 0x7682C (+0xB10-0xB1A); only at the final boss 0x33078
  (+0xB72, frames 191313-193046); only at the ending 0x2C480 (frame
  198414: +0x4B, +0xD1-0xD4, +0x113-0x128, +0x400), 0x69E30 (+0x48,
  +0xC8) and 0x6C01C (+0xB80). The static scan's other writers (about 40
  functions) weren't seen in one player's run. Sorting them needs
  two-player runs over the whole game (`--camera-events` with two boards
  compares each writer's writes by frame, offset and value): the bot
  driving two boards.

**Kind C sorted by reading the code (2026-10-30).** `--camera-events` now
gives each writing block's caller (LR: `00033490 (from 00033228)`), and the
writing block is often not the writer: the report names the last block run,
so a store made just after a call returns is put on the callee. 0x37258 and
0x372D4 are the game's register save and restore helpers (they write only
the stack); the LR names the code that really wrote. Every writer seen over
the bot's game, with its caller, read in the recompiled code:
- **The camera's own code** (r12 the camera; called from the function at
  0x32990 after the part that `--camera-test` times as the update, so
  outside its window and counted here; to be run for the remote player
  with the rest, not copied; not yet checked that `--camera-test` does):
  0xBE14 and 0x4584 from 0x32514/0x32540 (0x324C4: the camera's points
  relative to 0x1A0000, turned by its heading, +0x4A8-0x4BC); 0x32A80
  (0x32A44, called from the update at 0x32A1C: counts +0xAC6 down while
  the flags word's 0x02000000 is set); 0x33490 from 0x33228 (0x33164,
  called at 0x329F8: +0xAC8-0xAD0 eased toward the local player,
  -16348(r13)); 0x33078 (0x32E78, called at 0x32A10: a counter at +0xB72, the final boss);
  0x2C480 from 0x324DC (one of the camera's mode handlers, through the
  table at 0x91B04, chosen at 0x324C4; the ending's mode: +0x4B,
  +0xD1-0xD4, +0x113-0x128, +0x400).
- **Shared** (the same on every cabinet; to copy): every script action,
  through either interpreter (0x5AB18's dispatch, or 0x5A824's at 0x5A874,
  which runs a script through within a frame: the "set-up" scripts the
  area task never showed may be these; `--script-actions` now hooks both);
  0x345EC called from 0x5CA84 (inside action 0x05's handler, 0x5C73C, every
  time it runs); "0x372D4" from 0x1D8CC and 0x1DC04, really 0x1D894 (in
  0x1D734: a sequence run off the area object's counter, 0x10C13C +674,
  with sounds and a 2D message; at count 13 it sets the flags word's
  0x02000000 and +0xAC6 = 240) and 0x1DB94 (its end: both cleared); the gate
  run found these the same on both boards. "0x37258" from 0x5D824 (action
  0x18).
- **The player's own** (to make for the remote player): 0x345EC called from
  0x260CC (a character's routine, only when the character is the local
  player, -16348(r13), and its +0x1E68 byte is set: a shake, +0xD2-0xD4,
  from the table at 0x90114); the gate run had it 18 times on board 0 and 3
  on board 1. Also 0x345EC from 0x21CD4 (when the character, or the one at
  its +272, is the local player) and from 0x22770 (shake 7, when the
  character's +114 is the player the camera follows, the camera's +0x4A).
  And the cabinet's own game flow (the state machine at 0x49384, its mode
  byte -16374(r13)): the ending, 0x4BE54 (the camera's mode +0x48 = 10,
  +0x4A = 0, +0x400 = 2: "0x372D4" from 0x4BEB0) then 0x4BEE4 each frame
  running a cut scene's timeline, 0x69D84 (0x69E30 from 0x4BF88: a frame
  counter against a table setting +0x48 and +0xC8), skipped by the
  cabinet's own button held 40 frames (-32512(r13)), so each cabinet's
  though the cabinets reach it together; and the game over: the continue
  screen and then the ranking's name entry keep their working values in
  the camera's +0xB04-0xB1E (0x7682C from 0x4B68C, where the continue
  countdown, -7523(r13), reaches 639, and from 0x4BDD4 after the ending:
  the local player's score, +16136, and character; 0x76F78, 0x76868 and
  0x76944 from 0x4BFCC/0x4BFD0; it reads the cabinet's own buttons,
  -32508(r13), and the backup RAM's ranking), then the cabinet's reset
  (0x4942C: +0x840 = 0, called at 0x494CC after 0x51FAC; 0x6C01C from
  0x6BB28, 0x6BAA0 setting the effects up again: +0xB80 and flags). These
  last are the remote cabinet's flow, not its player's view in play: for
  one board a PC, the remote camera is needed while its player plays, and
  what the remote cabinet shows after its game over is its own business.

The local player's pointer, -16348(r13) (0x104024), is 0x1A0000 on board 0
and 0x1A4000 on board 1 (checked in a two-player state): code that tests
it, or reads the local player through it, is each cabinet's own.

Checked on two boards (2026-10-30): the bot's two-player run
(build/bot/two6, docs/bot.md) to stage 2's fence gate, then from its state
at frame 27865 nobody pressing (gamerun --boards 2 --parallel
--camera-events --script-actions, 13,450 frames): player 2's game ended
first (board 1 back in attract mode by 30000), then player 1's (the
continue countdown at 30000). 0x7682C wrote on board 0 only (frame 29961,
its continue screen), 0x33490 too (board 0's camera easing toward its
player, until 29761), "0x372D4" from 0x1DC04 too (29770); board 1 alone set
up its attract mode (0x4A1B0 from 0x496A0, +0xB00). The rest, from ~31700,
is both cabinets in attract mode running the same demo (0x69E30, 0x6AD9C,
0x2C480, the +0xB20-0xB30 writers, even 0x345EC from 0x260D0, the demo's
player being the same on both): the same on both boards. No script action
ran in that time.

Both players fighting (2026-10-30): spikebot --boards 2 from
build/bot/two-start.state without --idle-others (the bot playing both, in
turn), 3,000 frames of stage 1, recorded (--record-inputs: linked boards'
now, docs/bot.md) and replayed with gamerun --boards 2 --parallel
--load-state build/bot/two-start.state --inputs build/bot/bothfight/
inputs.bin --camera-events (every hash on both boards matched, 50 and 50).
0x345EC from 0x260D0 shook board 1 alone at frame 6657 (player 2's charge
attack) and board 0 alone at 7414 (player 1's sweep): "each board's own
(none the same)". A player's shake runs on that player's cabinet only, as
the code says (the local player test), so for one board a PC the remote
player's camera needs its own. The rest was as before: the script's
actions (0x5D21C, 0x5E048, 0x5E550, 0x345EC from 0x5CA8C) and the
area-start sequence shared, 0x33490 each camera's own easing. 0x21CD4 and
0x22770 didn't come up in these 3,000 frames.

With both dispatches hooked, stage 1's replay (every hash matched, so the
new hook changes nothing) runs 51 action kinds, 394 records (from 49, 290):
the second interpreter runs records at 0xA82DC-0xA88F4 and others among
the area scripts' (0xAE5F8, 0xD47C4, ...); two kinds only there, 0x29 and
0x31; of the camera actions 0x05 (0xA84A8) and 0x0A (0xA84E0) more often.
Still no 0x3F, and 0x18 no more than before (lists in
build/linkstudy/actions: stage1.txt before, stage1-both.txt after).

Four boards (2026-10-30): gamerun --boards 4 --parallel from power-on (the
link setting 1 on board 0, 2 on the other three: 3 and 4 are not slaves,
those boards stop at "TWO PROCESSORS DETECTED"), the players joining one
by one (presses as the two-board command's, boards 2 and 3 at 4200-5250
and 5800-6850), all four in one game by frame ~8000 (THE NEW TEAM, then
Spike, White, Linda, Tenshin together), then nobody pressing until every
game ended and the cabinets were back in attract mode (state:
build/linkstudy/four2/four-8000.state). With --camera-events:
- the area-start sequence (0x1D894, from 0x1D8CC) runs on every cabinet in
  the game each time a player comes in (board 0 at 2948, 4573, 6182, 7792;
  board 3 only at 7792, its entry): shared, as sorted above;
- its end, 0x1DB94 (from 0x1DC04), also comes at each cabinet's own game
  over (11910, 12717, 13443, 14163): one of its two callers is the
  cabinet's own flow;
- the continue screen (0x7682C) at each cabinet's own player's end
  (12101-14355); the rest new here (0x4B428 from 0x4B410, 0x5197C from
  0x4A30C, 0x51FE8 from 0x4B378, "0x372D4" from 0x4A4E0) is in the game
  flow's code (0x49384-0x4C020), each cabinet's continue and game over;
- after ~15000, attract mode on all four (the shakes from 0x21CDC and
  0x260D0, 0x69E30, the +0xB20 writers). These read "none the same" though
  they come at the same moments (the boards' frames one apart):
  --camera-events matches writes by the game's logic counter (0x1000A8),
  and with every game over each cabinet's counter goes its own way (not
  checked further); in the two-board check, the same demo writes matched.
Nothing camera-related that depends on there being more than two players
turned up; the players' own shakes while several play are still to see
(the bot's two-player run).

## One board a PC: the stand-in, step by step (2026-10-30)

**A remote cabinet is its network board and one block a frame.** From a
linked state at frame 4700 (both players in, `build/onepc/fight-4700.state`)
to 5800, both pressing, board 1 recorded (`--link-record`) and then stood in
for (`--link-standin`); board 0's main RAM every frame and whole state every
100 against the recording run, 3790 lines:
- the stand-in as before (every call replayed): all the same;
- `--link-standin-no-reads` (the main board's reads left out: they change
  nothing on the network board, `CommBoard::io_read` const): all the same;
- and `--link-standin-coarse` (its own syncs left out too: the network
  board brought to the time only at the slices' meetings and frames' ends):
  all the same;
- and `--link-standin-at 2400000` (the block written in one burst 2.4M
  cycles after each frame's end): all the same.

From power-on (the linking repro, board 1's calls recorded to frame 5690,
a scratch tool over them): after start-up (the memory tests and the
firmware loaded, frames 17-700) the main board writes nothing to its
network board but the block (576 32-bit writes a frame); a few stretches
have none (loading: 2300-2399, ~4200).

**Where the block comes from (main RAM; the network board's view of each
32-bit word byte-swapped against the main board's).** The cabinet's live
block: a header at 0x140100 (0x100 bytes) and its record at 0x140200
(0x200). The link code (0x6EE68 / 0x6EEAC, memcpy 0x4E88) copies them into
its outgoing block at 0x141000 (the header, then four records 0x141100,
0x141300, 0x141500, 0x141700, one a frame in turn), which goes to the
network board; what came in is copied from its shared RAM (0xC0000D00 on)
to 0x142000-0x142FFF (0x6EFA0) and on (0x6F040, 0x6F11C). The bytes that
differ between two cabinets in the same game (both blocks dumped with
`--link-dump` over the fight, records paired by their logic counter at
+0xDC, 3671 pairs), in the sent order, and in RAM:

| sent | the record in RAM (0x140200 +) | written by |
|---|---|---|
| +0x05 | the word at +0x04 (the buttons) | 0x6DA90 (from 0x6D928) |
| +0x08-0x0B | the halfwords at +0x08, +0x0A (the camera's heading) | 0x550CC (the player's update, 0x51824) |
| +0x0E-0x0F | the halfword at +0x0C | 0x550CC |
| +0x11-0x13 | the word at +0x10 (flags) | 0x6DA90 |
| +0x34-0x37, +0x40-0x43 | the float of the 12-byte character entries at +0x2C and +0x38 | 0x74808 / 0x74884 (from 0x742CC) |
| +0x44, +0x5C, +0x68, +0x74 | the flags word's low byte of the entries at +0x44, +0x5C, +0x68, +0x74 (the on-screen bits, 0x08 / 0x10) | 0x74884 |

The character list: 12-byte entries from +0x14 (a flags word, four bytes,
a float). The header's own bytes (sent +0x000-0x001, +0x014-0x015,
+0x01C-0x01D, +0x020, +0x025-0x026, +0x042-0x047, +0x04C-0x04D,
+0x058-0x059): counters at its +0x00, +0x1C (the logic counter), +0x58
(written by 0x6D9C4), the rest each cabinet's constants. Next: each
field's source on the other board (the side camera for the heading and
the on-screen bits, board 0's copy of the remote player for the rest),
then gamerun making the remote's block itself, checked against these.

**Better: the remote PC sends its block (2026-10-30).** With one board a
PC, the remote cabinet's board runs on the remote PC, which has its block
exactly: no need to make it here. Its per-cabinet bytes are its own
buttons word (0x100100, 0x6DA90 writes it into +0x04), its player's
object's first word (0x1A0000 + 0x4000 a player, +0x10), its camera and
view (the player's update, the character list) and its counters; all of
it is in the block its main board writes. Each frame's 0x900 bytes XORed
with the frame before change by 26 bytes on average (both boards over the
fight; packed alone by zstd, 82 bytes a frame, at most 108: 4.6 KB/s; a
plain byte-diff would be less). With an input delay (as Mode B has) it
arrives in time; making it here (the side camera, board 0's copy of the
remote player) is only for guessing it under rollback, later.

`--link-standin-blocks` proves it: the stand-in takes from the recorded
calls only each frame's writes (as the remote PC would send them; the
frames counted by their ends) and keeps its own time: the network board
brought to each slice's meeting at its nominal cycle (display lines 7,
15, ... 383: frame start + 40 lines of VBlank + the line's) and to each
frame's end, the block written 2.4M cycles after the end of the frame
before it (`--link-standin-at`), frames without one (loading) skipped. All
board 0's lines the same as the recording run's:
- the fight (from fight-4700.state, 1100 frames): 3790 of 3790 (once the
  stand-in also ran the meetings of the frame the log stops in: without,
  only the last whole-state line differed, packets left on their way);
- the bot's two-player run (`build/bot/tworec`, its linked inputs, both
  boards at once): stage 1's last area, its boss, the story scene and the
  change into stage 2 (from bot-19730.state, 2997 frames, 2868 blocks: 129
  frames loading with none): 3030 of 3030; a boss, the gate called (29260)
  and broken (29757) and the next area (from bot-28449.state, 2689
  frames): 2760 of 2760. (From bot-28449 both runs part from the bot's
  recording alike at 31020: a replay matter, not the stand-in's.)
- standing in for the master (board 0; board 1 checked, the fight):
  3705 of 3705: either cabinet can be the one stood in for;
- from power-on (the linking repro, `--clock 1800000000`, to frame 4926):
  5014 of 5014, through the start-up's writes (the memory tests, the
  network board's firmware, its start: up to ~2,500 writes a frame, all
  written in the frame's one burst), attract, player 1's start, and player
  2 joining on the stood-in cabinet (its coin, start and select carried by
  its writes alone). Without `--clock` the whole-state lines differed
  every 100 frames while RAM, the CPU, the frame timing and the network
  board (`GAMERUN_STATE_PARTS=1`) were the same: the real-time clock, set
  from the PC's time at each run's start.

So a PC can run its own board and stand in for every other with what that
board's PC sends: each frame, its main board's writes to its network
board (its block in play; more at start-up).

**A dropped cabinet, its blocks made here (2026-10-30).** The owner wants
every feature with one board a PC: a player who drops stands idle. With
no PC running that cabinet, every other PC makes its block from what they
all have alike. `gamerun --drop B@FRAME`: board B's main board stops at
the end of FRAME (its PC gone); from there its network board is fed made
blocks (`made_blocks`), at the stand-in's times:
- the header: board 0's, with B's own bytes as its last block had them,
  and its three counters (+0x00, +0x1C the logic count, +0x58) one up a
  frame;
- the next record, in its slots' turn: **board 0's record for the logic
  count B is at.** A slave runs a frame behind the master (board 1's +0x1C
  one less than board 0's: 0x0DBD against 0x0DBE at the fight's start), so
  that is board 0's record from the frame before, still in its slots.
  Taking board 0's newest instead gave "Communication error!! Please call
  service staff (Sync_sys_broken)" within a frame;
- in it, B's own fields: no buttons (+0x04); from board 0's copy of B's
  player a frame before (GAMERUN_ONEPC_CHECK measured it: all 3500 frames
  of the fight): its facing (+0x08, the player's +0x2A), +0x0A (its +0x76
  when its +0x44's top bit is set, else +0x74; 0x550CC) and its first word
  (+0x10; 0x6DA90); held as B's last record had them: the camera's heading
  (+0x0C), the empty slots' leftovers (+0x34-0x37, +0x40-0x43, constant)
  and the on-screen bits (+0x47, +0x5F, +0x6B, +0x77).

From the fight state, board 1 dropped at 4800, player 2 idle from then:
the game goes on (board 0 to frame 8452 as without the drop, no link
error), player 2 standing and being hit ("HELP!!"). Against the run where
board 1 ran on idle (both dumped, `--link-dump`, by data frame): the first
three made blocks differ from the real ones only in the camera's heading
(record +0x0E); over 400 frames the heading (+0x0E/0x0F), one character's
on-screen bits (+0x068, 20 frames) and a few flag bits (+0x11-0x13, the
game parting from the other run once the views differ). Every PC makes
the same blocks (only the shared game goes into them), so the PCs stay in
step; to be exactly what an idle cabinet sends, the dropped player's
camera would run on the side (`--camera-test`'s), from its camera (0xC00
bytes) as its PC last sent it.

**An empty seat (2026-10-30).** A cabinet nobody has taken waits in
attract mode. From power-on (`--clock`, the link pokes, board 0's player
starting at 1200, board 1 left alone; both dumped): over frames 1800-2350
board 1's newest record never changed; its header changed in its three
counters (one up a frame) and, a few times, at +0x10 (2), +0x14 (4),
+0x15 (1) and +0x25 (1). So its blocks can be made (held, the counters
run on). But the waiting cabinet's board follows the others' game: its
RAM against a run where nobody plays parts at frame 1202, just after board
0's coin. So a board for a player taking that seat can't be made exactly
from nothing; to try: a waiting board from the start (after its start-up)
brought to the present (its counters and time moved on to what its made
blocks said), then let run, joining as a cabinet does (coin, start).

**Taking an empty seat works (2026-10-30).** `gamerun --wait-seat
B@FROM:UNTIL`: board B stopped at its first block after FROM's end (a
clean point); its network board fed its last block held, the header's
three counters one up a frame, until UNTIL starts; then the board brought
to the present (`FrameTiming::move_on`, the CPU's cycles moved on with the
time base held, the RAM its counters come from, 0x1000A4, 0x1000A8 and
0x140048, set to go on from the held blocks, each as far ahead of them as
it had been) and run on. From power-on (`--clock`, the link pokes, board
0's player in at 1200), board 1 stopped at 1100 and back at 3000 (1900
frames held), its player's coin at 3200, start 3300, select 3900/4250:
board 0 shows "HERE COMES A NEW PLAYER." (4400) and both players fight
the boss by 5200, no link error. So an empty seat needs nobody running
it: its blocks made, and for whoever takes it a waiting board from the
start (every cabinet boots together; kept by the host) brought to the
present.

**Taking a seat in the game (a dropped player's), from another board's
state (2026-10-30).** The two boards' RAM in the same fight differs in
~575,000 bytes, mostly what each draws (the 3D display lists at
0x54A000-0x5DB000, the 2D layers, render buffers), remade every frame.
`gamerun --clone-seat B@FRAME`: board 0's state at its clean point after
FRAME-1 (a slave's world is the master's a frame back: taking FRAME's gave
"Communication error!! ... (code: 0x... 1)"), loaded into board B at its
clean point after FRAME, B keeping its own network board, EEPROM, link
buffers (0x140000-0x143000) and counters, its time moved on the frame, and
told which cabinet it is: the local player's object (0x104024), its
number (0x10065B), the link role (0x10019E = 2, a slave), the player its
camera follows (camera +0x4A). On a live board 1 mid-fight (cloned at
4950): both boards on at full speed to 6890, no link error; board 1's
screen shows White as its own player, Spike as the other, its camera on
White, the picture at the end almost the same as without the clone (board
0's lines part from frame 4953: the clone isn't board 1 to the byte).
The cabinet's own TIME showed board 0's player's at first (64 where board
1 shows 77): the players' times are a shared table, 1/64ths, a halfword a
player at -7504(r13) (0x1062B0), and each cabinet shows its own through a
pointer to its entry, -8184(r13) (0x106008 = 0x1062AE + 2 x its player's
number), set with the player's object pointer at 0x11C3C. Set too, board
1 shows 77, its picture at 6000 as without the clone.

Not the same board to the byte (board 1's lines part a frame after the
clone, at 4951): the board a rejoining player takes has no "real" one to
match. What must hold is that it agrees with the others on the shared
game, and it does: its sent records paired with board 0's by logic count
(2191 pairs, `--link-dump` and the pairing above) differ only at the bytes
two real cabinets differ at (the buttons, the camera's, the on-screen
bits, the counters and constants), none other.

**So, with one board a PC, every seat can be had:** a dropped player's
cabinet made by every PC alike (its character standing idle); an empty
seat made, and taken with a waiting board from the start brought to the
present; a seat in the game taken with a playing board's state as that
cabinet (its own network board, EEPROM, link buffers and counters, and
which cabinet it is: 0x104024, 0x10065B, 0x106008, 0x10019E, camera
+0x4A), a frame behind the master's. All in gamerun (`--drop`,
`--wait-seat`, `--clone-seat`).

**But a sent block comes too late over the internet (2026-10-30).** The
link wants each cabinet's data from exactly one frame before ("Sync_sys_
broken" otherwise): a cabinet's block, written about 0.68 of a frame in,
goes out early in the next frame (it may be written as late as 0.97 of
the frame, measured 2026-10-28), so a PC needs every other cabinet's block
within about a frame (17.4 ms) of its PC making it. The stand-in proofs
ran every board in one process, where it always was. Over the internet
(round trips of 30-100 ms) it can't be, and an input delay doesn't help:
it delays buttons, not the link, which is the emulated hardware's own
timing. So with one board a PC each PC **makes** every other cabinet's
block, as it makes a dropped player's, and only the buttons go between
them (as Mode B now, the same input delay). In play everything in it is
known here: the buttons (sent ahead, the input delay), the player's
fields (board 0's copy of that player a frame back: all 3500 frames), the
counters, the leftovers, and the camera's heading and on-screen bits from
that player's camera run on the side (`--camera-test`'s; 2026-10-28 made a
remote's block that way byte for byte over 5000 frames). The blocks the
PCs send then only check the made ones (and put them right when they
weren't). Open: a cabinet outside the shared game (its attract, its
select, its continue) runs its own code, not made from the shared game;
whether a block sent late will do there (the others may need only its
counters) is to try.

**Made blocks exact in play (2026-10-30, gamerun `--drop B@F
--camera-test 0:CAM --camera-test-free`).** Board 0 hash for hash the
same as the two-board run, with board 1's PC gone and its blocks made from
its buttons alone: an idle player (1,272 frames), a moving one (1,272),
and both players mashing every button in a fight for 5,327 frames (364
presses), every made block byte for byte the real one's. What it took:
- Its buttons word (+0x04) is what 0x5094 makes of the I/O board each
  frame (held: `~(port 0x04 select 0 | 0x08 << 8 | 0x0C << 16 | 0x04
  select 1 << 24)`, the EEPROM's line idle; 0x100104 pressed, 0x100108
  released): from its raw inputs, which the PCs send ahead (the input
  delay), so every PC makes the same word for the same logic count.
- Its player's fields as board 0 has them when board 0 writes its own
  record of that logic count, at the same point of the code (a hook at
  0x6DA90, where a record is written); copied at a time instead, a flag
  set and cleared within a frame (0x81100000 at 0x20AC8) came out wrong.
- Its player's view bits (+0x10's low byte) from its side camera's test
  of the logic count before; the list's from two before, except a
  character gone since (board 0's entry all zero: 0 there, as the real).
- Its side camera run with its buttons (the camera reads them: shift), the
  slave's frame for a logic count being the master's + 1; and with
  device writes held during a side run (`Bus::hold_device_writes`): the
  camera's update can send a sound command, and the MIDI byte and its
  interrupt on board 0 parted the boards by a few cycles.
- The camera shakes decided by a cabinet's own player (0x345E4, from
  0x21C88: a character's animation command when the character is the
  local player or holds it, or in mode 3 for all; from 0x22750: kind 7
  for the player the camera follows) decided again for it (hooks at both)
  and board 0's own (written at 0x345EC) not copied into its camera.
Where it stops: board 0's TIME ran out at 10,124 (each cabinet has its
own), and the header's +0x06 (each cabinet's status: bit 2 its time over,
0x4B588, then its continue countdown -7523(r13), -8188(r13)'s flags) is
board 0's, copied. A cabinet's own flow (time over, continue, game over,
joining) is the next part: its own variables, run on the side as its
camera is, or that board run without pictures or sound while it's outside
the shared game.

**A cabinet's own flow run on the side (2026-10-31; the owner chose this
over running that board).** Its flow is the mode dispatcher 0x492AC,
called once a frame from the main loop (0x11A80; the in-game mode's
routine 0x4B460: time over, the continue countdown -7523(r13), the flags
-8188(r13), its header status 0x140106). Run on the side at board 0's call
(a hook), with that cabinet's own variables swapped in and kept after
(`kCabinetOwn`: the bytes of r13's areas 0x104000- and 0x106000- that
differ between two linked boards through a time over, a continue and a
game over, less the main loop's timings; its buttons' words 0x100100-
0x10011F, its toggles flipped once a frame; its header status
0x140104-0x140107, as its flow ORs bits into +0x06; and each character's
view of it, +0x34A0-0x34BF and the first word's low byte, which its view
tests write and its camera's update reads: found by bisecting the real
board's RAM into a side run). Its camera's update and view tests run with
the same own variables; board 0's own continue and name entry (0x7682C,
0x76F78, 0x76868, 0x76944, into its camera's +0xB04-) aren't copied into
it. Seeded from that board's own while it still runs (its flows since run
forward). Result (the mashing run from 10,100, board 1's PC gone at
10,110): board 0 the same as the two-board run, frame for frame, through
board 0's time over, its continue and its game over, 833 frames, every
made block exact, the side flow's own bytes the real ones'.

Where it stops, and why it can't be run on the side: **a cabinet misses
frames by its own drawing load.** In the shared game neither board missed
a frame (4,700-10,900); on a continue screen and after a game over they
do, by their own pictures: board 1 at 10,943, in its continue countdown
while board 0 still played (held at 99 seconds), its drawing phase
0x11DF4 (the game times it, -16244(r13)) taking 3.4 times its usual as
its picture changed to the continue view; the master then waits a frame
(board 0's logic count held at 10,944), so the shared game sees it. The
side flow itself costs 100-300 cycles; what overruns is that cabinet's own
drawing, most of a board's frame, known only by running it. After a game
over it doesn't matter (that board no longer takes part; every PC makes
the same held block for it, and it comes back by a join, `--clone-seat`);
during a continue countdown (about 11 seconds) it does.

**Which frames a cabinet misses, the rule (2026-10-31).** Not its picture
switching, as first thought: its banners. A banner (TIME OVER, the
continue's, ...) unpacks its tile graphics straight into tile RAM in one
go (0x8E2C, called from 0x8AE0: chunks of up to 128 tiles, 64 bytes each,
about 400,000 cycles a chunk; TIME OVER is 8 chunks, 3.03 million
cycles, more than a frame of 2,885,744). The game's frame starts when its
main loop wakes (about cycle 1.95 million of the emulated frame, when the
link's data comes: loop top 0x118AC, the link 0x6D758 writing its record
and copying its block to the network board, 0x6EE78, then 0x11DF4, 0xCB84,
0x36E94, then the wait 0x36F44); a normal frame's work ends about cycle
250,000 of the next (about 1.2 million cycles). A frame is lost when that
work runs past the next wake-up: TIME OVER's frame woke at 10,941
(1.96M), reached its wait at 10,943 (79k); 10,942 had no frame, no block.
The same in the emulated cycles on every device (a slower one takes
longer, never differently). A banner's unpacking is fixed by its data, but
the rest of 0x11DF4 is the cabinet's own drawing: board 0's and board 1's
differ 2-5% a frame (the game's own timer of it, -16244(r13)), and the
second banner's frame ended about 2% of a frame before its wake-up, so
it can't be worked out exactly here without that board's drawing code.
Not a fault of ours: our clock leaves out cache misses and the bus, so a
real board is slower and loses these frames at least as surely.

**How close it comes (measured 2026-10-31, board 1 over 1,860 frames:
the fight, its time over, continue, game over, ranking and attract, 14
frames with banners).** The drawing phase waits for the vblank (f_36E04:
the vblank counter -32712(r13), then the tile generator's buffers flipped,
0xF118000C), so a frame whose work before the vblank fits always ends
about 0.3 million cycles after it (58% of a frame before the next
wake-up); only a frame whose work runs past the vblank (a banner's
unpacking: up to 24 unpacks, 7.7 million cycles) ends anywhere. Every
frame's end was at least 28% of a frame (800,000 cycles) from a wake-up,
before or after: the 14 banner frames 28-34%, everything else 41% or
more. The earlier "2%" was a misreading (the unpacking's end, not the
frame's). Board 0's drawing as a stand-in for the remote's is 2-5% of
that phase off (25,000-55,000 cycles), so with the banners' unpacking
costs (fixed by their data) every lost frame here is predicted right with
room to spare; only a frame ending within a few percent of a wake-up
would need the remote's drawing timed exactly (a side run of 0x11DF4
needs the vblank wait inside it handled: not working yet) or a rollback.

**A slave makes the master's blocks too (2026-10-31).** The worry: the
master runs a frame ahead, so its newest record (logic L+1, the slave at L)
holds what a slave hasn't computed. Changing one field at a time in the
master's real blocks (with gamerun switches since removed, the link
buffers 0x140000-0x14FFFF left out of the hash): the
slave's game reads the master's record from two counts back (L-1), which
it has made itself by then; the newer ones only once, briefly (player 1's
+0x3330 for a frame). So a slave makes the master's block by rebuilding
its four records (slot L & 3, as 0x6EE78 puts them) from its own records
of the same counts, the newest a placeholder from its own newest: board
1's game identical to the two-board run with the master's PC gone, idle
(1,277 frames) and in the mashing fight (4,904), its link buffers only
differing. The buttons for the side runs are the remote's frame for the
same count: the local frame + 1 for a slave, - 1 for the master.

**The module (2026-10-31): `tools/remote_cabinet.hpp`,
`tools::remote::Cabinets`.** The experiments' pieces in one place, for
gamerun and the window: per other cabinet its side camera (update, view
tests, shakes decided for it, the game's other camera writes mirrored),
its side flow (the dispatcher with its own variables), and its blocks
(every record by logic count from this board's own, its own fields
added; the counters from this board's logic count and the cabinet's
offset), written into its network board at this board's meetings. A
side run now undoes RAM by the bus's journal (`Bus::journal`,
`undo_journal`: every work RAM write the slow way, the bytes before kept)
instead of copying 8 MB twice, and has its own cycle budget
(`Context::limit_aside`). Each character's first-word low byte is only
partly a cabinet's own: the view bits 0x08 and 0x10 (0x40 and the low
three bits are the shared game's). gamerun `--one-board B@FRAME
--one-board-camera FILE` (board B's main board gone from FRAME; its side
runs started ten frames before, its camera from a `--camera-record` of
it, its own variables from its own as its flows started): every test
exact, board for board against the two-board run:

| run | board leaving | frames | result |
|---|---|---|---|
| idle | 1 (slave) | 1,277 | board 0 identical, blocks identical |
| moving player | 1 | 1,273 | the same |
| mashing fight, a time over, continue, game over | 1 | 6,146 | the same |
| idle | 0 (master) | 1,377 | board 1's game identical |
| mashing fight | 0 | 6,130 | the same |

The mashing runs took 101-118 s for about 6,100 frames, one board and
the side runs (gamerun, software 2D): about real time (90 s once the
timing hooks used to measure the banners were taken out again; the same
6,146 hashes). The measuring tools of the sections above (the main loop's
stage times, the unpack costs, RAM dumps by frame) were scratch switches
and are not in gamerun.

**Past the first missed frames (2026-10-31, uncommitted when written).**
The same mashing run carried on past frame 10,846 (where the runs above
stopped) into the banners, both players' continues and board 0's game
over. What the real blocks showed:

- A board that misses a frame writes no block; its network board sends
  the other bank again, the block from two frames before (both banks a
  double buffer). Given which frames the remote cabinet misses
  (`--one-board-miss FRAME`, for now taken from the real run), skipping its
  block there is exact.
- The link (0x6D758) is a protocol of its own, each cabinet deciding from
  what it received: whether its count goes on (0x6DBE0: the others' counts
  too old: the master needs the slave's from the frame before no more than
  two behind its next, a slave the master's from the same frame no more than
  one; held back, the frame counter and the header's +0x48 go on, the count
  and the records stay), who is in the game (0x6DCB0 and 0x6EB30: the
  header's node mask +0x28; board 0 leaving the game at 11,163 set its own
  to 0, board 1's to 0x40000000), the record's stamps (0x6DA48: +0x04 the
  buttons, +0x10 the player's first word, +0xD8 the node, +0xD9 the count &
  3, +0xDA the nodes - 1, +0xDC the count), its frame counter (0x1000A4,
  bumped at the main loop's top). Rather than copying each rule, the
  module now runs the remote's link itself ("link run"): its link memory
  (0x140000-0x14FFFF: control, header, working record, the others'
  records, its block, what it received) and variables (0x1000A4-0x1000AB,
  -7544..-7531(r13)) in, its network board lent to the bus for the run
  (`Bus::borrow_netboard`: the link reads what that board received and
  writes its block there itself), its next record made from this board's
  into its working record, its own variables as its last link left them
  with its flows' changes since applied (a flow runs at this board's time,
  which for a slave is before its link of that count). A held-back frame
  ends at the hook on 0x36E94. The record word +0x100 is the cabinet's
  own flow's (0x4C21C) and link's.
- The link run writes the block late in the frame (2.8M cycles in), after
  this board's view tests of the count, which a cabinet a count ahead
  carries in its newest record; the newest record of a count this board
  hasn't reached is its working record then. The other cabinet reads a
  record two counts on, and every block carries the last four again, so
  each link run first brings its older records' camera fields up to date.
  A cabinet's view of its own player is run right after its camera's
  update (this board's own view tests run as late as 100,000 cycles into
  the next frame in heavy frames, after the block has gone).
- A third camera shake: a hit (0x26070, before 0x260CC; the kind the
  hitter's +7784, when the local player hits or is hit, or in mode 3 with
  a flag unless the one hit is down). Missing it put a new enemy off the
  master's screen in its record 200 frames later.
- `--one-board-camera`'s recording is now also a check: the first
  difference of the side camera from it, as each update starts.

Results, the side link in (board for board against the two-board run):
board 1 leaving: exact through 11,164 (6,364 frames after the hand-over),
through both of its given missed frames, board 0's time over, continue
and leaving the game. Board 0 (the master) leaving: exact through 10,943
(6,143 frames), every hold-back the same. The runs take 180 s (90 s
before the link runs: to be made cheaper).

Where it stops, and why:

1. **The cabinets apart.** From 11,163 board 0's player is out (game
   over) and board 1 plays on alone. Their worlds are no longer the same
   game, so board 1's records can't come from board 0's world, and board 0
   does read them: from 34 frames on, its copy of player 2 (0x1A6xxx)
   follows them, and it spreads into its globals. Board 1's world then has
   to come from board 1's own game running.
2. **This board missing a frame while the master is a count ahead.** At
   10,942 board 1 (here) is still unpacking its TIME OVER while the master
   links two counts ahead; its newest record needs the master's world step
   of a count board 1 hasn't run. Running the master's flow and its tasks
   (0x11DF4 up to its vblank wait, hooked at 0x36E04) on board 1's world
   is the way, but the tasks there run out of their cycle budget in the
   banner's unpacking (0x8F98).
3. Which frames a remote cabinet misses, still given, not predicted.

**A shadow board for those stretches: tried, not exact (2026-10-31).**
The idea: when side runs can't follow, run a whole board as the other
cabinet ("shadow"), copied from this board's state where both have
finished the same count (0x36E94: board 0 finishes count C about a frame
before board 1 does, both linking at about 1.95M cycles in the same
frame, board 1 a count behind), with the module's own variables, camera,
link memory and variables put in (gamerun `--one-board-shadow FRAME`:
the leaving board waits, taking its turns, then runs as the shadow).
The two boards' RAM at the same count differs in about 565 KB; most is
what each draws, but not all. With every byte that differed at the
hand-over taken from the leaving board (its own, as it was then), 29 KB
still differ from the real board 1 right after the copy: fields inside
the characters' and enemies' objects (0x1A0000-0x1C3FFF; player 1's
+0x2249 is 05 on board 1 now, 00 at the hand-over), 0x1F0000-, 0x200000-,
each cabinet's and changing in play. Side runs never needed them (the
blocks stayed exact without them), but a whole board's game reads them:
the shadow's records part from the real board's within three counts
(its enemies' entries). A board copied in mid-game can't be that
cabinet unless all of its own state has been kept, which means having
run its whole game all along.

**Which of those bytes matter: bisected (2026-10-31).** The real board 1's
RAM saved where it finished count 4818 (its 0x36E94), and the shadow
started as above with the real bytes put in over chosen ranges, then run
450 frames on, its blocks and board 0 compared with the two-board run.
All the real bytes but the live stack (0x73EFA0-0x73FFFF: the copied CPU's
return addresses): the shadow's blocks and board 0 exact through 6,554,
the end (the shadow's inputs for the copy's own frame set from its press
list too: its frame's input read comes before the copy point). None: off
at 6,003. Halving, a range left out or kept at a time: not needed are the
link memory, the r13 variables and camera, the 2D layers 0x180000-, the
objects' other bytes, 0x1D0000-0x20FFFF, 0x230000-0x73EFA0. Needed, and
enough together:

- two enemy view-area bytes (0x1B74A2-3, 0x1BF4A4: the characters'
  +0x34A0 area, which the module keeps; its copy there one step out of
  time at the copy point);
- about 350 bytes of a table at 0x217E00-0x22A800, entries 0x100 apart,
  written about 450 times a frame on board 1 by objects' own routines
  (0x62BA0, 0x63584, 0x639B8, 0x4F180, 0x4F42C, called through pointers).
  Side runs never run them, so the module doesn't keep it.

So a shadow started mid-game can be exact if the module keeps that table
for the other cabinet too, which means running those routines as it
(part of its frame's tasks), at a cost still to be measured.

**Tasks mode, and a shadow that is exact (2026-10-31).** The table is the
characters' pose buffers: 0x62AF4 steps a character's animation (from the
ROM's tables at 0xFFB00008) and 0x62BA0 works out its pose, from the
characters' updates (0x1E3D8, through 0x42240, 0x5154C, 0x51D18; 0x4F180
from 0x51820 and 0x5222C too); a character a cabinet's camera doesn't see
isn't posed the same, and enemies' view areas are set when they appear,
by code side runs never ran. The frame's order (board 0, measured): the
link about 1.95M cycles in, the dispatcher, the characters' updates and
animation (2.0-2.2M), the camera's update (2.3M), the drawing's vblank
wait (2.45M), the view tests in the next frame (about 80,000 cycles in),
0x36E94 (260,000). The part before the drawing is about 43% of a frame's
work. Tasks mode (`Cabinets::use_tasks`, gamerun `--one-board-tasks`):
each other cabinet's flow run with its frame's tasks (0x11DF4) up to the
drawing's vblank wait (hooked at 0x36E04), as it, its own variables,
camera and pose buffers (0x210000-0x22FFFF) kept from that; then what
makes its camera's view (0x32578, the drawing's). That replaces the camera,
shake, mirror and animation side runs (its own code does all of them); view
tests and link runs as before. Its blocks exact as before (board 0
identical over 3,390 frames); its side runs 2.8 ms a frame against 1.3 ms
(gamerun, this PC). Found on the way: inside a side run gamerun's hook
skipped the module, so a link run that held its frame back, and a tasks
run reaching the vblank wait, ran on to their cycle budget unseen (their
results were right, the time wasted); fixed.

From the module in tasks mode, with nothing of the real board's: a shadow
started at frame 6,000 gave board 1's blocks exact and board 0 identical
over the 550 frames tested (four pose bytes off at the copy, none that
mattered). One more of each cabinet's own: the main loop's count
(-32764(r13), 0x100004, one up every time round), which a link resync puts
in the header's +0x20 (after the game over, 12,848); now a link variable,
one up in each link run. Started at 10,900 (a calm point before the time
overs) and run on: board 0 identical to the two-board run for 10,664
frames, 4,700 to 15,364 (the reference's own end, where its other board
stopped at its block limit): both time overs (the shadow missed its frames
by itself), both continues, board 0 leaving the game, board 1 on alone,
both game overs, ranking, attract, the link's resync. A shadow can't
easily be started in the middle of the trouble: around 11,150 board 0
misses frames to its own banners, its work for a count ending after its
next wake-up, and the module's state for the count isn't there at the copy
point (the shadow waits and asks again each frame, never finding one).
Started before, it carries through.

Still to do: when to start a shadow and stop it again (the games together
in plain play: handed back to side runs, as at the first hand-over), the
master's shadow (a count ahead of this board), tasks mode in banner frames
(its side runs there ran to their cycle budget in the unpacking, 0x8EE0),
and what a shadow costs on a tablet.

**Handing back from a shadow: the slave's timing (2026-10-31).** Side runs
start from the other cabinet's own state after the count before the one
this board is about to run (its own variables, camera, poses; in tasks
mode the world they run on is this board's before its tasks of the
count). The tests above took the camera from a recording of an earlier
run. Taken instead from the leaving board itself where it finished a count
(its 0x36E94; gamerun now does that without `--one-board-camera`): a
master's is there in time (it finishes a count a frame before this board
starts the next), a slave's never is: when this board's dispatcher of
count L comes (1.98M cycles into frame F), the slave has finished only
L-2 (its 0x36E94 for L-1 is 0.25M into frame F+1). So side runs of a
slave can't be started from its live board at the right count, and a
shadow of a slave can't be handed back that way. Ways round: this board's
world kept from the frame before (page-tracked snapshots, as rollback
keeps), the slave's catch-up count run on that; or a shadow, once started,
left running. Also seen: tasks mode with the master leaving failed in
plain play (4,846) on its cycle budget in the tile unpacker (0x8EE8).

**Tasks mode with the master; handing back; the master's shadow (2026-10-31).**
The master's tasks unpacked from nonsense (0x7FFF tiles from 0x5655EC2C):
its map load (0x92EC, map 0xBB) reads banked CROM, and the bank switch
(the system board's CROM bank register) was a held device write, so the
side run read the wrong bank. The bus now lets the CROM bank through while
holding device writes and puts it back after (`Bus::hold_device_writes`).
With that, tasks mode with the master leaving is exact through 10,943
(where this board misses a frame with the master ahead), as the plain mode.
The record's player word takes only the view bits (0x08, 0x10) from the side
view test; its 0x40 is the shared game's (the side test runs before the
tasks that set it). Kept for each cabinet in tasks mode: its 2D area
(0x180000-0x19FFFF) besides its poses.

Handing back (module: `ask_hand_back`, `hand_back`; gamerun
`--one-board-hand-back FRAME`, and `--one-board-auto`'s rules): at this
board's next dispatcher (count L) the count the shadow stops after is set
(L-1 for a slave, L+1 for the master) and for a slave this board's world
kept (8 MB, once); the shadow stops at its 0x36E94 for that count; the
module takes its own variables, camera, own areas, link memory and
variables there; its first link run takes its working record as left; a
slave's next count is run on the kept world, with view tests of the
characters this board's took. Tried: a shadow of the master from 6,000,
handed back at 6,303: the hand-back went, but the shadow had parted at
6,002. A master's shadow can't be made from this board: the master runs a
count ahead (when this board finishes count C, the master has finished
C+1), so this board's world is always a count behind what it needs. A
slave's shadow works (above); the slave's first side runs, without a
camera recording, need the same catch-up as a hand-back (its state after a
count comes a frame after this board needs it).

**Every hand-over exact, both ways; the rules (2026-10-31, uncommitted when
written).** The master's shadow is made from a side run after all: this
board, at its dispatcher of count L, runs the master's count L as it (flow
and tasks, its link memory and variables swapped in) and on through its
drawing to the main loop's 0x36F24, the vblank wait's loop (0x36E08) and
the OS's transfer wait (0x4DD8) passed at once; that RAM and CPU (its MSR
as a board's is there) go to the leaving board, which goes on at the idle
wait 0x36F44 with the flag read as 0 and a decrementer interrupt pending
(its wake-up had come at its link time). Its players 3/4 objects
(0x1A8000-0x1AFFFF, which its link's entries read) are its own too. The
slave's hand-back glitch (four frames, a player's view bits) was the
catch-up's view tests called from the dispatcher with its registers: the
view test reads more than the view matrix from its caller's (the draw
loop's) registers. Each view test's registers are now kept as this board
calls it, and the catch-up's run with them. And the first link run after
a hand-back kept the shadow's working record but also skipped putting the
player's first word (as this board had it at that count) into the
player's object, so the link stamped this board's current one: now put in
as in every other link run.

With those, a cabinet's main board itself is handed over the way a shadow
is (`Cabinets::running`, then `ask_hand_back`): gamerun `--one-board B@F`
without `--one-board-camera` does that, so no camera recording is needed
any more, for a slave either (its next count caught up on this board's
world kept, as after a shadow). That is how network play will start side
runs: from the leaving PC's own state.

`--one-board-auto`'s rules, fixed: a shadow's state wasn't asked again
while one was waiting for the leaving board (each frame's ask had replaced
the one about to be taken, so the shadow started only when the trouble
ended), and the first link mask seen isn't a change.

The fast test (a script over two saved two-board states of the mashing
run, `build/onepc/mash-5990.state` and `mash-10890.state`, twelve runs in
parallel with `--no-2d --no-sound`, about a minute), each compared frame by
frame with the two-board run's RAM hashes for as long as both boards ran:

| run | from | board that stays | frames, all identical |
|---|---|---|---|
| side runs (camera recording) | 6,000 | master | 538 |
| side runs | 6,000 | slave | 539 |
| side runs, no recording | 6,000 | master | 538 |
| shadow from 6,100 | 6,000 | master / slave | 534 / 483 |
| shadow 6,100, handed back 6,250 | 6,000 | master / slave | 538 / 539 |
| shadow from 10,910 (time overs) | 10,900 | master | 2,100 |
| the rules | 6,000 | master / slave | 2,151 / 2,148 |
| the rules | 10,900 | master / slave | 2,102 / 2,054 |

From 6,000 the rules never wanted a shadow (plain play); from 10,900 one
starts at once (5 s or less left) and carries through both time overs,
the continues, game over, the ranking and attract. Not yet tried: the
rules handing a shadow back in the middle of a game after trouble (the
hand-back itself is exact, above); banner frames in tasks mode; the
players 3/4 objects as a cabinet's own only while those seats are empty.

**The test in the repo; the rules mid-game; banners; four cabinets
(2026-11-01, uncommitted when written).** `tools/onepc-tests.ps1` runs the
table's runs and more (fourteen, in parallel, about 80 s; exit code 1 if
any differs); `-Prepare` makes the reference and the two states from
`build/onepc/fight-4700.state` with the presses in
`tools/onepc-mash-presses.txt` (made again, they came out the same: both
states byte for byte, all 21,361 hashes). New in it: the leaving cabinet's
coin at 6,100 in the middle of the fight, both ways: a shadow from 6,041
(the 60 frames before a press), handed back by the rules at 6,405, every
frame the same as its own two-board run (1,075 / 1,074).

Banners: side runs can't follow them. A side run of the other cabinet's
tasks now includes its 2D task (its own 2D area kept; every run above the
same with it), and that shows them: its work, usually about 0.3M cycles,
was 3.5M, 3.8M and 5.6M in the TIME OVER and continue frames. Whether such
a frame is lost depends on the cabinet's drawing (not run on the side) and
on its own player's banner (each cabinet shows its own), so only a shadow
started before covers it: the rules (5 s or less). A side run whose tasks
take over 1M cycles is counted, and gamerun reports it ("heavy frames on
side runs"): a frame the other may have lost with no shadow running. Also
fixed there: the OS's wait for a transfer (0x4DD8) in a side run's tasks
spun until its budget ran out (device writes held, the transfer never
ends); passed at once now, as in the master's capture.

Players 3 and 4's objects (0x1A8000-0x1AFFFF) are a cabinet's own only
while their seat is empty in the link's players (`region_own`). gamerun's
`--one-board` takes more than two boards (the master stays unless it is
the one that goes). Tried on four players in one game
(`build/linkstudy/four2/four-8000.state`, any of seats 2-4 leaving at
8,100): the made blocks fail the link's own check within four counts. The
side link run sets error bit 1 (0x106288, -7544(r13)) and ends in the game's
"link broken ... call staff" halt (0x74350). The check (0x74364) compares,
for each of the 12 characters, the entry's +8 in this cabinet's record with
every other cabinet's, wherever either is marked. Not from the players 3/4
change (the same with those objects always own).

Found and fixed (2026-11-01), two faults, both invisible with two
cabinets:
- The made record kept its +0x34 and +0x40 from the cabinet's previous
  block, as "the empty slots' leftovers". Those are players 3 and 4's
  entries' +8 (a coordinate). Each cabinet's own while the seat is empty
  (0x74808 writes them from its unused players' objects), the shared
  game's once a player is in it. Now kept only while the seat is empty.
  (Found by evaluating the check again at the end of each side link run:
  characters 2 and 3 disagreed, one old value in every count.)
- A main board handed over in the same frame as its own link (its 0x36E94
  for the count before that frame's end) was linked again by the module in
  that frame: the hand-over passed `frames() - 1` as its last frame. The
  extra link is an extra write to 0xE0, so the network board's bank swap
  and the ring's forwarding moved one exchange on, and the next cabinet
  round the ring received the master's block one exchange early (seen as
  its header's counters, +0x03 and +0x5B, one ahead). Seat 4, handed over
  in the next frame, didn't show it. gamerun now passes the frame of the
  board's own last link (its record write, 0x6DA90).
Ruled out on the way: the time the made block is written (1.5M to 2.8M
cycles into the frame, the same every time; the real slaves link at
1.96-1.98M); the working record's address (0x140200 is right: 0x6DA74
sets r31 = 0x140100 and 0x6EE80 copies 0x140200 into the block's slot,
whole).

Four players in one game, seat 2, 3 or 4 made by the master from 8,100,
in tasks mode, and seat 4 by the rules: board 0 the same as the
four-board run for all 1,899 frames compared (to the reference's own end,
where its first board stopped at its block limit). In the test script.
(Run again 2026-11-01: 1,849 frames, 8,001-9,849, where all four of the
reference's boards stop.)

## One board a PC over the network (2026-11-01, uncommitted when written)

gamerun `--net-one-board FRAME` (with `--net-host` / `--net-join`, on every
machine): the session runs as Mode B up to the end of FRAME, every board
on every machine; then each machine hands every other board over to its
own board's `tools::remote::Cabinets` (tasks mode) and runs only its own.
The remote cabinets' network boards stay on the ring here, fed by the
module; their buttons come from the input table, which the session fills
with the other players' inputs as Mode B does (the input delay brings them
before this board's frame needs them; the module waits if one isn't in).
Mode B stays the default: without the switch nothing changes.

**Why nothing is sent at the hand-over.** The brief was to send what the
module takes from a leaving board (own variables, camera, own areas, link
memory and variables, working record) over the network. But the module
also needs that board's network board in step with this machine's, which
only running its main board up to the hand-over gives (or its writes to
the network board, which the link needs within a frame: the reason the
blocks are made here at all, "But a sent block comes too late"). With the
Mode B frames before the hand-over each machine has every leaving board
itself, exactly, and takes all of it there, as `--one-board` does in one
process: so no transfer, and no stall. Sending it is still needed for a
seat taken later (a player joining a one-board game in progress); not
done yet.

What changed for it:
- `--load-state FILE` in network play: every machine starts from its own
  copy of the same linked state (its hash mixed into the build id, so
  machines with different states don't join each other).
- The module's buttons for a remote seat: from the input table (network
  play), else from `--press` as before. The table keeps 64 frames back.
- `--one-board` repeated hands several boards over at once (network play:
  every seat but this machine's), the one that stays making them all; each
  one's offset from its role (the master a count ahead of the slaves: +1,
  -1 or 0, slave from slave). Camera recordings, given missed frames,
  shadows and the rules stay one board only.
- A handed-over board whose shadow can never be wanted (no rules, no
  `--one-board-shadow`) leaves the meetings instead of passing turns
  (`Turns::finish`): the board that stays meets no one.
- The camera write watch only outside tasks mode (its callback returned at
  once in tasks mode, and the watch sends every work RAM write the slow
  way).
- A state request (a player joining in progress) after the hand-over is
  refused with a message: the other boards no longer run here.
- Reports: each board's thread CPU time and the process's; the module's
  time with its set-ups and its network boards'; `--no-frame-hashes` for
  timing runs without the comparisons' 8 MB hash a frame.

**Proved** (`tools/onepc-net-tests.ps1`): processes on this PC over
localhost, input delay 2, each process's own board's RAM hash every frame
against `gamerun --boards N --parallel --input-delay 2` with the same
presses (`--one-board 1@99999999`: hooks only, the hashes printed), for as
long as all of the reference's boards ran:

| run | from | hand-over | process (board) | frames, all identical |
|---|---|---|---|---|
| two seats, both mashing | mash-5990.state | 6,000 | host (0) / joiner (1) | 2,149 / 2,148 |
| four seats, no presses | four-8000.state | 8,100 | each of the four | 1,093-1,094 |

Hashes at the last compared frames, the same in the processes and the
reference: two seats, board 0 at 8,139 `1311e7868460da7b`, board 1 at
8,138 `f3e3b11d7cf5e099`; four seats at 9,093, boards 0-3 `0408e7edd12704d4`,
`0aa89b99e78f98d3`, `c67f84d9bc3c57ff`, `bdae448a28d0f641`. No network
hash check differed. In one process first, `--parallel` (network play's)
like the turns of `tools/onepc-tests.ps1`: master or slave staying, 1,075 /
1,074 frames; four boards with three going, the master staying (1,098) and
a slave staying, making the master and the other slaves (1,099 and 1,101):
the first runs of a slave making another slave (offset 0), all exact.

**What it costs (measured 2026-11-01, i7-8700K, quiet, no 2D or sound on
any board).** Thread CPU times from `GetThreadTimes` were wrong here:
Windows charges whole clock ticks (15.6 ms) to whichever thread runs at
each, so linked boards that wait every few hundred microseconds came out
far too low (under 1 ms a frame a board). gamerun now counts cycles
(`QueryThreadCycleTime`, its rate measured against the performance counter;
`m3::thread_cpu_seconds`, within about 10%). Those show that linked boards
run `--parallel` keep their threads busy while they wait at each meeting
(the waits spin), so a parallel run's CPU time isn't its work. Each board
alone on one thread is: Mode B in turns mode (the boards one at a time on
one core) against one board making the others (alone, no meetings),
one process, wall time:

| seats | frames | Mode B, every board | one board, the others made | a remote cabinet |
|---|---|---|---|---|
| 2 | 2,154 | 46.5 s (21.6 ms a frame) | 27.9 s (13.0 ms) | run 9.5 ms, made 3.7 ms |
| 4 | 1,100 | 48.0 s (43.7 ms a frame) | 25.2 s (22.9 ms) | run 10.9 ms, made 4.3 ms |

(A board's own frame here, the idle loop included, is about 9.5 ms; real
time is 17.4 ms.) The module's own timers for the two seats: 5.7 s in its
side runs, 8.0 s with their set-ups (the cabinet's camera, own variables,
288 KB of own areas and 64 KB of link memory copied in and out, RAM put
back from the byte journal), 0.65 s its network board. So making a cabinet
costs about 40% of running it; most of the rest is the board's own. The
two processes over localhost, as the table's two seats: Mode B 45.2-45.6 s
CPU a process (two threads, busy waiting included), 25.5 s wall; one board
31.7-32.4 s CPU on one thread, 29.7 s wall (both faster than the 37.5 s of
real time).

Where the module's time goes (two seats, 527 frames from 6,000): 95% of
its side runs' time is the tasks run (the other cabinet's flow and its
frame's tasks up to its drawing, about 2.6 ms a frame); its view tests and
link runs are small (0.08 s together). They write about 270 KB of RAM a
frame, put back after (17% of it the cabinet's own areas swapped in, the
rest the game code's own writes), each byte the slow way into the bus's
journal. Tried: a journal of whole pages instead (each page kept once, at
its first write): 4 KB pages copied 645 MB against 141 MB of bytes and were
slower, 256-byte pieces the same as the bytes. So the journal isn't the
cost; the cabinet's own game work is, about what its own board's frame
does before its drawing. The bigger part of a frame here is the board's own
(about 9.5 ms, mostly its idle loop spinning until the next frame), which an
idle-wait skip would cut for Mode B and one board alike.

**Without shadows it doesn't last a game.** From mash-10890.state, board 1
handed over at 10,900, side runs only: board 0 the same for 53 frames, then
apart at 10,944, the TIME OVER (the side run out of budget in the banner's
unpacking, 0x8704). So network play needs the shadows and the rules too.

**Shadows and the rules over the network (2026-11-01, uncommitted when
written).** A shadow needs nothing from the network: each machine runs the
other cabinet's board again itself, from its own board's state and its
module's own data, as in one process; its inputs come from the input table
(the first frame's too). Only the rules' look ahead changed: they started a
shadow when the other cabinet's coin or start came within 60 frames (from
the `--press` list), and over the network only the input delay's frames are
known. `--one-board-lookahead N` limits it in one process: with 2, the
mid-fight coins (`slave-midgame`, `master-midgame` above) still exact, 1,075
and 1,074 frames, the shadows started at 6,099-6,100 for the coin at 6,100
and handed back at 6,406. So the 60 frames were never needed. Over the
network the rules read the other seat's inputs from the table, as far as
they are in (`--one-board-auto` with `--net-one-board`, two seats). A shadow
no longer reports its hash to the session (it is exact in what it sends,
not in all of its RAM: those checks differed every time).

Proved, two processes over localhost, input delay 2, each machine's own
board against `--boards 2 --parallel --input-delay 2` (`tools/onepc-net-tests.ps1`
runs them all):

| run | from | what happens | board 0 / board 1, frames identical |
|---|---|---|---|
| apart | mash-10890, handed over 10,900 | shadows at once (5 s or less left), both time overs, continues, board 0's game over, the ranking | 2,067 / 2,057 |
| coin1 | mash-5990, 6,000 | the slave's coin at 6,100: a shadow from 6,098, back at 6,407 | 1,075 / 1,074 |
| coin0 | mash-5990, 6,000 | the master's coin at 6,100: its shadow from 6,101, back at 6,404 | 1,075 / 1,074 |

(In apart the joiner's shadow of the master stopped at its own block limit at
12,946, its board on alone from there: compared to 12,944, as
`tools/onepc-tests.ps1` does.) No network hash check differed. The script's
run (two, four, apart, coin1, coin0) gave the same, apart 2,083 / 2,054 frames
and the coins 1,074 / 1,074, after one fix: a machine's own board stopping
now stops its shadows too (it closes its input table). The host's own board
had stopped at its block limit while its shadow of the joiner's board waited
for inputs the joiner, gone already, would never send: the process hung.

**One board a PC in the window (2026-11-01, uncommitted when written).**
The hand-over, the shadows and the rules moved out of gamerun into
`tools/one_board.hpp` (`tools::one_board::Game`, a `Board` for each board:
its context, bus and frame timing, which the program keeps running), used by
gamerun and the window alike. gamerun gives the same as before: the 18
`tools/onepc-tests.ps1` runs and the network runs, frame for frame.

The window can't start from a state in the middle of a fight: a network game
starts at power-on. So the window hands the other cabinet over 10 frames in
but holds it whole (`hand_over(..., held)`, gamerun's `--one-board-held`):
a shadow from the start, until the rules find the game calm (both players in
it, more than 15 s each, 300 frames), and from then on side runs, a shadow
again where trouble comes. Proved first in gamerun over localhost
(`tools/onepc-net-tests.ps1`'s poweron: player 1 in a game alone at 1,300,
player 2 joining it at 2,700, handed back at ~4,620): 7,374 of 7,374 frames
the same on both machines. It found one fault: the module's "stop after" of
0 (none asked yet) matched the logic count, still 0 through the boot, and
handed the board back at once; 0 is now never a stop.

`spikeout --net-one-board` (two players; off by default, the command line
only while it's tested, as `--smooth`): each board registers its part as it
starts, the last sets them up; the other board's thread waits as a shadow
would. Nothing sent differs, so the others needn't do the same. From the
hand-over a state asked for (a player joining in progress, a machine out of
step) is refused, and F9 saves nothing: the other board doesn't run whole
here. The other cabinet's RAM hash isn't reported. Tests:
`SPIKEOUT_TEST_PRESS=NAME@FRAME[:N],...` holds this player's buttons as
gamerun's `--press`; `tools/onepc-window-test.ps1 [-OneBoard joiner|host]`
runs two windows on this machine, one hosting, one joining, through their
menus, one of them on one board, and the session's hash checks (every 120
frames) compare the one-board window's own board with the other window's
copy of it:

| one board | handed back to side runs | hash checks differing, to frame 7,000 |
|---|---|---|
| the joiner | 4,624 | none |
| the host | 4,621 | none |

(Both players in the game at frame 7,000, by the windows' screenshots.)

Its speed (SPIKEOUT_NET_DEBUG=1, the test's two windows on the i7-8700K):
two plain windows held 17.4 ms a frame to the end (17.4-18.2); with the
joiner on one board, the same to ~5,700, then 20.6-21.0 ms in both windows
(~48 fps) to the end. The board that stays runs its own frame and the other
cabinet's side runs one after the other on its thread (~18.5 ms there in
the fight's heavier scenes, against 17.4), where every board runs on a core
of its own; the other window waits for its inputs. So on a PC with cores to
spare one board is slower than every board, for all it costs less in all
(13.0 ms against 21.6 ms a frame, above): it is for a machine that can't run
every board at full speed. (Each player's TIME is their own: the two
windows show different ones.)

**Auto: one board only where every board can't keep up (2026-11-01,
uncommitted when written).** What holding costs a PC that never needs it
(gamerun, two boards from power-on, 4,000 frames): 19.0 s plain, 35.2 s
held (each board's 8 MB RAM kept at every logic count: 22.5 s without it).
So a held board keeps its RAM and its seeds (`Board::keeping`) only from 10
frames before the rules ask for it back: 22.4 s, the rest the module's own
bookkeeping (~0.85 ms a board a frame). Better: none of it until wanted.
The module is set up where the boards meet (`Turns`' `between`, every board
stopped there; gamerun `--one-board-late`: from frame 3,500 of the power-on
game, 7,376 of 7,376 frames the same while both ran), the other board held
whole until the game is calm.

The window's Auto (`--net-auto-board`): this player's board's frames timed
(its own work and its meetings, not the waits for inputs or the pacing), 300
at a time from frame 600; over 97% of a frame (16.86 ms), one board from the
next meeting. Then, once the other cabinet is on side runs, timed again: kept
only if 5% faster than every board was, else the other run whole again for
the rest of the game (`Game::keep_whole`: a shadow never handed back), and
once its shadow runs the module goes (`Game::tear_down`: the game's own
hooks back; its hash and state still kept to itself). Seen in
`tools/onepc-window-test.ps1 -OneBoard auto` (the joiner told it's slow,
`SPIKEOUT_TEST_AUTO_MS`): one board at 899, handed back at 4,624, then 13.1
ms against every board's 8.7: every board again from 4,924, the module gone,
18.3-18.7 ms in the fight's heavy scenes (17.4-18.2 plain; 19-19.6 with
the module kept); no hash check differed. Two games on one PC are slow
enough there that the host's own Auto switched too (17.2-17.9 ms).

**Not yet: a slave's shadow in the power-on game.** In the power-on game
(gamerun, both boards in one process, the master staying), a shadow of the
slave never started: "no shadow state for count N, again" every count (each
a state taken: 27 ms frames). The side runs stay exact (6,043 frames the
same), but where the master has finished count C (its 0x36E94, where the
state is taken), the module has the slave's link only of C-1 and its own
variables only after C-1 (`Cabinets::shadow_state` wants both after C; in
the fight tests, from the same point, it has them, and a count of own
variables more). A coin at 4,700 the same: not the heavy frame at 4,920
(first thought), nor the hold (an immediate hand-over at 4,620 the same),
nor the counts' relation at the frames' ends (the slave a count behind the
master in both games), nor the hand-back's catch-up (the same in both).

Where each board links and finishes a count (`ONEBOARD_TRACE=FROM:TO`, the
line in its frame): in the fight both finish a count at line ~40 (the
master's work spilling into the next frame) and link at ~290; in the
power-on game the master finishes at ~390, in the frame it linked, the
slave at ~40 two frames on. The shadow's rule (the master's state a frame
on is the slave after C) holds in both; but there the shadow starts at
line ~390, after the frame's meetings, and the check was at the frame's
top, before the slave's link (~287) and flow. Fixed:
- the leaving board takes the shadow's frame's meetings up to its start,
  and checks then (`shadow_wait`; in the fight the start comes before the
  first meeting: as before);
- the module makes the slave's link near its frame's end (write_at, line
  ~412): asked for one at the meeting before the shadow's start instead
  (`Cabinets::link_early`, a request kept to its own frame);
- 0x1040C4-0x1040CF are twelve countdowns the vblank's interrupt steps down
  (0x496C), which side runs never take: 0x1040C7, a cabinet's own, stayed at
  10 in the module's copy; now stepped each frame (`Cabinets::end_frame`).
With them a coin at 4,700 (a shadow 21 frames after the hand-back) is exact,
7,376 of 7,376 frames (the shadow, and its hand-back at 5,005), and the
test scripts the same as before (onepc-tests 18/18, the network runs 6/6).

Still not: a coin at 6,100 (its shadow 1,420 frames after the hand-back)
differs 4 frames after the shadow starts: the slave's record's camera
heading (+0x0D) first. (Where master and slave differ, 100 counts of that
fight paired by count: their variables, link memory, drawing, players 3
and 4, the camera and around it; the bytes the module keeps cover the
variables, the camera and the areas.) The master finishes count C at line
~391 of frame F, the slave at ~38 of F+2, 1.17 frames on (its own camera's
view drawn: its work longer, over the next vblank), so the shadow, the
master's state a frame on, starts ~70 lines before the real slave finishes.
Tested with the real slave's whole RAM where it finished C (dumped in the
whole-board game, given to the shadow as it starts): differs at 6,045; the
same placed where the slave finished (71 lines on): 6,044. So not its RAM,
nor only where it starts: its devices and CPU too (its Real3D and DMA
timings, its decrementer: the master's, in a state taken from the master).
A slave's shadow made from the master's state is exact only where the
slave's work fits the master's frame (the fight tests, the coin at 4,700),
not in general.

**Shadows from the other machine's real board (2026-11-01, uncommitted
when written).** In network play a shadow is no longer made from this
board's state: the rules, wanting one, ask the other cabinet's machine
(`net::Session::want_board`: a reliable message, as a joiner's state comes)
for its own board's state at the end of a frame 30 ahead
(`one_board::Game::kAskAhead`); that machine takes it there, as a save
state is taken (`tools::board_state`, no sound board), with the packets its
network board had taken in and sent (`LinkRing::taken`, `sent`), and sends
it compressed (`Session::send_board`; ~5.3 MB packed in the fight). Here
the leaving board's thread waits for it at the top of that frame (the
staying board at its first meeting meanwhile: 0.5-0.7 s on this machine,
a pause), loads it whole and runs on as the shadow. Exact by construction:
the module's guesses at the other cabinet go no further than the blocks it
makes. gamerun `--one-board-local-shadows` kept the old way (removed 2026-11-09:
network play in gamerun is the window's one board only, tools/net_frame.hpp; one
process has no other machine: unchanged there).

Getting it exact (the tools: `GAMERUN_PARTS_FRAMES=FROM:TO`, each part of a
board's state hashed every frame (CPU, frame timing, network board, bus,
RAM); `GAMERUN_MEET_FRAMES=B:FROM:TO`, its network board at each meeting;
`ONEBOARD_SENDS=B:FROM:TO`, its packets taken in and sent): the state is of
the end of frame Y, the frame count then Y, so it goes on from the top of
frame Y here; first it went on from Y+1, a frame behind the staying board
(its packets a frame ahead of it), and it differed within two frames. With
that right, both machines' counts of the board's packets are the same where
it is taken, and the shadow is the real board, every part, frame after
frame. (`LinkRing::rewind` and `unsend` put the ring right were they to
differ: not seen since.)

Proved, `tools/onepc-net-tests.ps1` (two processes, every frame of each
machine's own board against the whole-board run): the eight runs the same,
among them late1 and late0, the coin at 6,100 1,480 frames after the
hand-back that no shadow could follow before (a shadow of the slave, and
of the master), 7,374 of 7,374 frames on both machines; apart, coin1 and
coin0 with shadows from the real boards too. And two windows
(`tools/onepc-window-test.ps1 -OneBoard joiner`, the host's coin at
6,100): the joiner's shadow of the host's board from the host's window
(5,256 KB, 555 ms), handed back at 6,430; no hash check differed to frame
7,000.

A shadow wanted after the trouble has started is proved by these runs: the
coins at 6,100 are seen at 6,097-6,101 (the input delay's frames ahead)
and their shadows start at 6,127-6,131, the side runs following the
cabinets 27-31 frames into it; apart's shadow is wanted at 10,902 with the
time already at 0 and starts at 10,932. All exact.

**Three and four players (2026-11-01, uncommitted when written).** With
shadows from the real boards the rules follow each other cabinet
(`Game::rules_each`; the old rules, one other cabinet, kept for this
board's own shadows): a shadow of each asked of its machine, its own calm
frames and hand-back. Trouble and calm made for more than two: a cabinet
run whole here (held or shadowed) out of the game's mode, a player
joining, is trouble for all and keeps every one from calm; any cabinet's
coin or start too (a join changes every cabinet's game). A machine asked
by several at once sends them one state. And with these shadows no board
keeps its RAM at each count (`keep_ram`: the local shadows' only). Found
on the way:
- three players: the third cabinet's records differed as soon as it was
  on side runs (in one process too, not the network): player 4's slot,
  empty, carries each cabinet's own leftovers in its entry's second word as
  in its third (0x74808 writes it from the unused players' objects); the
  module now takes both (+0x30 and +0x34 for player 3, +0x3C and +0x40 for
  player 4) from the cabinet's own while the seat is empty. In one process,
  board 2 of three handed over alone: 7,444 of 7,444 frames; boards 1 and
  2: to 7,385, where the reference's others stopped.
- a leaving board's thread waits through the meetings as long as it isn't
  alone: with four, three of them went on meeting each other after the
  staying board had stopped (`Turns::finished`: they stop with it).

Proved (`tools/onepc-net-tests.ps1`, now ten runs): fourauto, four
processes from four-8000.state, each other cabinet held until calm, seat
3's coin at 8,600 (every other machine a shadow of it from its real board,
one state sent to three; every machine shadowing all the others then, any
coin being everyone's trouble): 1,718 of 1,718 frames on each of the
four; three, three processes from power-on, the third player joining at
4,600 (everyone held until all three are in and calm, ~6,620).

The window's default is Auto again (`--net-every-board` for every board,
`--net-one-board` from the start).

**gamerun and the window in one game (2026-11-01).** A gamerun host with a
window joining differed on the host's board by frame 120, every board run
in both. gamerun sends no settings EEPROM (unless `--eeprom`); for a seat
with none the window wrote zeros, gamerun kept the chip blank (all ones, as
a fresh board has it, and as the window's own first run has it). The window
now keeps it blank too (two windows always send theirs: unchanged). Then
the two agreed, but the cabinets didn't link: both network boards held in
reset, the game's network check cancelled on both machines alike. Not the
settings' values (the window's were the game's defaults: export, a coin a
credit, Normal): in gamerun alone, two linked boards from power-on, a blank
chip on the master with the slave's set up never linked; both blank, both
set up, or a blank slave did (7,356-7,370 packets each way by frame
~4,000). Why the slave's check gives up then isn't known (the blank master
writing its defaults first, at a guess). A window never sends a blank chip
(its game writes its defaults as it first starts), so only a gamerun host
meets it. `tools::seat_eeprom`: a host with none doesn't set the country,
and its own cabinet starts as the first other player's (every cabinet
blank, or every one set up: as before; each player's coins, free play and
difficulty still their own, the country the host's). Then a gamerun host
with a window joining linked (master and slave, 13,778 packets each way)
and no hash check differed to frame 7,000.

Still to do: shadows with more than two seats (the rules follow one other
cabinet); a seat taken in a one-board game (the state for it sent); the
menu setting and an automatic choice (one board when this PC can't keep
up); the module cheaper; rollback (step 2).

**Leaving, and joining in progress, with one board a PC (2026-11-02,
uncommitted when written).** A player joining a game in progress gets
every board's state from the host. A host running one board doesn't have
the others whole, and a board on side runs has nothing more than the
packets it sends. So, two pieces:
- Leaving hands over the board. A machine leaving tells every other of a
  frame half a second ahead (`Session::announce_parting`, kParting, the
  reliable channel). At that frame's end it sends its board's state to
  each (as a shadow's, `send_board`), waits until they all have it
  (`Session::sending`) and says goodbye. Each other machine loads it into
  that board at that frame, as any shadow from a real board, and runs it
  whole from then on (`Game::parting`: the seat departed, never handed
  back to side runs; its inputs none once the authority makes it idle, as
  any dropped seat's). A seat already whole there goes on as it is.
- A state asked for (a player joining). If every other board runs whole
  here, it's saved as usual. Otherwise each board on side runs is asked of
  its machine as for trouble (`Game::want_whole`: trouble for the rules
  until the state is saved, and 10 frames on); once every board runs whole,
  the state is saved and sent; then the rules hand them back as they
  become calm.

A player who goes without a parting (a crash, the network lost) takes
the only whole copy of a board on side runs with them. Hence backups,
below; without one (none had yet), their character stands idle as in
Mode B, but nobody can join in progress any more (`Game::seat_gone`; the
host says so and sends nothing). A board already whole somewhere (a
shadow at that moment) is kept on as it is.

**A player who drops, one board a PC (2026-11-02, uncommitted when
written).** `tools/board_backup.hpp`. Every 120 frames (about 2 s) each
machine takes its own board by pages (`m3::Snapshots`, the rollback
code's: well under a millisecond, where a whole save is 30 ms) and sends
every other machine the pages written since its last backup (`kBackup`,
the reliable channel), or the whole board to one that has none of it
(`kWantBackup` asks for it: a player joined, or changes from one it
lacks). Measured over the three-player game: the changes 96 KB a backup
at the median, 860 KB at the 90th percentile, 3.6 MB at the most (a scene
loading its textures); the whole board 5.3 MB packed. Each machine keeps,
for every other board (`backup::Keeper`, in `tools::NetPlay`): its last
backup, the packets sent to it since (`LinkRing::on_departure`, by their
number on its link: the next it takes is the one its backup's count
names) and its player's inputs since.

Its player gone (the session's idle), each machine runs that board on
from its backup (`backup::Replay`): a board of its own on its own thread
(the bus, the network board with a link that hands it the logged packets
at their times, the game's code and hooks), each frame once this
machine's game has run it (all its packets in the log by then; they come
a slice of lines ahead), its inputs as they were (the player's, then
none from the idle frame, as everyone's). It runs to a frame as far
ahead as it is behind (at least 120); there it goes in as a shadow from
a real board would (`load_remote_shadow`), whole from then on, never
handed back. The game waits there if it hasn't come (it hasn't yet: a
board alone runs several times faster than the game). Then a player can
join in progress as after a parting.

Found on the way: a context ran only the last of several snapshots asked
for in one frame (`Context::request_snapshot`); they now run each in turn
(the backups at every 120th frame met gamerun's whole-state hashes at
every 100th). And the session's callbacks run under its lock: a backup
that couldn't be applied asked for the whole from inside one, which hung
that machine (now asked from the game's thread). A board asked of a
machine that then drops is no longer waited for 30 seconds (the wait ends
with the drop).

gamerun `--net-vanish-at FRAME` goes at the end of FRAME without a word
(the session stopped, the process ended at once); `ONEBOARD_BACKUPS=1`
prints each backup's size. The window takes and sends backups and runs a
board on from its backup the same way.

The window's first test of it hung the host as soon as the other window
was dropped, before any of this: a cabinet nobody has gets its inputs of
none from the authority only as far as the authority's own, and one board
a PC reads the other cabinets' a frame or so ahead of its own; with no
input delay (the window's) it waited for frames made only once it went
on. A dropped seat's inputs are now none in the input table at once, from
its idle frame until a player takes it (`InputTable::hold_from`,
`hold_until`: the same values the session sends). Any drop in a one-board
window game would have hung it so.

The window (`tools/onepc-window-test.ps1 -OneBoard crash`): both windows
on one board, the joiner's ended mid-game as a crash would (its process
killed, ~4,560-4,640); the host drops it, runs its board on from its
backup at 4,560 to 4,751 (2.1 s); a gamerun asking to join meanwhile
(4,641) gets every board once that board is whole (4,754), takes the seat
at 4,793, no hash check differing to 6,700.

Proved (`tools/onepc-net-tests.ps1 -Only vanish,vanish3`): vanish, the
poweron game, player 2 gone at 5,000: the host runs its board on from its
backup at 4,920 to 5,123 (1.2 s), the RAM there the same as the board's
own every frame to 5,000 (80 of 80); a new player then joins (5,625) and
agrees with the host on both boards every frame (4,796 of 4,796 hashes).
vanish3, the three game, player 3 gone at 7,000: the host and player 2
each run its board on from 6,960 to 7,123 (2.8 s) and agree with each
other and with the board itself; the new player's join then asks player
2's board of its machine (side runs) as before, and every machine agrees
with every other (5,745 hashes with the host, 5,434 with player 2).

The game still stops for the 3 seconds before a silent player is dropped
(`kDropAfter`: every machine waits for that player's inputs, as in Mode B
before any of this; the backup's run itself costs nothing seen, the game
at 56-58 frames a second meanwhile, 41 ms at the switch). The owner's
decision (2026-11-02): no shorter drop time; rollback will take it away
(the game run on with that player's inputs guessed as none, which is what
the drop makes them; run again if they come back). Done for every board
on every PC: "Rollback in play", its long window; one board a PC with
rollback is still to do.

Then (2026-11-02, uncommitted when written):
- A board run whole here for a player gone goes back to side runs once a
  new player takes its seat (`Game::seat_taken`, from the session's
  `taken`): that player's machine has it now, asked of it as any other's,
  handed back when the game is calm (vanish: at 5,963, 4 seconds after the
  seat was taken; vanish3 at 7,651).
- Backups are packed and sent on a thread of their own (`NetPlay::
  send_backup`, one queue, so each machine gets them in order): the game's
  thread only takes the pages and copies them out (the whole board's
  copy, 27 MB, a few ms) instead of packing 5 MB (110 ms).
- Every machine in network play sends backups of its own board, one board
  or not: a machine running every board can be the one that drops. The
  window test showed it: the gamerun that joined (every board there) ended
  without a parting; the host ran its board on from its backup (6,600 to
  6,821, 2.4 s).

Proved again: the suite's 14 runs (the leave and vanish ones with the
hand-back after the join), ctest, and the window's leave and crash tests.

gamerun: `--net-leave-at FRAME` (leaves 30 frames after FRAME, as above),
`--frame-hashes` (the per-frame hashes in any run: a joiner's, compared).
The window: leaving (the menu, or closing it) hands its board over the
same way, a few seconds at most; F9 saves only when every board runs whole
here.

Proved (`tools/onepc-net-tests.ps1 -Only leave`): the poweron game, player
2 leaving after 5,030 (its state 5,360 KB packed, loaded by the host 590-750
ms later, the hash at 5,031 the leaver's own), a new player joining at
~5,400 (every board whole already; 5,774 KB packed) and taking the seat:
the joiner, every board run there, and the host agree on both boards every
frame from the join to 8,000 (2,630 of 2,630 frames each, 52 of 52 whole
states), no hash check differing. `-Only leave3`: the three game, player 3
leaving after 7,030; the new player's join (7,168) finds player 2's board
on side runs, asks its machine for it (loaded at 7,198), saves every board
at 7,201 (6,331 KB packed) and hands it back at 7,508 once calm. Every
machine's hashes agree with every other's where both have them (the joiner
with the host on all three boards, 5,963 of 5,963; with player 2, 5,652
of 5,652). The other ten runs of the suite unchanged.

The window (`tools/onepc-window-test.ps1 -OneBoard leave`): both windows
on one board, the joiner's quitting at 5,500 (`--frames` in such a game
starts its leaving 35 frames before the end): its state at 5,496 to the
host window, run on whole there; then a gamerun joining in progress got
every board at 5,700 and took the seat at 5,741, no hash check differing
to 6,700 (they compare the host's own board only: a board it doesn't run
on side runs isn't hashed).

### Shadows that come late (2026-11-03)

The owner's report: in the window (one board, rollback) the host froze
for good right after the joiner's coin, and the coin's shadow made every
game stutter. The freeze: a board on side runs waiting for its shadow
(Game::shadow_wait) took a rollback's frame as the last one run, a frame
ahead of the staying board from then on; the shadow taken after it was
loaded a frame early, its link two packets past the staying board's, and
both waited for ever (game logic +0, no packets). Fixed: f = rewound - 1.

The stutter was the shadow's state: saved (35 ms) and packed (110 ms,
27 MB to 5.3 MB) on the asked machine's game thread, waited for here
(~500 ms on one PC; seconds over the internet). Now, with rollback:
- Late loads. The frame asked for is pinned when asked (kept as it is).
  At it, a state not come yet isn't waited for: the game runs on, the
  cabinet on side runs (`not come yet`); once it comes, every board is
  sent back to that frame (InputTable::run_again_from, as a guess found
  wrong), the shadow loaded there as the boards meet again, the frames
  since run again quietly, the next frame's inputs waited for (nothing
  gone back to the load's frame again: the ring's part of it is from
  before the load). Shadows asked for one frame load there together or
  wait together (a frame with one loaded can't be gone back to for
  another); each decides one at a time, marked loading before it takes
  its state (those come are counted from what has come: one taken out
  for loading still counts). Come too late to go back (the window less
  20 frames), waited for there.
- A machine asked for its board's state takes it only for a frame it
  won't run again (its inputs in, no guess wrong) and while no shadow of
  its own waits late for an earlier frame (it goes back there: its
  first run of this frame had that cabinet on side runs).
- The state is the board's backup of that frame (tools::backup::Maker):
  the pages written since its last backup, sent to every machine by the
  backup thread (packed there), then "my backup" (pack_remote with no
  state) to those who asked; the receiver keeps the copy as that note
  comes (another backup may follow at once) and loads it as a backup
  replay does. ~700 KB unpacked at a coin. A player leaving still sends
  the whole state (its process ends after it).
- Backups with rollback: taken at the first settled frame once 120 have
  passed (only on multiples of 120, they almost stopped); and they
  compare pages with their copy: the memory's record of writes is read
  once and starts again, rollback's snapshots read it every frame, and
  each took the other's pages (a backup's changes missed most; the
  frame's snapshot at a backup missed its).
- The ring: after a rollback's cut is loaded, the packets a port took
  after that point dropped from its recent list (a later rewind gave them
  again: 64 stale packets, the loaded board wrong from its first frame).

Proved against a reference (linked boards in one process, every frame's
RAM hash): 2 seats (either coin, the state on time or held back 15 or 40
frames, ONEBOARD_LATE_TEST), 3 and 4 seats (a coin after the hand-backs:
6 and 12 shadows, all loaded); onepc-tests and onepc-net-tests the same.
The window: ~51 fps for a second at the coin (was ~0.5 s frozen). The
old ways for comparison: ONEBOARD_WAIT_SHADOWS=1, ONEBOARD_WHOLE_STATES=1
(gamerun).

### Side runs on other cores (2026-11-04)

A board on its own runs the other cabinets' tasks (side runs) on worker
threads: at the mode dispatch (0x492AC) each other cabinet's flow, tasks
and own-view test become a job, handed out in turn to the workers; the
main board goes on and waits for them (settle) only where it needs their
results: its own view test, a skipped link, the next dispatch, the link's
run in meet(), the end of the frame and every public call. Each worker
has its own m3::Bus (the same ROMs) and recomp::Context (Context::follow
copies the CPU, clock and return stack). Its RAM is brought up on its own
thread from a shared clean copy, kept from the pages the main board wrote
(watched::take_written with a reader of its own: the OS record now has
several readers). The worker's devices are copied (Bus::mirror_devices)
and its network board is a frozen copy of the comm RAM and I/O
(NetBoard::host_comm_view). A side run's writes are marked by the
worker's bus (Bus::mark_pages, a byte per 4 KB page in write8/16/32) and
put back from the clean copy: no journal and no OS record on a worker's
RAM (that record's page faults made it slow on Windows). The counts each
worker keeps are merged at settle in worker order, so reports match.

Workers: min(other cabinets, cores - 2, at least 1); none on one core.
SPIKEOUT_SIDE_WORKERS=N forces a count, SPIKEOUT_SIDE_THREAD=0 runs side
runs on the board's thread as before; SPIKEOUT_SIDE_CHECK=1 also runs
each job serially on a copy and compares, SPIKEOUT_SIDE_INLINE=1 runs the
workers' jobs on the main thread (debugging). gamerun reports the
workers' time, the board's wait and the hand-over.

Measured (mash fight, 1,490 frames, the board's thread): 9.7-10.4 s with
serial side runs, 7.3 s with a worker (wait 0.19 s, hand-over 0.28 s);
four players on one PC (four processes), each board's wait for side runs
5.5 s with one worker, 1.1 s with three. Proved: onepc-tests 18/18,
onepc-net-tests 14/14, the rollback test, every-board runs with 2 and 3
players: the same, every frame.

The network board's 68000 also skips its wait loops (CommBoard::Cpu::
skip_waits: `tst.b $a.w; beq.s` at 0xE8C, 0x1198, 0x11A0 and the counted
loop at 0xC52; one round run, then whole rounds up to the slice's stop
added to the clock and counters). Exact (two-board states and sound the
same), small (~0.03 ms a frame). Off: --no-net-idle-skip (or
--no-idle-skip, which turns off both).

## Spectators (2026-11-04)

The owner's choices: up to 4 a game (`net::kMaxWatchers`), about 2 s
behind the players, Watch in the game list and by code, an eye and the
spectators' count after the room's line (in the room and in the game) and
after a listed game's name; never slowing the players; every board or one board
chosen by the device's power (only every board so far: below).

A spectator talks to the room's host only (`Session::watch`): its join
says so, and the host gives it a number, not a seat (it sends as
`kWatcherBase` + its number). The host sends it every seat's inputs as far
as it has them (its own as they're set, the others' as they come: each
frame complete only once every player's is in), the start, and, a game in
progress, every board's state as a late joiner gets it; its inputs then
start after that frame. The players never wait for a spectator, never
count it (drops, the authority, hashes), and never hear from it. The
spectator gives each frame's inputs out only once every seat's are in
`net::kWatchLag` (120) frames beyond it: a late input never stalls its
picture, and it runs on inputs all in (no rollback, no one board here).
Every second the host sends its spectators every seat as it sees it
(`kWatchInfo`: names, countries, round trips, each machine's mode) for
their status list, and tells the players how many watch (`kWatchers`).

A host change: the host's `kWatchers` names each spectator and where it
can be reached, so every player has the list. The player that comes to
host the room (`set_idle`'s host migration) takes them over and greets
each (`kWatchWelcome` again); a spectator takes inputs from it from then
on, from where it is (nothing sent until it says how far it has them).
A spectator whose host has gone waits 10 s for a new one (the players drop
a silent host after 3), then its game ends ("THE GAME YOU WATCHED ENDED").
On the host's goodbye a spectator runs every frame complete so far.

The window: Network play > Join a game: a listed game (nearby or the
lobby's; full ones too) opens Join / Watch; Watch by code next to Join by
code. Watching, Left / Right (a pad's shoulders, 1-4 for a seat) change
whose screen is shown: each board takes it at its next frame's start (its
texture RAM taken afresh). The sound goes on from the board shown before
(its MIDI then the new board's): a moment of the other player's sound, the
music the same in a linked game. The status list: "WATCHING · HOST ...
· ROOM ...  (eye) N", the watched seat yellow; at the bottom for 5 s, once
the game is past its boot screens (frame 600) and after each change, a
banner: "WATCHING KENJI (2P)  LEFT RIGHT / LB RB  another player" (the
owner's pick of the mockups; `ui::Menu::set_watch_banner`). The eye is in
the platform icons' sheet (tools/platform_icons.cpp). The lobby lists full games last
(to watch), with their spectators' count, and lets a spectator join a
full game by code (`watch: true`).

What it costs the players: the host sends ~4 bytes a seat a frame to each
spectator, and saves every board's state once for one that comes into a
game in progress (as for a late joiner: in one board a PC, every board
made whole first, `Game::want_whole`).

Proved (`tools/spectate-tests.ps1`, gamerun `--net-join NAME
--net-spectate`; two players running every board, the spectator's boards
against the host's, every frame): in the room before the start, 7,600
frames the same; coming 15 s into the game, every frame from then the same;
the host gone at frame 2,500 without a word (`--net-vanish-at`), or saying
goodbye (`--net-leave-at`): 7,600 the same, through the other player as the
new host. (Found on the way: `--net-leave-at` hung in every-board runs, the
leaver's other boards waiting for its inputs: every board there now stops
at its parting frame, `g_parted_after`.) The window, two windows
(`tools/spectate-window-test.ps1`): watched from the room, seats switched.
### Spectators on one board (2026-11-04)

A device too slow for every board (Auto, as a player's: frames over 97% of
the budget; `--net-one-board` forces it) runs only the cabinet it watches
whole; the others are made from their players' buttons, and where that
can't follow (a coin, a time over) a cabinet's shadow is its player's
backup run on here to the frame (`backup::Replay`, as for a player gone),
not its machine's state asked for: the players never do anything for a
spectator but send what they already make. The owner's chosen option and
rules:
- Only a spectator on one board gets backups: it tells the host
  (`Session::set_watch_one_board`, kWatchMode), the host's kWatchers marks
  it, and each player sends its own board's backups to it too
  (`Session::backup_watchers`: kWatcherBase + its number as send_backup's
  seat; the host on its Watcher channel, the others on a channel of their
  own, `Impl::Bulk`, the spectator opening its router to each with
  datagrams to the addresses kWatchInfo gives). Back on every board: none.
- Spectator traffic goes last and within a share: one rate for all of a
  machine's channels to spectators (`Impl::Cap`, from 256 KB/s, 25% more
  each second up to 4 MB/s), halved and paused a second as soon as a
  player's round trip rises 40 ms above its least (`guard_spectator_cap`):
  the inputs never wait behind it.
- A spectator runs about 2 s behind the players, whose backups are taken
  live: it keeps each board's last three (`Keeper::set_keep`) and runs on
  the newest at or before the frame (`Keeper::copy_for`); none: said, the
  shadow not had (the module goes on as when a state doesn't come).

Switching players on one board (step 2, the owner's choice: built after
one board itself). Left / Right ask for it (`Shared::switch_to`; one at a
time); the banner says "SWITCHING TO KENJI (2P)...". The watched board's
thread then takes the module's "every board again" path
(`Game::keep_whole`, `one_board_back`): every other cabinet run whole, as a
shadow from its player's backup run on here; at the meeting where the
module is torn down, the new player's board, whole now, is shown, the
module's last set-up let go (`Game::again`: each board's seeds, flags and
the module's shadow state) and one board set up again around it
(`one_board_wanted`: the one watched before goes, held whole until calm,
then on side runs). Three windows (tools/spectate-window-test.ps1 -Mode
oneboard): Right while the other cabinet was on side runs (frame 5,880):
its backup of 5,880 run on to 5,893 in 0.1 s (131 ms waited), one board
around player 2 from 5,893; player 1's cabinet handed to side runs at
6,405, its backup run on at the host's coin (6,720 to 6,771), handed back
at 7,105. Right before the first hand-over (every cabinet still whole):
the same at once.

Proved (`tools/spectate-tests.ps1 -Only oneboard,oneboard2`; gamerun
`--pace`, new: the players at the arcade's speed, as windows, else they run
far ahead of the spectator and its backups): watching seat 1, then seat 2,
the other cabinet held whole until calm (as the window), handed to side
runs at 4,621, the other player's coin at 6,100: its shadow its player's
backup of frame 6,120 run on to 6,130 in 0.1 s, handed back; the watched
board the same as the players', every frame of 7,600. The window: a
spectator forced to one board (two windows), the host told; Right refused
with the note.

### A spectator's game that never came: the host's channel to it paced (2026-11-10, issue #9)

A player on macOS could never watch: "the host let us in", then nothing. Measured on one PC with the host's upload a
slow line (`SPIKEOUT_TEST_LINK=KB,LOSS`, a router's one-second queue, its overflow dropped; `SPIKEOUT_TEST_LATENCY`),
the spectator joining a game in progress: its channel had only the shared spectator cap, which a full line doesn't
lower while no player's round trip shows it (the host alone), and sent a piece again after a fixed 150 ms, while the
line's queue held pieces up to a second: most of what went was copies. A 1 MB/s upload brought 4.2 MB in 36 s; a
250 KB/s one (2 Mbit/s, a common home upload) never brought it. Now a spectator's channel (and a player's to a
spectator on one board, `Bulk`) is paced as a player's is (`pace_spectator`: halved when more than a twentieth had
to be sent again, up a quarter a second while it gets through), within the shared cap, and a spectator's pieces are
sent again only after twice its round trip, measured as a player's: from our time it sends back with its
acknowledgements (`Watcher::rtt`; the reliable channel's own acknowledgements gave minutes: pieces beyond its 64-wide
gap report are acknowledged only when the gap closes). The host also tells a spectator the state's size
(`kStateSize`), as a joiner.

| host's upload | players | before | after |
|---|---|---|---|
| 250 KB/s | the host alone | never came (210 s) | 37 s |
| 500 KB/s | the host alone | | 8 s |
| 1 MB/s | the host alone | 36 s | 5 s |
| 2.5 MB/s | the host alone | | 2 s |
| 1 MB/s, 2% lost | the host alone | | 10 s |
| 1 MB/s | a second player | | 36 s (the host 57.5 a second, 0 stutters; the player's round trip 21 ms) |
| 250 KB/s | a second player | | 83 s (the host's longest gap 37 ms) |

With a player in, the spectator gets what the players leave (the owner's rule). The spectator's screen shows the
game coming ("Receiving the game: X of Y MB", "ESC: THE MENU, TO STOP WATCHING"; after 30 s with nothing more:
"The host's connection is too slow or busy to send the game"; the host gone: "COULDN'T WATCH: THE HOST STOPPED
ANSWERING"); the logs: the spectator's progress every 15 s, the host's "the game reached X (watching): KB in s".
Why the tests had passed: one PC and the Codespaces' data centres never fill the line.

## The first tests over the internet (2026-11-05)

Every test before was on one PC or a LAN. Two GitHub Codespaces (Azure,
UK South and Central India; .devcontainer, tools/codespace.sh: gamerun
built there from the ROM set, headless) and this PC (a home connection in
the UK) made three networks: 2, 3 and 4 players (the 4th a second player on
the India machine), each machine every board, rollback 12, at the arcade's
pace, then a spectator, then the window joining by its code.

What held: every run the same on every machine (0 hash checks differing),
direct and through the relay. This PC reached Azure directly in both places
(UK 10 ms, India 144 ms round trips); everyone forced through Cloudflare's
relay (relay to relay) 14 and 162 ms. Two players on one machine's network
found each other as LAN (1 ms). In play, once everyone was in: 0-8 frames
in a run over 1.5 frames from the last, 0-23 rollbacks at 144 ms, never
waiting for inputs. A spectator in India: the same, no stutters. The
window chose rollback 12 and delay 2 by itself (the furthest 72 ms away).

Found and fixed:
- The relay after a run that ended without releasing its allocation: a
  cloud machine's router gives every run the same public address and port,
  so the next run's allocation was refused (437) for 10 minutes. The
  allocation is released on leaving (a refresh with lifetime 0), and the
  next of the relay's addresses (Cloudflare's 3478, then 53) tried on a
  refusal (TurnClient's servers).
- SPIKEOUT_TEST_RELAY_ONLY sent straight from the socket but took in only
  what came through its relay: a direct send to the other's relay had its
  answer, straight back from that relay, refused. Now it sends through its
  relay too (every exchange relay to relay, as behind the strictest routers).
- gamerun, the test tool: hosting through the lobby it stopped reading it
  once the game started (--net-start-alone), so nobody could join on the
  internet (on one PC a joiner's datagrams reached it anyway); now it reads
  it the whole run. --net-catch-up joins as the window does (unpaced until
  within 4 frames of the others, then the cabinet; tools/codespace.sh join
  uses it): taking the seat at once held the host 2-3 s. Its time sync
  when paced is the window's (a little slower or sooner each frame), not a
  wait until close, which made stutters; it doesn't sleep the last 2 ms on
  Windows (its sleeps end up to 15 ms late). The end says each player's
  link, the pace (stutters: over 1.5 frames from the last, and the longest
  gap), and how often a frame waited over a frame's time for inputs;
  SPIKEOUT_NET_DEBUG a line each 300 frames.

Then found (the packed state is about 3 MB a cabinet in play, 9.3 MB with
three: fixed in size, not growing with the game's length) and fixed:
1. The window joining in progress stood still 13-21 s after catching up
   (everyone held, its inputs stopped at the frame it took its cabinet
   from). A frame caught up is "unseen" and unseen frames skipped pace(),
   so the pacing's start never moved on: the first frame after waited out,
   at the game's speed, every frame caught up. Now pace() runs while
   catching up (it only moves its start then). On one PC the catch-up was
   short (70 frames, ~1 s): it passed for a join's hitch.
   What looked like the window going out of step was the tests' own:
   their --poke wrote seat numbers (1, 2, 3) into the link role (0x10019E:
   1 master, 2 slave), which the window writes itself over a cabinet's
   first 3,000 frames (kLinkSettingFrames): a window joining before then
   differed in that byte. gamerun now writes it as the window does in
   network play (no --poke needed).
2. The host's hold at each join or spectator (0.34-0.63 s on a Codespace
   host, more cabinets more): the state's packing, and putting the boards'
   states together, moved to NetPlay's backup thread (send_state_later,
   LinkedState::parts_sink); each board's save made with its room at once
   (kBoardStateBytes: grown, it was copied over and over: 40-60 ms, now
   18-20); and, with rollback, no wait for a far player's inputs at the
   frame taken (0.12-0.13 s): the state is armed, the game paced 0.3 of a
   frame slower each frame, and taken once every player's inputs are here
   past it (players_inputs_past; after 2 s as before). Measured on the UK
   Codespace, 3 cabinets, India 140 ms away: the longest gap at a join
   24 ms. On the way: a host with rollback and no input delay stopped for
   good at a join (the window as a one-board host, alone at first): it
   waited for every board's inputs of the frame before setting its own,
   and the empty cabinets' (the authority's fill) come with them. The
   capture is decided after our own inputs now.
3. A player gone without a goodbye held everyone 2.8 s (the drop's 3 s
   less rollback's 12 guessed frames). Dropping after 1 s was tried and
   undone: a machine only stalled (four games flat out on one PC, each
   running a board on from its backup at once) was dropped and went out of
   step (onepc-net-tests vanish3). Instead (the owner's ask, "no freeze"):
   the game plays on. The session tells, from its own thread, when a
   player's machine has been quiet 150 ms (kQuietAfter, Callbacks::quiet ->
   InputTable::set_quiet); a quiet player's inputs are guessed as far as
   rollback's long history (tools::rollback::kWindow, 210 frames, as memory
   allows: quiet_ahead), held 8 frames then none, as the drop at 3 s will
   have them (so a gone player's frames need nothing run again); a heard
   one's still only 12 ahead. Measured (two gamerun, 40 ms apart, rollback):
   the host's longest gap when the other vanished 2,794 ms -> 93 ms; a
   player silent 1.5 s while pressing buttons, then back: the host went
   back 13 times, 123 frames run again, its longest gap 76 ms, nothing out
   of step (the silent player's own game held 0.9 s). Test switch:
   SPIKEOUT_TEST_SILENT=SECONDS,MS (nothing sent for MS ms then).
   Cost of the long history (6,000 frames, two players, flat out): CPU
   84.7 -> 91.3 s (+8%), each process's peak memory 500 -> 608 MB, the
   kept frames 36 -> 141 MB (two boards; about 70 MB a board).
4. Rollback's snapshots lazy (Linked::wants): a frame kept only while a
   guess is outstanding or a wrong one is still to be gone back for, or
   when the next frame's inputs aren't all in (the boards this machine
   fills itself aside: Session::fills_inputs, Linked::set_local), pinned
   frames, and every 32nd (kAlways: a guess not foreseen goes back no
   further). Decided once a frame, the first board to ask for all
   (InputTable::settled_but). With an input delay of 1 or more, at the
   arcade's pace: a player's machine kept 419 of 2,999 frames (86% not
   needed); at no input delay (a LAN's) nothing can be skipped: the next
   frame's inputs are never in before it. ROLLBACK_EVERY_FRAME_SAVE=1:
   every frame, as before.
5. A snapshot's cost (ROLLBACK_SAVE_PROFILE=1: where its time goes): the
   small state 0.04 ms, the written pages asked of the system 0.185 ms,
   their copies 0.15 ms (~110 pages, twice each), the thinning 0.03 ms.
   The pages asked: each memory block its own lock now (every board saved
   at once queued on one), and with one reader the system's list as it is
   (watched::take_written): 0.185 -> 0.140 ms; a save ~10% cheaper.
6. leave3 failed now and then (also with the build before these): when
   the leaver had joined before player 2 (seat 2: -LeaverFirst does that),
   its board, run on from its backup on each other machine, was taken
   whole from the frame each noticed the player gone, a frame apart, and
   the boards' network boards (the 68000's registers and some of its RAM;
   GAMERUN_STATE_PARTS, GAMERUN_NETBOARD_DUMP) then differed, the main RAM
   the same. Now taken whole kGoneHandOver (600) frames after its inputs
   end (cb.idle's frame, agreed: NetPlay::take_gone gives it), on every
   machine (later only if this one noticed too late, said).
The internet tests as a script (2026-11-06): tools/internet-tests.sh drives
the two Codespaces and this PC (this checkout's changed sources synced and
built there first; one run at a time; every Codespace command time-limited;
the Codespaces stopped at the end): two, relay, three, four, vanish, stall,
spectator, spectators (four at once, a fifth turned away), oneboard. Every
machine "0 hash checks differed" and the joiners in, the worst gaps
reported (vanish and stall: none over 300-500 ms allowed). The first run
(before committing the work above): all passed; the longest gaps 37-96 ms;
four spectators each the same, the players' longest gap 36 ms as they came,
a fifth "the host refused: 4 are watching already". Found by it: a joiner
on one board from the start (gamerun --net-one-board 100, at frame 1309)
caught up at 28 frames a second (the others' boards made by side runs) and
took its cabinet "not gaining", the others held 4.5 s (gamerun's own:
fixed 2026-11-06, below).

One board: a one-board player joining, a one-board host with two joiners,
players leaving it and one vanishing: the same, nothing out of step, no
hold at the joins. Left: a joiner whose PC can't run every board well
over the game's speed (a Codespace: 1.6x for three) doesn't catch up a
long state's gap within 5 s, takes its cabinet anyway, and the others wait
for it to come up to that frame (4.5 s seen). The window's Auto may go to
one board then; it should rather catch up on one board, or wait longer.
Test switches: the window's SPIKEOUT_TEST_JOIN=CODE and SPIKEOUT_TEST_HOST
=SEATS (no menu keys); SPIKEOUT_RAM_DUMP=DIR@FROM-TO (both: each board's
RAM at the hashed frames); SPIKEOUT_NET_DEBUG adds long pacing waits, long
frame ends, a joiner's held inputs, and the host's capture timings.

### The one-board joiner's slowness: found and fixed (2026-11-06)

The "28 frames a second" joiner above was gamerun's own: it handed the
other cabinets over to side runs only at the end of exactly
--net-one-board's frame (100). A joiner starts from the host's state much
later (frame 337 locally, 1306 on the internet), never ended that frame,
and so ran every board whole for good, while the side-run module, finding
their seeds, also ran a side run of each one's tasks every frame beside
them. Those failed (each to its 30M-block budget at the vblank wait's loop
0x36E08, 25-46 ms each, every frame: 1,211 of 1,211 in a local two-player
run). The window was never affected (it hands over at its set-up). Now
gamerun hands over at the first frame's end from that frame on, once
(Machine::one_board_handed). Two players, one board each, on this PC:
joiner 15.6 -> 57.52 frames a second, host 19.4 -> 56.8, no failures;
onepc-tests 14/14 and onepc-net-tests all the same. Internet oneboard
(UK host, India, this PC, three players one board each): this PC's
longest gap 3204 -> 75 ms, every machine the same.

Seen then: when this PC quit at its last frame, the host and India never
heard its goodbye and held kDropInGame (3.1-3.2 s; input delay, no
rollback: they need its inputs). Its reliable goodbye (kBye, pumped three
times as it quits) never came, with only 2 pieces queued (so not the
channel's window). A goodbye is now also a datagram of its own (kGoodbye,
three times; a build without it ignores the type), handled as kBye
(Impl::on_bye, whichever comes first); leave() logs the pieces still
queued. Internet oneboard again: both heard "gamerun left", longest gaps
117 / 172 / 75 ms.

Still open: a player vanishing without a goodbye (a crash, a cut line) in
a game with input delay and no rollback still holds the others
kDropInGame (3 s): only rollback can guess its inputs meanwhile.
Worth doing later: one shared set-up for the window and gamerun (the
hand-over above was gamerun's own copy), so the tests run the window's
code.

### Players pressing all the time: bots, and rollback with three (2026-11-06)

The owner's play session (the window joining the two Codespaces, each a
player pressing random buttons) had every machine out of step at the same
frame (10320, all three disagreeing), put back again and again (the
joining screen in play, freezes). Every test before had players pressing
a few scripted buttons. Reproduced on this PC: three gamerun players,
every board, rollback 12, 70 ms held: out of step by frame 2160-2520 every
run; two players never; input delay without rollback never; lazy
snapshots off: the same (not them).

Cause: rollback's going back (Linked::between) read the first frame
guessed wrong, put the boards back to a kept frame before it (a few ms),
then cleared every wrong guess (take_wrong). Another board's inputs coming
in meanwhile could show a guess wrong earlier still, before the frame gone
back to; cleared, it was never gone back for, and that machine stayed out
of step. With two players there's one other board, whose inputs come in
order (a later wrong guess: run again anyway); with three or more one's
inputs can lag another's. Now InputTable::forget_guesses_after(back)
clears only the wrong guesses after `back`, in the same lock as the
guesses it forgets; one before it is kept and gone back for next.
Three bot players: 9,000 frames, ~900 rollbacks each, the same; four: the
same.

Bots in every test (the owner's rule: "thats how real game work"):
gamerun --bot SEED[@FROM] presses at random all the time (moves held
10-44 frames, beats, jumps, charges, shifts; coin and start every 3000
frames), on every board (network play: only its own is sent); --presses
FILE reads --press specs from a file. tools/internet-tests.sh gives every
player a bot (BOTS=0: scripted presses only). The whole internet suite
with bots: two, relay, three, four, vanish, stall, spectator, spectators,
oneboard, oneboard-rb all the same; mixed and mixed-host1 not (below).

Open, found by the bots: a one-board machine in a game of three with
other players pressing all the time goes out of step after its other
cabinets are handed back to side runs (both on the same frame: 4-20
frames later, every time; on frames apart: much later). Its own board
first differs 4 frames after the hand-back (frame 3933 after 3929,
repeatable on this PC: build-jit\rbbot.ps1 -Seats 3 -OneBoard 1 -Net
'--input-delay 2'). Not rollback (input delay the same). Not the side
runs themselves: three boards offline (gamerun --one-board 0@6100
--one-board 2@6100 --one-board-tasks from a three-board bot state) are
the same as every board whole, byte for byte, at frame 7000. The buttons
the side runs read over the network looked right (ONEBOARD_HELD_LOG=
FROM-TO prints them). The all-one-board cases can't see it: no machine
there has another's board whole to compare. India crashed once in it
(std::out_of_range, map::at: done_seed.at or late_.at in one_board.hpp).
Also: gamerun's per-frame RAM hashes in one-board runs aren't comparable
with an every-board run's (taken at another point); compare --ram-dump
files instead (byte for byte).

### One board with players fighting: made records miss per-cabinet enemy fields (2026-11-06)

The mixed internet cases (a one-board machine with every-board ones) fail
with bots; so does a two-player game here (rbbot.ps1 -Seats 2 -OneBoard
1 -Net '--input-delay 2': out of step ~25 frames after the hand-back).
The every-board machines compare the one-board machine's own board; the
all-one-board cases can't see it (no machine has another's board whole).

Found and fixed offline (gamerun --one-board-stays 1 --one-board 2@6100
--one-board-auto --one-board-held from a three-board bot state: board 1
staying, board 2 a slave seen from a slave, handed back at 6399; board 1
9 bytes off at 7000, 18 at 7800, against every board whole): the made
record sent a gone enemy's on-screen bits. This board's entry keeps its
own on-screen bits after a character goes (its flags word's low byte
alone); the other cabinet's entry is then all zero. make_record now takes
a character as there only with flags above the low byte, else the entry
zero. Then the same, byte for byte, at 7000 and 7800; onepc-tests 14/14.

Found, not fixed: the enemies' entries (written by 0x74808/0x74884 from
each character object: +0 its first word, +4 the low bytes of +0x3F02,
+0x3F22, +0x34A0, +0x34FC, +8 a sum of +0x3C, +0x3E, +0x74, +0x76,
+0x380, +0x384, +0x388) carry values each cabinet keeps for itself: in
the two-player game board 0's +0x34FC was board 1's less 2 for three
enemies, constant over frames (not written each frame; same on every
board in the offline state: changed on events, most likely the cabinet's
own player's hits), and the +8 sums differ. The side runs (flow, tasks,
the camera's view) don't reproduce them (their copy kept board 1's: tried
taking them after the side run's tasks, no change). Chasing each such
field may not end. The design's own answer ("But a sent block comes too
late", above): each PC also sends its real block (~5 KB/s a player); a
one-board machine compares each made block with it when it comes (a few
frames late) and, with rollback, treats a mismatch as a wrong guess: back
and on again with the real one. Not built yet.

### The real-block check (2026-11-07, uncommitted when written)

tools/node_check.hpp. Step 1 (check): each machine sends its own board's
part of each link packet it sends (its node, the first 0x900 bytes of a
data frame) and, for every packet, a hash of the whole packet; a
datagram of its own (kNodeData, sent twice; the reliable channel held it
behind one-board backups for seconds), XORed with the node sent before it
(named), whole every 8. A machine making another board's packets (or
running it whole) compares them packet by packet. Every-board players:
0 differences in thousands; a one-board player catches the known enemy
bytes at once. Step 2 (made records take lasting real values): the
enemies' entries whole from the real records when the newest three agree
(flags and +4 bytes; all zero there: zero), other bytes seen to differ,
and the header's (put into the made network board after its link run).
Step 3 (rollback): a made packet sent as its real one if in (LinkRing::
on_patch); one come late and different, back to the frame it left in
(InputTable::run_again_from), every frame kept meanwhile (Linked::
keep_every). Tests: NODE_CHECK_LOG, NODE_CHECK_DEBUG, NODE_FIX=0,
NODE_FIX_TRACE=N, NODE_CORRECT=0. The quick repro: build-jit/bench/
two-3800.state (two boards, bots, gamerun --bot 1 from power-on to 3800),
rbbot.ps1 -Seats 2 -OneBoard @(1) -OneBoardFrame 3810 -Load it -BotSeed 1
(a minute): the hand-back at 4109.

Where it stands: with every packet the same as the real one (the whole
packets' hashes too) up to the divergence, board 1 still diverges by
frame 4116-4200. Its RAM at 4116 against the host's: without step 2
(NODE_FIX=0) the known enemy bytes (0x140557 4f/51 and its copies); with
it, the enemy entries the fix put in (from board 0's real records) show
in board 1's own memory at 0x1405xx and 0x1421xx, where the host has
board 1's own (zero): so the made record reaches board 1's RAM itself,
not only through the packets (link_run's writes to it: the working record
0x140200, its journal undone after; the link's changes kept "into its
flows'"). Next: find which write puts the made record's entries into
board 1's own records (a watch on 0x140557 in the one-board run), then
whether board 1's own record should take its own entries there (its
view, not the other cabinet's). Also seen: the enemies' presence differs
by cabinet for a few counts as one comes or goes.

### The first difference, found automatically (2026-11-07)

Chasing the one-board desync through network runs went round in circles:
each run took minutes, its symptoms came long after the cause, and a fix
for one symptom could hide the next. So, offline and exact:
tools/onepc-diff.ps1 runs the same bots twice from one state (gamerun
--boards N --parallel --bot SEED), once with every board whole (the
reference), once with only -Stays whole after -From (the others made by
side runs), hashing the staying board's RAM page by page every frame
(gamerun --ram-hashes B@FRAME FILE). At the first frame a page differs it
dumps both RAMs there, lists the differing bytes, and runs both again with
a write watch on them, so each byte comes with the code that wrote it in
each run (and in the reference, what each cabinet's own code wrote). One
answer every few minutes, the cause at the frame it happens.
tools/onepc-fuzz.ps1 runs it over states, boards staying and bot seeds.

What it found, in order, from two-3800.state (board 1 staying from 3810,
handed back to side runs at 4109), each fixed before the next showed:

1. 4114: enemy entries' +7 (the enemy's +0x34FC). It is the cabinet's own
   logic count when the enemy was set up (0x1E938 stores 0x1000A8), and the
   two cabinets' counts had been 2 apart then (0x24F against 0x251, long
   before). Each cabinet's own history, which side runs can't rebuild, but
   the one-board machine had both boards whole at the hand-over: Cabinets::
   start_making keeps the other cabinet's values of the entry's four fields
   (kEntryFields: +0x3F02, +0x3F22, +0x34A0, +0x34FC) where they differ from
   this board's, and make_record puts them in while this board's record
   byte is still the one it had then (the character not set up again); for
   a gone character too (its flags word goes, the other bytes stay). A
   shadow made from this board's state gets them written in (Shadow::fields).
2. 4132: the master's header +0x50 (sent to every cabinet) stale. The game
   writes it each frame (0x624F4) in the link memory, which a made board's
   link run took whole from its last link. kLinkGameBytes: the world's bytes
   there (+0x44, +0x118, +0x13F, +0x150-0x153, +0x15C) now this board's.
3. 4134: the made master a count ahead. An area's set-up (count 0xC5C) took
   2.87 M cycles of its world step (~160 k usually; a frame is ~2.89 M):
   every cabinet loses a frame there (the master at 4132, board 1 at 4133),
   the made one didn't. Now a made board's world step over half a frame
   loses its next frame (Cabinets::lose_after; before, only --one-board-miss).
4. 4135: header +0x54-0x56 and 0x11CFD4-0x11CFD5 are the cabinet's own (its
   local player's: 0x5E92C from 0x5A87C, r3 its player's object): in
   kCabinetOwn now.
5. 4135: a new enemy's on-screen bits. The set-up gives them (0x1E3FC,
   0x40000402, the same everywhere); make_record copied record bytes 0x47,
   0x5F, 0x6B, 0x77 from the made board's previous block even when the
   enemy wasn't there yet. Now only for one that was.
6. 4220: the same enemy fields as (1), dropped a count early when this
   board set the enemy up again: now judged by the record's byte, not the
   object's now.
7. 4956: a shared countdown in the record (+0x128) a count old: the made
   record took this board's working record live, and this board's own step
   of that count can come after the made link run in the frame. Now its own
   working record after its own flow and tasks of the count before, as its
   side run left it (Remote::working_at).
8. 5135: the player's view bits a count late: its view test ran as a side
   run of its own, from this board's world a count behind. Now in the same
   run as its tasks, on the world they made (Remote::viewed).

Then the same, byte for byte, every frame from 3810 to 8000.

The other direction (board 0, the master, staying; board 1 made, a slave
a frame behind) and longer runs found more, and one thing about the test:
offline, a shadow starts from this board's state, an approximation (each
cabinet's own bytes, a player's marks, counters only its drawing keeps);
network play's come from the other machine's real board. So the finder's
-NoShadows (ONEBOARD_NO_SHADOWS=1): side runs alone through everything,
the part network play depends on. Fixed with it:

9. A made slave's lost frame put on the wrong frame: its world step comes
   before its link reaches the count (frame_for, not frame_at).
10. A shadow's restore of what differed at the first hand-over put back
    stale enemy fields after enemies were set up again (kept values do it).
11. A gone enemy's own view bits stayed in the made cabinet's own bytes,
    and every shadow started from them; cleared with the record's entry.
12. The world's bytes in the link memory, some written after the step,
    where a side run stops: taken from the made board's own run of the count
    before (Remote::game_at), with what comes after done there too: the HUD
    task (0x13654, its requests -16364|-16360(r13) with 0x10) calls 0x6252C,
    which clears the world word's bit 0x400 (unless -16380(r13) has
    0x300000), then 0x624F4 copies the word (+0x50) and +0x288 of the object
    at -16068(r13) (+0x5C) into the header. The word's bit 0 is the
    cabinet's own (0 on the master, 1 on a slave: kCabinetOwn, mask 0x01).
    Taking this board's copy instead, by frame or by count, broke somewhere
    each way (cabinets a frame apart lose frames at different times).
13. The lost-frame rule's threshold: half a frame fired on a 1.71 M-cycle
    step that lost nothing; 4/5 of a frame now.
14. The tasks after the drawing. The main loop's walker (0x11DF4) runs the
    task list from 0x110000 (as many as the ROM's word at 0x8CF64; each with
    bit 0 of its +0 set: its routine +12, r12 the entry; on by +8). A side
    run called the walker, which stopped with the drawing's vblank wait, so
    the tasks after it never ran for a made cabinet: the 2D task (0x135C0,
    its HUD 0x13654) and the header's copy, 0x5E9F4 at 0x11CF80 (a task,
    its +0 the word copied into the header +0x50, its run bit the cabinet's
    own: set on the slave, not on the master). Side runs now walk the list
    themselves, the drawing stopped at its vblank wait and the rest run
    (cost: nothing measurable, ~2.9 s of side runs over 2,190 frames either
    way). A slave's link sends the copy of two counts before (its tasks
    after the drawing come after its next link), a master's of one.
15. The real-block check and rollback: a made master's packet comes from
    its next frame's inputs, maybe still guessed here when this board's
    frame is settled; made packets are compared once the frame two ahead is
    settled. With it, 3 of 3 bot runs over the lobby in step (before: 2 of 5).
16. gamerun crashed at its end in internet tests: the session's thread ran
    the node check's settled test on boards already gone (g_machines
    cleared as they go now).

Then (2026-11-07, the 11:53/14:02 builds): unit tests, onepc-tests 14/14,
onepc-net-tests all the same (apart too), -LeaverFirst, three bot runs over
the lobby in step, every internet case with 0 hash checks differed (the
one-board ones and spectators run again alone: a leftover process from one
case took a seat in the next), the window's onepc-window-test (joiner, host,
auto, leave), spectate-window-test (switch, oneboard) and net-window-matrix
(every,one and one,every). Open: the strict finder (side runs alone, two-
3800.state) differs at 4131 (a made slave loses the frame after the area's
set-up one frame early) and 9068 (a made master's header copy a count late):
both the cabinet's own frame timing, put right in play by the real-block
check; the Codespaces showed single gaps of 2-5 s around joins (this PC
under 65 ms); and LAN one board without rollback has nothing to put a wrong
guess right: real packets on a LAN (Mode A) would.

Where it ends offline: both directions the same to 11,339 and 11,375 (the
header's +0x50 word aside: at the area change its bit 0x80 is a count early
in the made one; copied around, read by nothing for thousands of frames: the
finder's -Ignore). At 11,337 the real master lost two frames to its own drawing's
work (the slave lost none, then held one to wait): a cabinet's own lost
frames can't be known from side runs. The design's answer is the real-block
check, and network play showed it needed two fixes:

- Step 2 (copying real values into made records) made things worse once
  the made records were exact: off (NODE_FIX=1 brings it back for tests).
- A real node sent as it left could come from a frame run on guessed
  inputs, which its machine's rollback then ran again: the joiner took it
  as real and went out of step (5,109). Now each machine sends its own
  nodes only once their frames are settled there (all inputs in, none
  guessed; NodeCheck::set_settled), and compares a made packet only once
  its frame is settled here (a re-run sends it again).

Then, two machines through the lobby, bots, the joiner on one board
(rbbot.ps1 -Seats 2 -OneBoard @(1) -Load two-3800.state -BotSeed 1,
--input-delay 2 --net-rollback 12): no difference on either machine over
9,000 frames (before: out of step at 4,200); the check compared 4,378
packets, 5 differed (one byte, a record's +0x05). Tools: gamerun
--ram-hashes B@FRAME FILE (RAM_HASH_IGNORE=LO-HI,...), tools/onepc-diff.ps1
(-NoShadows, -Ignore), tools/onepc-fuzz.ps1, tools/hash-first-diff.ps1
(two machines' --ram-hashes in network play: each frame's last row).

#### Three cabinets (2026-11-08)

The internet cases mixed and mixed-host1 (three players, one machine on one
board, two cabinets made there) went out of step. The finder on three
cabinets (three-6000.state, side runs alone, -OneBoard --one-board-tasks as
network play runs) found, in order:

- A made link's world bytes (kLinkGameBytes) were always this board's: the
  fallback to this board's RAM sat in the else of the GAME_BYTES_LOG print,
  so the made cabinet's own (Remote::game_at) were used only while logging
  (a slip in 116b566). The rule taking a slave's header words from two counts
  back had only ever run that way; once in force it was wrong (a master
  staying: one link late), and is gone: every made link sends what its run
  of the count before left.
- The header task's entry (0x11CF80-0x11CFFF: the HUD object whose flags
  word 0x624F4 copies into the header's +0x50) is each cabinet's own: a
  third cabinet changed it 9 frames after the other two. It was the world's
  but for bit 0 of its word; now in kCabinetOwn whole.
- A hand-back seeded its view bits of the count it stopped after, not of
  the one before, which the next made record carries: that one took this
  board's. Now from the shadow's working record (filled as the count ran).

The finder: the same on every frame, 6,010-9,000, with each of the three
staying, and on two cabinets with each staying (no shadows; with shadows,
offline's approximation, from 8,950).

Then, in network play with rollback (build-jit\rbbot.ps1 -Seats 3 -OneBoard 1):
a shadow handed back after a going back found no seed of its count ("no
seed of count N: a shadow still", for ever, the staying board holding its
frames): done_seed kept the four last counts, and after a going back the
counts run before it were still there, the one just run let go at once.
Now each count's seed (and ram_at's RAM) drops the ones from after it.

Then, with rollback (2026-11-08), found with two new offline modes, each
the same run every time, so the finder reaches the first wrong byte:
gamerun --rollback-force DEPTH:EVERY[:FROM] (network play's rollback with
no network: back DEPTH frames every EVERY, the other cabinets' buttons wrong
in a first run that will be gone back over) and --rollback-sim LATENCY (the
other seats' buttons put in LATENCY frames late: real guesses, real going
back; ROLLBACK_SIM_LAZY=1 lazy snapshots as in play; ONEBOARD_HOLD_BOARD=N
holds that board whole while the others go to side runs). Fixed:

- InputTable::guess guessed a frame again from inputs come since; one
  board here reads a frame's again in later frames (its side runs), so a
  frame run on 00 was later guessed 1000, and when 1000 came nothing was
  wrong: out of step for good. Now a frame's guess stays until it is set
  or gone back over.
- A made cabinet a frame ahead reads its buttons in this board's frame
  before: with a board on side runs, rollback goes back one frame further.
- The made-packet correction (NodeCheck step 3) put real packets in that
  weren't theirs: off by default (NODE_CORRECT=1 brings it back; the window
  never had it). With it, three players went out of step at ~4,800; without,
  the same over 9,000 frames with ~800 goings back each.
- Windows: gamerun crashed as its threads ended (1 run in 3, every time in
  some set-ups): MinGW's clean-up of a thread_local with a destructor
  freed watched_memory's lists twice. Now held by pointer, never freed.
  Very likely the heap crash that dropped the parallel restore ("Tried and
  dropped"). AddressSanitizer and ThreadSanitizer (WSL; TSan needs
  setarch -R on this kernel) then found one race only, keep_ram read
  outside its lock (fixed), and nothing else.
- done_seed and ram_at kept counts from before a going back (above).

Proved: --rollback-sim at 3, 6, 8, 10 and 12 frames with each of three
staying, the same on every frame; the local suites; build-jit\rbbot.ps1
-Seats 3 -OneBoard 1 the same on all three machines; every internet case
but one.

OPEN: the internet case mixed, now about one game in two. It fails when the
one-board machine (India) hands one cabinet back to side runs and still
holds the other whole (the host's); a game where both went back together
passed. The same layout offline (ONEBOARD_HOLD_BOARD=0, --rollback-sim, lazy
snapshots, the held board's buttons late too) stays the same: something
only the live game has is still missing from the model.

### Rollback's cost with players pressing all the time: the input delay raised as needed (2026-11-06)

With the rollback fix the owner's three-player game (the window, two bot
Codespaces, every board) stayed in step but ran at 40-50 frames a second:
went back 3,929 times in 36,192 frames (one in 9), 16,512 frames run
again, and time sync slowed 7,003 frames. Measured (rollback's report now
gives how long each going back takes to be back at the frame it was at):
three bot players on this PC, 70 ms apart, delay 1: 41 ms on average, 87%
longer than a frame, 46% than two; each going back ~4.9 frames of all
three boards (~7 ms a frame each here, all three on threads already) plus
~4 ms putting them back. One going back: a frame shown late.

The owner's choice: each PC raises its own input delay as far as it needs,
never past the far player's distance. tools/delay_tuner.hpp (DelayTuner),
the window's Auto and gamerun --input-delay auto alike: the start as
before (half the far player's frames, two at most, with rollback); once a
second, rollback's catch-ups of that second (Linked::take_catches): more
than a quarter late (over a frame) two seconds running, a frame more (then
3 s to see); 30 s with none late, a frame less to try (late again within
10 s: back up, no lower for 2 minutes). The window still moves a frame at
a time once the same is asked for 3 s.

Over the internet (UK host, India, this PC; bots; three players): this PC
2 -> 4 frames, 57.52 frames a second, 2 stutters, 70 rollbacks in 2,000
frames; four players: 55.2 (time sync waiting for India, two players on
one 4-core Codespace). The owner's window, same game: delay 2 -> 3 -> 4,
went back 326 times, catching up 13.6 ms on average (60 over a frame, 2
over two), time sync slowed 6 frames; "much much better". The cost: up to
the far player's distance in input delay (4 frames, 70 ms, for India).
Then time sync held closer (tools::TimeSync in netplay.hpp, the window's
pace() and gamerun --pace alike; SPIKEOUT_SYNC_LOOSE=1 the old rule): the
lead smoothed over ~10 frames, from over a frame ahead a fiftieth of a
frame later for each frame more, the old rule over 4 (a twentieth each,
up to half) and behind. And NetPlay::lead counts game frames, each
machine's own input delay taken off (Session::PeerTiming::delay, from its
status): with delays chosen per machine, one with a longer delay looked
that far ahead and was slowed for nothing. Three bot players on this PC,
the same run with each rule: frames per second the same (54.6/55.3/56.9
against 54.7/55.3/57.2: the gentle part's slowing costs nothing seen),
frames run again 1,097 against 1,411, catching up 21.6 ms against 28.2,
the longest 118 ms against 3,201. The owner's window (three players, the
Codespaces as bots): frames per rollback 1.66 against 1.76, 13% of
catch-ups over a frame against 18%; "mostly 57.5, sometimes a little
drop but still smooth"; the delay still settles at 4 against India.
Four players on the 4-core Codespaces: both at full load (every board
and rollback's re-runs), time sync holding everyone to them: a four-player
test needs bigger machines (or one board a PC, once its hand-back is
fixed). Tried and dropped: the boards put back at once (Linked::between,
each board's Snapshots::restore on a thread of its own). On this PC, three
bot players, back to back: putting back 1.79-1.85 ms against 2.64-2.93,
catch-ups over a frame 33-42% against 43-54%, all the same. But over the
internet this PC's gamerun stopped in the three- and four-player cases,
gdb: the heap found damaged as a thread ended (freeing its thread_local
buffers), with threads started for each going back and with threads kept
for the game alike; one after another the same cases passed. Cause not
found; the gain ~1 ms; one after another again. What's left of a going
back is the frames run again (~8 ms each here, three players' boards on
six cores; ~4 on a PC playing alone): the game's own code.

BACK (2026-11-09): the boards put back at once again, by threads kept for
the game (tools::rollback::Crew: one less than the boards, at most the
cores less one; ROLLBACK_SERIAL=1 one after another). The crash was
MinGW's thread_local clean-up (fixed in aa5a6ff); kept threads also leak
nothing (watched_memory's per-thread lists now never freed). Three bot
players on this PC, back to back (rbbot -Seats 3, 6,000 frames): going
back 3.1-3.9 ms against 4.6-5.0 one after another, 0 differences.
Passed: onepc-tests, onepc-net-tests, -LeaverFirst, rbbot, the 13 window
tests and all 12 internet cases (three and four players included, where
it had crashed): 0 hash checks differed on every machine.

### Leaving, and a gone player's board: two fixes (2026-11-11)

- **Leaving a game with rollback kept its rollback on (the macOS crash, issues #8/#9).** After Leave game, the local
  game was started again (`start_games`) with the network game's `tools::rollback::Linked` still set: it pointed at
  the link ring `start_games` had just let go and the session's input table `net_leave` let go next. The local game
  went on taking snapshots through them every frame (seen: a second "rollback:" report when it stopped); on macOS
  locking the gone table's mutex threw "mutex lock failed: Invalid argument". Now `start_games` lets the last
  rollback go first. Proved with the window hosting alone with `--net-rollback 12`, leaving from its menu, playing on:
  one report and the game on to its end, where the old build gave two.
- **A gone player's board, waited for from its gone machine (a frozen window, 30 s a player).** A one-board machine
  whose other players were dropped runs each one's board on from its backup (`replays_`), whole from an agreed frame;
  but the shadow's wait (`come`) asked only the player's machine (`has_board`), which was gone: 30 s for each. Now a
  board run on here from its backup is come once that run is done. Seen in the play test (`window-autoplay-test.ps1`)
  after this PC paused 3-5 s as a whole (every process silent, every player dropping the others).

### Open: "Communication error" at an area's start, 4 cabinets, 2 players (the owner's game, 2026-11-11)

The owner joined a Codespace's private internet game in progress (4 seats, the host gamerun on one board, its player
a bot, no rollback; the owner's window every board, rollback, delay 0, 10 ms away), seat 2 taken at frame 2935. At an
area's start ("FIGHT!!", about frame 19,500) both showed "Communication error!! Please call service staff. (code:
0x... 1)" and froze. Every machine stayed in step (0 hash checks differed), so it is the emulated game's own: its
cabinets disagreed (the check at 0x7425C: each cabinet's frame counter one or two behind its own; "(code: 0x... 1)"
was seen before when a cabinet was loaded from a state a frame late, "Taking a seat in the game" above).
Not reproduced on one PC (2026-11-11), each run past two or three area starts (`0x11BD24`'s bit 4, recorded with
`gamerun --ram-dump 0:11BD20-11BD28@0:N`): a gamerun joiner with rollback (two seeds); the window joining through its
menu, its player coining in and pressing at random, without rollback and with rollback 12, delay 0 and 5 ms each
way. The node check's byte +x05 differences in the owner's log (41 of 17,052 packets) came back only with the window
on rollback (24 of 20,830) and match its frames' settling, not the error: likely the check comparing a guessed run's
packet. Next: the owner's own play recorded (the window's `--record` doesn't cover a network game yet: a network
game's inputs and the host's state kept for a report would let it be run again exactly).

### A network game recorded (2026-11-11)

The window records every network game it plays (`tools/net_record.hpp`): at the first frame it can (after joining,
after a resync) every board's state, as the network F9 save makes it (`LinkedState`, packed with zstd on a thread of
its own: 107 MB to 5-10 MB in about 0.5 s; `write_elsewhere`), into the data folder's `saves/net-game-<time>.state`,
and from that frame each seat's inputs as they settle in the input table, 4 bytes a seat a frame
(`net-game-<time>.inputs`, ~16 KB a minute). The newest 5 kept. Every machine runs the same boards on the same inputs,
so these decide the game: `gamerun --net-replay FILE.inputs` runs it again, every board whole, from the state (its
packed form read too). Proved: the window joining a 4-seat gamerun host (rollback, random presses), 3,000 frames
recorded and replayed: 12,000 of 12,000 RAM hashes the same as the host's. Its cost in play: 16 bytes a frame; the
state's copy once, on the game thread (as a host's at a join); nothing sent, nothing in the build id.

**In a report, locked** (`tools/report_lock.hpp`, the owner's choice): the state is the game's memory, pieces of the
ROM in it, and a report's zip may be posted where anyone can download it. So Report a problem > Save as a zip adds the
newest recording locked to the project owner's public key (Monocypher 4.0.2, third_party/monocypher: X25519 with a key
of the file's own, BLAKE2b, XChaCha20-Poly1305); only the owner's secret key, kept on the owner's PC and never in the
repository, opens it: `gamerun --unlock FILE.locked ... --report-key KEYFILE` (`--make-report-key KEYFILE` makes a
pair). Proved: the window's zip, its two files opened, replayed: 12,000 of 12,000 hashes; another key, one byte
changed, and replacing an existing key file are refused. A report sent to GitHub from the game carries no recording
(issues take text only).

### The made packets' buttons: the check compared a guessed run's (2026-11-11)

The owner's one-board games on a Codespace (and two gamerun bots on one PC, one board each, rollback 12, 5 ms each
way) showed the node check's differences at +x05 (each record's buttons, the word at +0x04) on both sides: ~60 a game
in the window, 136-145 in the local run, every machine in step. Cause: rollback clears the wrong guess
(`forget_guesses_after`) as it goes back, before the frames after it have run again, ~12-60 ms; meanwhile the settled
test (every input in, no wrong guess) called those frames settled, so a real node arriving then (the network thread)
was compared with the made one from the guessed run, and this machine's own nodes of those frames could be sent from
it. Now a frame after the one gone back to isn't settled until the boards are back where they were
(`Linked::redoing`, in the node check's settled test, gamerun's and the window's). The same local run: host 145 to 0,
joiner 136 to 5; rollback's catch-up the same (54-61 ms there: two one-board machines with three side runs each on one
PC). Left: those 5 (+x21-+x2A, a character entry's flags and float, at about packet 20,000), and whether this was the
"Communication error": the made packets with a wrong button were the node check's, not the game's (the game's are
made in the run again), so likely not.

### A made cabinet whose player leaves play: exact (2026-11-11)

The owner's recorded Codespace game (4 cabinets, the window on one board; `net-game-20261111-085956`) run offline
with the host's cabinet made as the window made it (`tools/onepc-diff.ps1 -MadeBoard 0 -NoShadows ... -NoBot -Extra
'--net-replay',NAME.inputs`; `-MadeBoard` is new: one made board, the others whole, so it has its camera and rules;
gamerun's offline made cabinets now take their buttons from the recording) differed first at 30,277, every time
around the host's player timing out and playing on. Each fix from the game's own code, the finder's next difference
further on each time; now board 1 the same in all 9,701 frames (the received-record area aside: below).

- **The player's update writes its record's +0x08 to +0x0D only while the player is in play** (0x55050: the player
  word's bit 0x02 clear, the cabinet's mode -16376(r13) not 3, the player's bit in the players-in-play word at +0x50 of
  the object -16108(r13) points to, 0x111150 in play; else the record keeps them). The made record took them from the
  player's object and the camera every count: the host's heading turned on in its records after its player had gone.
  Made records follow the test now (`make_record`), and link_run's pass over the older records decides it again from
  this board's own record of that count (`players_at_`, now with the players-in-play word): a master's record is made
  a count ahead, before this board has the word of that count.
- **The view bits stay as they were while the player's update doesn't run** (0x5185C runs each player's update only
  with its word at the object's +0x10 + 4k, bit 0: its view test is in it). The made side ran its own view test of its
  player every count (after its tasks, as its drawing's): with the player's object cleared, the test took 0x08/0x10,
  which came back with the player (00000110 sent for 00000100). Now only while the update runs; a count its tasks
  tested nothing keeps the last bits (`own_view`), and a cleared object clears them.
- A player gone sends no view bits (its whole word 0).

Left, and harmless: each new record of a master is first sent with its player's view bits as this board has them,
put right a frame later (its view test of that count isn't run yet: it is a count ahead); the game reads a record two
counts on (the finder over everything else: the same to the end). Tested: the local suites, the 13 window tests, the
play test (5 of 6; the sixth the stall below, the window running no side runs at all).

### Open: one play test out of step in 17 (2026-11-11)

`tools/window-autoplay-test.ps1 -Seed 1` (the window hosting on one board, two gamerun bots): once bot 1's board 1
differed from seat 3's at frame 2640, the window never handing the others back to side runs that run. Then 16 runs
the same (two of them on that same path), and 6 runs of the committed build the same; the failing run's logs were
not kept. Not known whether it is today's change or older.
Seen again (2026-11-11, logs kept): this PC stalled ~3 s as a whole at about frame 2,400 (the window: "gamerun isn't
answering (heard 3001 ms ago)"), the window dropped both bots and ran their boards whole ("its board whole here: on
from here", no side runs, no hand-backs), and bot 2's board 1 then differed from seat 2's. So it is the drop path
after a stall of every process, not the made cabinets: to be found with a forced stall (a test switch holding every
datagram 3 s).

### The safety net: the real packets put in, and why it can't hold (2026-11-11, branch claude/safety-net)

A one-board machine makes the other cabinets' link packets on side runs. Exact over the owner's whole recording since
the fix above, but a side run that one day makes a byte the real cabinet doesn't (an area not tried yet) put that
machine out of step for good. The real ones are here anyway: each machine sends its own board's node (the first 0x900
bytes of each packet) to the others once its frame is settled there (NodeCheck, step 1). So, as NodeCheck's step 3
(written 2026-11-07, off since 11-08), tried again, in the shared set-up now (tools::net_frame::set_up_one_board, the
window's and gamerun's alike; gamerun's own wiring gone), OFF BY DEFAULT (NODE_CORRECT=1), for what the proof showed:

- a made packet about to leave (the ring's on_patch): its real node put in if it has come (NodeCheck::patch);
- a real node that comes after its made one left, and differs: every board back to the frame that one left in (the
  inputs' run_again_from), run again with the real one put in this time;
- every frame kept (Linked::keep_every): a lazy snapshot can be 32 frames back, past the ring's window (12-16
  frames: "too far back to go", out of step);
- only with rollback (without, a real node in or not by then would decide what a frame makes) and not for a
  spectator;
- a real node sent again, different from the one come before (its machine went back and ran that frame again): back
  to where its made one left, to put the new one in (NodeCheck::received, "real ones sent again changed").

The proof (scratchpad spoil-test.ps1; NODE_SPOIL=FRAME[,COUNT]: a made packet spoiled each time it is sent, a byte of
its first record): two gamerun, one board each, rollback, input delay 0, SPIKEOUT_TEST_LATENCY=40, the "two" case
(mash fight from mash-5990.state, one board from 6000); each board's RAM by frame (the last run of each) against a
plain run (two plain runs: the same, frame for frame).
- One packet spoiled, the net off: the joiner's board one frame different (6601), then the same (the game wrote that
  byte again): too weak to tell. The net on: that frame the same.
- 120 packets spoiled (6600-~6670), the net off on the joiner: its board different from 6601 for good, and the
  host's from 6673 (the host's net put the joiner's wrong real nodes in).
- The same, the net on: different from 6678 on both.
- With the real ones sent again changed taken in: held to 6769, then different on both; 1,600 goings back, and one
  "frame 6767 guessed wrong, too far back to go (at 6972)".

Why: a wrong made packet is taken in by this machine's own board in the frames before its real one comes; that board's
real nodes for those frames are then wrong, and the others put them in (they trust a board's own machine). Put right,
it sends them again; the others go back, run again, and their own real nodes change in turn: a chain of corrections,
one network trip each, while the game goes on. Over any real distance the chain falls past the ring's window (12-16
frames) and the machines stay apart. (Very likely the 11-08 failure too.) Holding a machine's own nodes back until the
made packets its frames took in are confirmed doesn't help: each machine's frame then waits on the other's frame a
network trip before, every frame, an ever growing lag.

What could work instead: a difference found treated as out of step, the boards put right from their owners' states at
an agreed frame (as a join takes them), not by rolling back. Not built. Since the made packets are exact on
everything recorded so far, the node check stays a detector (its counts in each game's report).

What it would cost if on: a snapshot every frame on a one-board machine with rollback (lazy ones skipped most).

### Auto delay that tries (2026-11-11, branch claude/smart-auto, uncommitted when written)

The owner: nothing forced, a smarter and real reflection. Measured on this PC the same day (two one-board windows,
delay 0 against 1, close players): the joiner's rollbacks -45%, frames run again -55%, catch-ups over a frame -43%,
over two frames -62%. The old Auto could never choose that: its ceiling was the far player's distance (0 frames here),
and its trigger (over a quarter of the catch-ups late two seconds running) missed games with 1-2 hitches a second.
A guess of the gain from the distance alone would also have been wrong (a fifth of the rollbacks foreseen, nearly half
gone: fewer rollbacks, less work, this machine's own inputs out on time more often).

So, with rollback (tools::DelayTuner::step, the window's and gamerun's alike: the callers' own 3-second wait gone):
- a hitch: a catch-up after going back longer than a frame (Linked::take_catches);
- 1 or more a second over 5 seconds: a frame more tried; 2 seconds to settle, 5 measured; kept only at 70% of the
  hitches before or fewer, else back, and no try for 30 s (doubling each time it didn't help, up to 4 minutes);
- 30 s with under a quarter a second: a frame less tried the same way; back up if the hitches rise past 1.5 times
  what they were (and half a second at least), then no lower for 2 minutes;
- from the distance's half (two at most) up to its frames plus 2. Without rollback: as before.
Unit tests: tests/test_delay.cpp (frequent hitches halved by a frame: kept; a frame that doesn't help: given back,
resting; calm: a frame less; a frame less that brings them back: back up, two minutes; no rollback: the distance's).
Tested (2026-11-11): the unit tests (97), every local suite (17 steps: the window tests, the four matrices, where each
window at 40-110 ms stayed at delay 2, its 7-19 goings back no reason to try), and all 12 internet cases (0 hash checks
different anywhere). Over the internet the tries: this PC 21 (6 kept, 14 given back as no better, 1 lower tried), the UK
Codespace 13 (1 kept, 11 given back): on the small, busy Codespaces most tries didn't bring the hitches down enough, and
were given back after 7 s rather than left in.

### Smarter guesses: measured first (2026-11-11, branch claude/smart-auto)

tools/input_guess.hpp (learned run lengths: each button's runs of a player, held only while its runs as long as
this one more often than not go on) and tools/guess-study.cpp (a recording's seats played as if L frames late, the
game's rollback, frames wrong and run again against "held last"). Not in the game: measured first. No recording of a
person playing on this PC yet (the five net-game recordings in the data folder are coins and starts; the owner's game
of 08:59 was rotated out): the owner to record a few minutes of a fight.

**Measured on players' recordings (2026-11-15):** 1,009 recordings the reports brought (2,894 seats with a player
pressing, 177.5 million board frames). The learned run lengths guess wrong MORE often than "held last" at every
distance: +6.8% at 2 frames late (~35 ms), +10.4% at 6, +12.7% at 9, +18.0% at 17 (~300 ms). Held last is wrong once
for each change of the inputs (7.8% of a pressing player's frames), each costing the frames late run again. Where the
changes are (per button, presses and how long they were held): beat 22% of all changes (its presses 22% 1-3 frames,
69% 4-8, 8% 9-30), the stick's four directions 51% (mostly held 9 frames or more), charge 13%, shift 9%, jump 4%. A
tap's release is the only change a rule could see coming, and beat's spread over 1-8 frames leaves its exact frame a
guess: a wrong one costs a going back as held last's does, and a release guessed too soon on a long hold one more.
Kept: held last (tools/input_guess.hpp stays out of the game). What helps more: fewer frames late (time sync, input
delay) and cheaper goings back.

## The boards' meetings (2026-11-22, every board)

Every board on a PC (Mode B, gamerun --parallel) runs on its own thread, and they meet every 8 display lines
(tools::Turns::pass, 53 times a frame; the last to come puts the link's packets on). Profiled with every thread
sampled (gamerun --host-profile FILE@US:all; the file's head gives each thread's samples and how many were in this
program, the rest named library+offset): four boards from power-on, each board's thread was in our own code only
~38% of the time, the rest asleep in ntdll at the meetings; a frame took 4.3 ms of wall time for ~2.2 ms of each
board's work. Waking a sleeping thread costs more than most of those waits.

Now a board spins at a meeting (the pause instruction, up to 30 us) before it sleeps; where it meets, in what order,
and the packets' exchange are as before, so nothing the game sees changes. Only where there are at least as many
cores as boards, and only boards running their frames with every board here (Turns::pass's `spin`): on one board the
other cabinets' stand-ins wait most of a frame for the staying board, and spinning there, or the staying board
spinning for them, took CPU from the side runs' workers (two players: own work 4.33-4.47 ms a frame without, 4.43-5.2
with). SPIKEOUT_BARRIER_SPIN_US=N sets it, 0 as before. Measured on the i7-8700K, four boards, 3,500 frames
(Z:\Emu\tmp\eb-spin.ps1, eb-rerun.ps1):

| | spin 0 (before) | 20-30 us |
|---|---|---|
| wall time, 3,500 frames | 13.2-14.7 s | 7.7-8.8 s |
| going back 3 every 13: frames run again a second | 274-280 | 459-540 |
| process CPU | 29-31 s | 24-26 s |

Held to fewer cores (process affinity, one logical CPU of each physical core; Z:\Emu\tmp\eb-cores.ps1): 4 cores,
16.1 s -> 7.5 s, frames run again 261 -> 400 a second; 6 cores, 12.3 s -> 7.1 s, 270 -> 528.

Each board's RAM every frame the same with spin 0, 20 and 50 (14,000 hashes); rollback-test 0 differed.

Tried and not taken: meeting less often (--slice 16 to 384, Z:\Emu\tmp\eb-slice.ps1): the game reads the link once a
frame (link_frame), but our network boards' firmware, run by cycles, sees the packets' timing at the link's start:
each board's RAM differs from frames 307-316, and with the spin in it gained at most ~10% (384 lines: 4x slower).
Not built: skipping, in a going back, the frames other boards would run the same (a wrong guess reaches them two
counts later: the records are read by count - 2). The boards run again in parallel, so the wall time is the board
whose player was guessed wrong running every frame: skipping the others saves CPU, not time, even held to 4 cores.

Not changed:
the meetings themselves (fewer would move the link's packets: other output) and the wait for the slowest board in
each slice. Arcade link mode (one cabinet a PC, no other boards in the program) never waits there.

## One board measured as played (2026-11-22)

gamerun processes on one PC joined over localhost, at the arcade's speed (--pace), input delay 2, no rollback (a LAN
game), from the suites' states (Z:\Emu\tmp\ob-net.ps1; GAMERUN_RB_PROFILE=1 for each machine's own work a frame):

| | own work a frame, every board | one board, others on side runs |
|---|---|---|
| two players (mash-5990, 2,000 frames) | 2.9-3.0 ms | 5.2-5.9 ms (side runs on this thread 0.8, their network boards 0.4-0.5, waiting for the worker 0.3-0.4, handing it jobs 0.3) |
| four players (four-8000, seat 3's coin) | 4.1-4.3 ms | 9.9-15.8 ms (four machines' boards and 12 workers on one 12-thread PC: not a fair number) |

So one board, on a PC with cores to spare, is still more work than every board; it is there for machines without them.

**The room standing still at a coin (FIXED).** The four-player run stood still 78 s at frame 8633-8634, every seat,
3 of 3 runs, and the same with builds from before today's changes (2026-11-18, -20): the 11-11 "board-state request
lost". At seat 3's coin every machine on one board wants a shadow of every other cabinet, each at its own frame (8627,
8630, 8631). A machine answers with "my backup of that frame" (board_by_backup), its backup taken just before
(backup_now). But backup_now holds a machine's backup back while its last to it is still on its way (issue 30's slow
lines), and three backups in four frames are: the asker got the answer without the backup, "board N's backup of frame
F not here", no shadow, and the others waited for its inputs. Now the seats an answer is for (backup_now's `must`) are
always sent that backup (all the changes since the last they had, after it on the same reliable channel); a backup
already taken that frame, held from one of them, is sent to it then. Two runs since: no stand-still (longest gap 0.2-
0.36 s, the shadows loading), 0 hash checks or packets differed. gamerun and the window share the code
(tools/net_frame.hpp).

## A late joiner on one board going out of step at a hand-back (FIXED 2026-11-22)

Repro: build/t-i22/issue22.ps1 -JoinerOne -NoHistory (a room of three on every board from issue 22's frame-99,000
state, a fourth player joining late on one board, bots playing, rollback 12; -After 9000). Before: the joiner's own
board went out of step 5-90 frames after it handed the other cabinets back to side runs, in most runs (made packets
wrong by the thousand). Five causes, each found from the made packets against the real ones (tools::NodeCheck: its
offsets are the network board's, each word's bytes reversed) and the decompile's link (asm/link-study.md):

1. A hand-back while the joiner still caught up: its own cabinet not yet in the game, its records an empty cabinet's
   (link_record_idle clears them), which a made record's body is copied from. Now no hand-back until this machine's
   seat is its own (one_board Settings::seated: Session::seated and seat_from; its cabinet in the link's players too).
2. Each cabinet's own bytes of every character's entry (sync_check_build 0x74808: +4..+7 the low bytes of +0x3F02,
   +0x3F22, +0x34A0, +0x34FC; rob_create 0x1E3D8 clears only 0x3F00 of a character's 0x4000 bytes): +0x3F02, +0x3F22
   and +0x34FC are a cabinet's own variables now (remote::kCharacterOwn), and a made record takes them as the remote's
   last link run's checks wrote them (the link copies its record out first, then sync_check_build fills the entries
   for the next count: Remote::entry_own), or from the shadow's working record at a hand-back.
3. The made record's character entries (+0x14..+0xA3) from this board's for that count (Cabinets::entries_at_, noted
   at every meeting): a side run's working record had whichever this board's last link left, a count off at times.
4. Parts of a record the game writes only on events (+0x0E/+0x0F, +0xA4..+0xD3): each cabinet's own past, kept from
   the remote's last record unless this board's changed them this count. (Not +0x100 on: the link writes those every
   count; tried and wrong at once.)
5. A hand-back coming from the shadow's thread after this board's flow of the cabinet's next count: that count then
   ran later in a batch without its tasks (no camera update, no view tests), its camera a count behind from there.
   This board's world is kept at that flow for any cabinet (as it was for a master's only) and the count caught up on
   it when the hand-back comes. Also: the header's game bytes (game_at) seeded from the shadow at a hand-back.

After: 4 of 4 runs in step through two hand-backs each (29-96 made packets differing briefly, the joiner's own
player's entry for a few frames; none read wrong). Tests: OWN_LOG=1 (a made entry's own bytes against the record's),
HANDBACK_LOG=1 (what a hand-back starts its side runs from), ONEBOARD_OWN_LOG=FROM-TO (each side run's camera).

## One board's own work: tried and not taken (2026-11-23)

A one-board machine's own work, two players over localhost: ~4.3-4.5 ms a frame on side runs against ~3.0-3.5 with
every board whole (side runs here ~0.6, the others' network boards ~0.3-0.4, waiting for the worker ~0.2-0.3, handing
it jobs ~0.3). The profile (--host-profile :all) is flat; its biggest names were MinGW's clock_gettime (~7% of the
program's samples: steady_clock::now() around side runs and meetings) and CommBoard::host_view (3%, the comm RAM read a
byte at a time). Tried: a cheap clock (QueryPerformanceCounter straight) and a comm RAM word path (the part and table
worked out once a word). In-process (onepc four-seat, three runs each, alternating): 32.5-34.4 s before, 33.0-35.6 s
after: no gain, both taken back out.

## Empty seats and joins on one board (FIXED 2026-11-22/23)

Repros: Z:\Emu\tmp\check6a.ps1 -RoomSeats 4 -Seats 3 (three one-board machines in a four-seat room, bots, rollback) and
build/t-i22/issue22.ps1 -OthersOne -JoinerOne -NoHistory -Before 2 (a room on one board, two early players joining one
at a time, then a late one into the last empty seat).

- An empty seat kept one board from ever handing back: its cabinet stays in attract, and the calm rule wanted every
  cabinet run whole in the game's mode. 0 hand-backs in 9,000 frames (every board on every machine all game). Now an
  open seat (Session::SeatView::State::open, or joining: its player still catching up) is left out of that test, and its
  own cabinet is never handed back (run whole: one_board Settings::seat_open). After: 4 hand-backs each, in step.
  The cost, a whole board for the empty cabinet on each machine, is left for later (memory note).
- A player joining a seat whose cabinet was on side runs on the host never got the game: the host, to send every
  board's state, asked that seat's machine (the joiner itself) for it. Kept whole now (above), never asked.
- The room stood 30 s at joins: a request for a frame the asked machine had already passed was dropped without a word,
  and the asker waited wait_board's 30 s. It also deadlocked: the asked machine, 30+ frames ahead, stood waiting for
  the asker's inputs while the asker stood waiting for the answer. Now a request for a frame gone by is answered at
  once, from the network side (NetPlay's board_wanted callback, through the backups' sender), with 8 bytes: that
  machine's frame now. Any build takes fewer than 16 bytes as no state (one_board::unpack_remote); this build asks
  again past that frame (NetPlay::ask_at, kAskMargin 20), so the next request lands. Before: 30 s stand-stills in 2 of
  2 runs; after: none (the longest wait 0.2-0.4 s, one run 5 s for a joiner taken anyway at 0.75x speed).

## Joins, big transfers and the link: the round of 2026-11-23/24

Five open items from the one-board work, then the pacing they showed up, then what the players' reports and the
report games showed. Every claim below was proved by hashes (0 checks differed), the one-board suites, the internet
cases or the report replays, as each says.

**The node check's unpaired packets (item 5).** The made-vs-real check counted as unpaired the packets of seats no
machine sends for (an empty seat, a seat still joining, frames before a seat's frame, a machine's own catch-up):
those count as "unsent" now (tools/node_check.hpp `seats_joining`, `seat_taken`), and a packet made twice is counted
once. The host's unpaired count went from thousands to 8 and 1.

**A shadow that never handed back (item 2).** A shadow now hands back once its count reaches its stop (`count >=
stop`, one_board.hpp), not only when it equals it: a shadow whose count passed its stop by a frame (a late load) ran
whole for good.

**The cabinets' handshake on side runs (item 1).** The game's handshake (0x6F434, mode 5 of the mode dispatch: a
room waiting for every cabinet) reads the other nodes through this cabinet's node table and header (+0x14). Run on
the side for another cabinet it read this machine's own. Two hooks (0x6F434 in, 0x6F504 out:
remote_cabinet.hpp `handshake_hook`) put that cabinet's own table and headers in for the handshake and back after;
0x140113 (mask 0x01), 0x140114-17 and 0x10009C are kept per cabinet. The JIT's translator version is
"spikeout-jit 3" (the hooks are in the code).

**The joiner's own first backup (item 3, redone).** A one-board machine keeps a copy of every other board, which the
board's machine then updates with changes. For a joiner those copies have to be of one exact frame on every machine:
- The seat's frame S is a multiple of 32 (Session `kSeatFrameEvery`), which rollback always keeps.
- Each machine copies each other board at S: at the end of S if S is final (all inputs in, none guessed wrong), else
  read out of rollback once it is (`rollback::Linked::state_at`, `settled`). Ring counts are noted every 32 frames.
- The joiner takes its own first backup at S the same way, sent to nobody: everyone already has S.
  First the joiner waited at S for every input of S (the others' inputs, ~13 frames away), a ~220 ms stand-still at
  its first frame of play in the internet tests; now it reads S out of rollback once final
  (`m3::Snapshots::adopt`, `backup::Maker::adopt`).
- A copy not had 300 frames after S: the whole backup asked for, as before.
Measured on one-board joins: 36 copies at S, 0 fallbacks, 0 changes refused; the joiner's own taken at S or read out
of rollback 1-2 frames later, both accepted everywhere.

**A joiner's every-board state from several players (item 4).** Every player running every board can take the same
state at the same frame, so each sends part of it and the host's upload isn't the join's limit. The host asks its
helpers (kShareAt, also as datagrams) to take every board's state at its frame + 45; the state is cut into chunks per
board (1 MB), each board's chunks packed against board 0's at the same place (zstd's prefix: 7.4-11.9 MB, 6-12%
more than the whole state packed at once); the host sends a plan (each chunk's place, reference, hash, size, sender),
each sender its chunks, a helper whose chunk differs from the plan's hash says so (kShareCant) and the host sends it;
the joiner asks the host for a quiet helper's chunks after 5 s. `SPIKEOUT_NO_SHARE=1`: the host alone, as before.
Measured on 2 MB/s test lines (A/B, alternating): the 3rd player 4.7-5.0 s from joining to the state against
6.5-8.0 s from the host alone; the 4th 4.1 s against 6.3-7.7 s (on this PC: 5 processes, the 4th's runs overloaded).

**The pace of big transfers.** Measuring item 4 showed every big transfer (join states, one-board backups,
spectators) running at a third of the line:
- An acknowledgement named only 64 pieces past the first gap, with 256 in flight: one lost piece had the rest sent
  again and counted lost, the pace halved. It names the whole window now (`Reliable::Sack`, kProtocol 4).
- On a full line the pace now drops to 0.75 of what the receiver said it had over the last second, never below
  half (a second only partly busy says little of the line: cut to 0.75 of it, a one-board room's shadows came 6 s
  late); with too little through to tell, it halves as before (`SPIKEOUT_PACE_EASE` for tests).
- A pace is cut only when we fill the line (something waited for it this turn, 16+ pieces sent), and goes back to
  its start when idle: a helper's limit had sunk to 48 KB/s while it sent only inputs.
- A turn of the network loop reads for at most ~10 ms: a joiner taking a state from two senders read for seconds,
  acknowledged nothing, and both senders' windows stood full. The socket's buffers: 4 MB in, 1 MB out.
Host alone, 2 MB/s with 0.5% loss: 10.1 s from joining to the state before, ~6 s after. One-board rooms with backups
during play: no more frames waiting for inputs than before (old pacing 38/52, 0.75 50, 0.5 61/85 over two runs).
`SPIKEOUT_PACE_LOG=1` logs each channel's pace, a long network turn and a slow message.

**A capture that never finished.** A rollback over the frame every board's state is taken at had a board save
twice, "5 of 4 saved": the ring's cut was never taken and every later join waited for good. A board is counted once
now (gamerun and the window). A capture not finished a second past its frame is logged with what it waits for, and
a wait for inputs over 5 s is logged every 5 s (tools/input_table.hpp).

**The players' reports (497 fetched 2026-11-24, nearly all preview7).** Crashes: 25 of 29 are the JIT's constants
out of reach (fixed on main, 62dae7a, not released). Communication error: 20 reports, 13 new report games (below).
Node 164, slow 131, stall 101, desync 32, hang 16, join 4.

**Report games: the count-matched link proven on real failures (docs/fidelity.md, "The link's table by the
counts").** A replay counts only while it still follows its recording (its RAM checks): on another link it differs
from early on, and an error far later, or none, is close to chance (changes first tried on such replays, 2026-11-24, were
judged again on exact replays below). 8 of the 13 new Communication-error report games replay exactly on preview7's link to the
error at the reported frame; from each one's state 600 frames before, preview7's link shows the error again in all 8,
the count-matched link in 4 (a table shown as soon as it is whole stopped 3 more but parted one-board machines from
the others: not taken, docs/fidelity.md). 2 more come from a joiner whose state already held the room's
error (the cabinets' counts and modes already apart in it): nothing after the state can change them. For those, a
joiner that sees the game's Communication error within 600 frames of its join now asks the host for a report of its
own (Session::ask_report, kWantReport; "comm-error-room"), with the host's recording from the game's start, the room's
history before the error. `GAMERUN_TEST_ASK_REPORT=1` tests it.

**Open.** A one-board room stood still once after a hand-back (the joiner stopped at frame ~106,250; not seen again
in 13 runs, now logged). An oneboard-rb internet run had 273 ms gaps: rollback re-running every board while the
machine still ran them whole "until the game is calm" (~50 s after the set-up), the hand-back sooner the cure (the
slow-player plan's step 5, docs/slow-players.md).

## Plan

1. Single board, single player (milestones 1–4).
2. Run two boards in one process with a virtual link → local 2-player.
   This proves the link emulation without any networking. **Done in
   `gamerun --boards N`** (2–4, `m3::LinkRing`; one thread per board,
   taking turns every `--slice` lines, the same every run; `--parallel`
   runs them at once, still the same every run, measured above). Still to do:
   the window frontend (one window or split screen per player, inputs per
   board).
3. Save states for all boards. **Done** (2026-10-25: `gamerun --boards N
   --save-state` / `--load-state`, one file for all the boards and the
   packets on their way; resumed, the same bytes as a run straight on).
4. Mode B, delay-based, on a local network (LAN or a device's hotspot, no
   internet): every PC runs every board, only inputs go over the network,
   each player's sent a couple of frames ahead (17.4 ms a frame), a frame
   held only when one is missing.
   - Each board takes its inputs from a table by frame. **Done in
     `gamerun`** (2026-10-25, `tools::InputTable`: each board's inputs set
     at the end of a frame for the next, as recordings keep them; a frame
     not yet set is waited for). `--input-delay N` sets them N frames on,
     as delay-based play will. With no delay, runs are the same as before
     it: one board and two linked boards with `--press`, the same reports
     and the same sound, byte for byte. The window takes it with network
     play.
   - **Done** (2026-10-25), with the internet lobby too: see "Session
     model" above (seats, start, inputs, checks, drops, LAN discovery, the
     lobby, the window, and how it was proven). Still to do: deploying the
     lobby, play between two networks, input delay adjusted during play,
     resync, rejoining, spectators.
5. Mode B with rollback, online, on top of 4: every board saved each frame
   (pages written only), re-run when a guess was wrong.
6. Mode A, if wanted for weak devices on a wired LAN.

## The game list: each game's stage and area (2026-11-12)

The owner's idea: the lobby's list shows which stage a game is in. The host's shown board reads, once a second at a
frame's end (tools/spikeout.cpp, stage_of and area_of), the game's mode (0x10400A: 7 playing) and its stage id
(0x10402C: 7 stage 1 and the attract, 3 stage 2, 6 the shipyard and 4 another of stage 3's routes, 5 the final stage;
found across the bot's run to the end, constant within each stage and changing only between them), and its area: the
script the area task runs (0x11BA90) looked up in the game's area table (0xA1D24, 8 bytes an area: set-up script,
script). The areas the bot's run went through were each seen in a screenshot and named (area_name; the full clear's
chapters, docs/bot.md): Spiker's Base 75, To the Docks 86, Docks 87, Diesel Town 4, 6, 1, Warehouse 2, Industrial Zone
5, 9, Shipyard 74, 77, 78, 79, 81, Hedge Maze 29, Outside the Opera House 30, Reception Hall 49, Theater 51, Reaper Gang
52, Mikhail 53. Story scenes (88), between areas (36), the route's choice (84) and routes the bot never took: the stage
alone. 0x187717 looked like a stage count at first but isn't (a branch run read 0 deep in the game).

The host sends both to the lobby (update {stage, area}, only when they change) and in its LAN beacon (two bytes after
the watchers: Session::set_stage, GameInfo::stage and area; older beacons have none, read as 0); the lobby keeps them
and lists them (lobby/src/index.js; older games ignore them). The Join list shows "Stage 2 · Warehouse" for a game in
progress ("playing" from an older host) and is made again every 3 s while open, the lobby asked every 10 s without
waiting (join_refreshing). Each network game's numbers list the areas and raw stage ids it went through (areas,
stage_ids), so the reports say which unnamed areas players reach. Cost: ~130 RAM reads a second on the host's shown
board; nothing in the game or what the machines exchange in play changes. Tested: two windows on this PC, the joiner's
list left open, its row went from "Stage 1" to "Stage 1 · Spiker's Base" by itself.

## Joining a long game: the whole history, the cabinet's frame, one board's empty cabinets (issue 22, 2026-11-13, 0.1.0-preview5.1)

Issue 22 (room F5XD6C, four players in Hong Kong and Macau, 29 minutes in, Stage 3): LINDA left, KKW joined, the whole
room stood still 16 s, then the host saw the game's "Communication error". Ten problem bundles from five PCs of the
room (1369-1390; matched by the players' names in the logs) told it; nothing covers the Communication error itself (every
bundle ends at frame 101,474, during the freeze), so it stays open.

**The whole history (the cause).** A joiner's input streams began unknown (Stream::next() 0), so it told the others it
needed every seat from frame 0, and each sent its whole game since frame 1 (send_inputs: from = max(acks, first)), 64
frames a seat a datagram, the next only after the joiner's acknowledgement: ~64 frames a round trip. Its game, at the
host's state (frame 100,246 for KKW), waited until all 100,000 frames had come (~22 s at 18 ms; KKW's timeline: frame
75,712 after 16 s). Then CatchUp, after 10 s with no input past the state, took the cabinet anyway; the host gave it from
its own frame, 101,461, and every machine waited for KKW's inputs there while KKW still received the history. In all
reports to 2026-11-13: 82 of 236 joins in progress hit (median 16.7 s to catch up, worst 340 s; 42 of them 50,000+
frames in); 2026-11-12's "joiner catching up toward a wrong target" and most of its "room stands still 10 s at a take"
were this. Fixed (src/net/session.cpp, the joiner only): no inputs kept before this machine's game has started
(they come before a joiner has read that it joined in progress, and come again, unacknowledged); until the host's
state is here a joiner asks for none (acks kNothingYet: a sender's max(ack, first) is past all it has); with the state
(frame S) every seat's stream starts at S (anything older dropped) and is asked for from there. A joiner a game 29
minutes in now gets a few seconds of inputs, not 29 minutes. CatchUp (tools/net_frame.hpp) never takes the cabinet
before an input past the state has come (it couldn't run those frames; the others would only wait).

**The cabinet's frame (option 1, the owner's choice).** A joiner not caught up after 5 s took its cabinet "anyway" from
the host's frame, hundreds of frames ahead of it, and every machine stood still while it ran them (~4 s at 1.3x).
Now CatchUp measures its speed by frames run (not by the gap: the inputs of the seconds the state was on its way pour
in, so the gap grew while it gained, the old test's "not gaining") and, faster than the game by 5% or more, asks for
its cabinet from where it will meet the room, a second's margin (Session::take_seat(at), kTake carries the frame; the
host takes it if later than its own choice, a minute ahead at most, kTakeAheadMost; an older host ignores the extra
bytes). The room plays on, the joiner's character idle meanwhile; its player watches the game run fast a little longer.
The reports' catch-ups (221): 81% 3x or faster (seated within 5 s, as before), 13% 1.5-3x, 1% 1.05-1.5x, 5% under
1.05x. Those last still take the cabinet anyway and the others wait (UNDECIDED, the owner: slow the room a little, the
player watching, or as now; to look at which PCs first).
The meeting worked out by the authority too (2026-11-14, the final matrix): the room still stood 0.6-1.4 s at an early
player's cabinet (every board, 4th player's case: the host at frame 100,911, 12 frames past the agreed 100,899). The
joiner's guess is from the others' inputs it has, still behind the room while those sent as the state was on its way
come in, so the room was further on than it thought and got to the frame first. Now kTake also carries the joiner's
frame and speed (Session::take_seat(at, frame, rate), moved on by its speed when asked again), and the authority works
the meeting out from its own frame, taking the later of that and the joiner's guess. Its margin: the time needed half
again and a second (with a tenth, a joiner measured at 1.69x averaged ~1.4x after, the other early player catching up
on the same PC: the host waited 1.4 s at 100,929, 12 frames past the frame worked out, 100,917). A meeting over a
minute off was handed over at the minute (kTakeAheadMost) and the room stood there 4.3 s for the joiner: now the
authority says not yet ("seat N's meeting too far off yet") and the joiner asks again 2 s later, and a joiner asks
only for a meeting 20 s off at most by its own sum (CatchUp::kMeetMost, 60 before). Timed (GAMERUN_NET_TIMES, gamerun's
"at our cabinet's frame" line): a joiner measured at 1.51x ran on at 1.36x after asking, alone on the PC; at 1.63x, with
the other early player catching up on the same PC, 1.19x (the room waited 1.6 s: the test's PC, five machines on six
cores). The window drew the game again from the ask (its 3D, at the render scale, and the 2D), slower still: now the
loading screen stays ("Taking your cabinet") and nothing is drawn until the cabinet's frame (the owner's idea: the
game shown once it's ours), also while the authority's answer is on its way (Session::seat_pending,
tools::net_frame::behind_own_seat; the window's shared.to_seat; Auto's timing leaves those frames out, gamerun too).
(not gaining on it after all: a minute ahead, nobody waits). It logs each ask ("seat N asks for its cabinet from frame
A, at frame F, R x; we're at H: from X").

**One board's empty cabinets (fix 1).** A one-board host with an empty cabinet stood still for good at its hand-back to
side runs (frame 100,294 in issue 22's state; every one-board room test, 5 of 5, before; the join only showed it, the
host can't make a state then): its side runs read the empty cabinet's next frame's inputs, which the host itself fills
only as far as its own, set at the end of that frame with input delay 0 (gdb on the host: the staying board in
InputTable::wait from a side run; ONEBOARD_WAIT_LOG=1 named it: seat 2 frame 100,295, the table to 100,294). The tests
before never had an empty cabinet on one board. Now the authority fills empty cabinets kOpenAhead (8) frames past its
own (safe: none whatever comes; a player taking one gets it past what was filled).

**A leave froze the room (fix 2).** In every test a player leaving with its goodbye stood the room still 7-46 s
(today's code the same). Three causes, found with timestamps (gamerun GAMERUN_NET_TIMES=1) and a new log line:
- gamerun's --net-leave-at, on every board too, told a parting, sent its board's state and waited up to 30 s for its
  whole reliable queue (hundreds of backup pieces, tools/board_backup.hpp, every 2 s to every player) before its
  goodbye, its game stopped meanwhile. The window does that only on one board (parting(), 3 s at most); on every board
  it leaves at once (net_leave). gamerun now does the same (Machine::leave_plain; one board: 3 s at most, as the window).
- Session::leave sent the whole reliable queue again three times, filling a slow upload just as its goodbye's
  datagrams went out (lost behind it, as a full router drops them), and the others, still hearing those pieces, never
  took it for gone. Now a leaving player sends its goodbye's datagram, then again every 60 ms for 0.3 s, and nothing
  else; a goodbye lost, it's silent and dropped in kDropInGame (3 s). (The relay's allocation given back after them.)
- The drop asked the others how far they had the player's inputs once, and waited for every present player's answer:
  one who joined after the question, or whose answer was lost, held it for good. Now those who haven't answered are
  asked again each second, and the wait is logged ("seat N's drop waits: no answer yet from seat ...").
The leave alone (issue 22's state, two players, the player leaving 30 s in): today's code 6.8-11.8 s; now 0 ms (the
goodbye at 30.042 s, the cabinet idle the same millisecond, 1,619 reliable pieces left unsent).
Found by the suite after (2026-11-14, onepc-net-tests leave and leave3, now and then): a one-board player leaving sends
its board's whole state first (5.4 MB packed, paced on the reliable channel) and waited for it 3 s at most; before,
whatever was left went on being sent after leaving, now nothing is, and the others, dropping it at its goodbye, never
had its board whole: the next joiner of that seat waited for good ("every board whole here first", the leaver's
machine asked for ever). Now the wait is 10 s at most (gamerun and the window's parting(); gamerun logs "our state's
sending done in N s"). Proved with every machine's uplink at 1 MB/s (SPIKEOUT_TEST_LINK=1000,0): the 3 s wait failed
leave, the 10 s one passed (4.83 s to send). Open: on an uplink slower than ~0.5 MB/s the state still takes over 10 s;
the others should then fall back to the player's last backup (as for a player gone without a parting), not tried.

**A dropped player's seat taken, the "taken" heard late (fix 3, issue 24's tests).** Issue 24's room (recording
2213, from power-on to 101,765, its joiner's 2214 the same byte for byte over 2,833 frames; its state not uploaded, so
issue 22's state with 2213's history: a history is only sent, never run) went out of sync once in eight runs: one
machine's copy of the seat a slow joiner took, just after its player (HIN) had left. Every machine holds a dropped
seat's inputs at none from the drop on (InputTable::hold_from: settled, never waited for nor guessed), and the
authority's "taken from frame X" ends the hold (hold_until). X is the authority's frame + ~16 for a cabinet taken
anyway; a machine that hears it after it has run past X (the message behind others on the reliable channel: 0.34 s
in the run that broke) ran the new player's first frames as none, and when the player's own came nothing compared
them: its board stayed out of step until a whole state put it back (30 s, the room standing 15.7 s for it). Proved:
SPIKEOUT_TEST_TAKEN_LATE_MS=600 on one machine, the joiner slow (SPIKEOUT_TEST_CATCHUP_MS, taken anyway) and its coin
and start at once (gamerun GAMERUN_PRESS_AT_SEAT=1; a player not yet in the game changes it only by those), the new
log line "inputs: board N's hold cut at frame X, frames to Y already read as held" each time (17-18 frames): the old
way (INPUTS_HOLD_OLD=1) out of sync twice in two (40 and 7-8 hash checks), the fix in step twice in two (0 on every
machine). The fix (tools/input_table.hpp, the window's and gamerun's table): the furthest frame read as held is kept,
and at hold_until the frames from X so read are guesses of the held inputs (checked as the player's come, gone back
for if they differ) and any set already that differ are wrong at once. Not from this hotfix: the hold and its end
are as old as drops (rare: the player taken anyway, the message later than ~16 frames, and a coin or start in them);
a "taken" later than rollback's kept frames (~40) still can't be gone back for (the out-of-step state then, as now).
Without rollback (delay-based, LAN) the frames can't be run again either: there the cure would be the hold ending at
X before it's run, not tried.

**The Communication error: not reproduced.** gamerun --watch-text and the window's SPIKEOUT_TEST_WATCH_TEXT (one reader,
tools::tile_text_row: the system font's tiles 0x20-0x7E on the four layers; proven on the link screen's "THIS IS MASTER
SITE") watched every machine's screens in issue 22's sequence: its room from frame 99,000 with its history, two players
there all along, one leaving, a late player joining at Stage 3's start; gamerun and windows (a window hosting from the
state: SPIKEOUT_TEST_NET_STATE, SPIKEOUT_TEST_NET_HISTORY; a window joining by the room's code), a far player through
the relay (95 ms each way, SPIKEOUT_TEST_RELAY_ONLY), today's code (the freeze) and the hotfix: never. Release 6
saves a bundle when it shows.

**Tests (build/t-i22, not committed).** gamerun --net-history FILE.inputs@FRAME (the host's input history preloaded from
a recording: a room as long as a report's without playing it; Session::preload_history), started from issue 22's own
game at frame 99,000 (its host's recording replayed; below) with bots on every machine, latencies near the report's
(SPIKEOUT_TEST_LATENCY 8/9/2/10 ms a machine), uplinks 2 MB/s with 0.5% loss (SPIKEOUT_TEST_LINK), the late join 90 s
in (issue22.ps1). Today's code first, each must show the problem:

| The late player | Today's code | History fix | + option 1 | + fix 1 | Final (all of the above) |
|---|---|---|---|---|---|
| #2 | stuck, never played | 2 ms | 1 ms | | 25 ms |
| #3 | room stood 35-70 s | 2.1 s | 33 ms | | 55 ms |
| #4 (issue 22's) | 46-74 s | 4.4 s | 0.6 s | 0.16 s | 0.15 s |
| all one board | stood for good | for good | for good | plays through (8-12 s holds) | a joiner into an empty seat never gets in (open) |
| room on one board | stood for good | for good | for good | plays through, out of sync | the same (open) |
| one-board joiner | 53-74 s | out of sync | 4.5 s (1.02x) | 12-13 s (0.94x: undecided case) | 39 ms |

(the longest any machine waited for inputs; every run 0 hash checks differed but those noted). The final column's
early players join one at a time, each in its seat before the next comes (two catching up at once on this one PC
halved each other's speed: GAMERUN_CATCH_LOG's seconds showed one at 1.6-1.7x falling to ~1.0x as the other began,
a test's artefact, each player having their own PC; alone, a joiner kept 1.9-2.0x from its ask to its cabinet).
"For good" on one board before fix 1; after it, the one-board rooms' holds there were this PC running four one-board
machines (21 frames a second for all); the same case over the internet (three machines) held 0.22 s at most. Also the realistic run:
a room played 29 minutes from power-on with bots, the 4th player joining at 87,769 on today's code: it caught up from
"the others at 19,585", waited 50 s, the room stood 22-31 s, as issue 22.

**Found on the way.** gamerun --net-replay never wrote the boards' link role (0x10019E, written over the first 3,000
frames in play): a host's recording (from frame 3) replayed as four games alone; now written (a joiner's, from later,
was right). With it, issue 22's host's recording replayed to 101,460: its per-board lines (now printed by the replay
every 3,600 frames, as the window logs them) the same as the host's log, 110 of 112, the other 2 only a guessed button
printed live; no Communication error up to the freeze. gamerun runs a joiner from the host's state even with
--load-state (there it only names the room's state for the build id; it ran from its own file before, a test's joiner
out of step once inputs started at the state's frame). --net-history also on a joiner (the room's players there all
along). The test steps shared with the window (gamerun = window): tools::net_record::build_with_state and
history_frames, tools::tile_text_row. tools/internet-tests.sh sends a Codespace the changed sources as one archive (one
gh codespace cp a file took ~15 minutes) and gives its build 15 minutes (cs()'s 3 left a run waiting on an ssh for good).
tools/fetch-reports.ps1 fetches 16 at a time (curl --parallel), its progress bar off, -Only problems|inputs|stats.
gamerun's joins logged: "at our cabinet's frame F, the others' inputs to X; since the ask Rx" (a joiner late at its
cabinet shows X past F), GAMERUN_CATCH_LOG=1 its frames a second each second to there (catching up / asked / to its
cabinet), GAMERUN_ROLLBACK_AT_SEAT=1 rollback only from the cabinet's frame (measured: not the slowdown's cause).

**Open, not fixed here:**
- The Communication error after issue 22's (and issue 24's) freeze: not reproduced (above); release 6 saves a bundle
  when it shows (the owner).
- Issue 23 (a joiner's host gone silent ~10 s in, twice, 3 ms apart but "direct", 57 sends failed): most likely two
  PCs on one home network meeting through the lobby, their router's loop-back route failing; not a game bug as far as
  one side's log shows. Logging each link's address kind and the sends' error codes would settle it.
- One board, a joiner's hand-back to side runs while catching up: out of step (made packets differ from the real
  ones); today's code the same (control runs, 21/52 hash checks both). The side runs' family (above, 2026-11-06/07);
  quick repro now: issue22.ps1 -JoinerOne -NoHistory, ~3 minutes.
- All one board: once (of two runs with fix 1) the room stood at the frame a one-board joiner's cabinet began
  (103,262); not found yet.
- One board, a player joining an empty seat in play never gets the game (found 2026-11-14, the early players joining
  one at a time): an empty cabinet has no machine running it whole (only every machine's side runs), so the host,
  making every board whole for the joiner's state, asks the seat's machine for its shadow, and that machine is the
  joiner, waiting for the host's state: each waits for the other ("a shadow of board 2 wanted ... its machine's state
  asked for"), the room plays on. Not from this hotfix (before fix 1 such a room froze earlier, at its first
  hand-back); the earlier matrix's early players joined at the start, the cabinets still held whole. Rare: 9 of 1,251
  network problem reports were on one board. The fix (owner: later, with the one-board work): the authority runs
  every empty cabinet whole and is its machine for shadows; exact side runs alone wouldn't do it (nobody owns the
  cabinet). With open bug 3 of 2026-11-11 (an empty seat keeps one board from handing over).
- The joiner slower than the game (under 1.05x): undecided (above).
- A player on a slow device still makes the room stutter in play (not only at a join): time sync slows everyone to
  its pace, and rollback's catch-ups over a frame show as hitches (21% of them in the 2026-11-12 reports). Not fixed
  or improved by this hotfix; the slow-PC steps of the network plan (who holds the room, frame skip, gentler time
  sync, one board for weak PCs, the host moving a player to watching) are for it.
- Every-board join desyncs in the reports: 8 of 13 desync events within ~3 s of a seat taken (bundles 1016,
  764/1271, 584/1259, 539, 1465, 904, 1281/1352, 736/1241); a cause apart from this one.

## Reports that can be played again; issue 30 (2026-11-15, release 6)

**Issue 30** (0.1.0-preview5.1, a room of four, its player TONG with automatic reports off; the others sent none): the
log's last 90 seconds. At about frame 33,730 every board's game logic stopped together (+128, then +0 from 33,900) and
the game showed its "Communication error": every machine in step, the emulated cabinets disagreeing, as in issues 22
and 24. No join, leave, resync or host change in what the log kept (its start cut off by GitHub's size limit). Seen
on the way, not shown to be its cause: board backups (kBackup, ~120 KB each ~2 s, one 1.2 MB) queued to every seat on
the reliable channel faster than its pace, which every seat's had fallen to its floor (31 KB/s): a far player's round
trip jumping (150-500 ms) halves everyone's pace (Impl::pace's `rising`). The far player's queue stood at 4,000-5,400
pieces, its front 32,000 pieces behind the others'; anything reliable to it (a take, a parting, a joiner's state) waits
behind that, minutes. Fixed in release 6 (both machines' sides the same; nothing new sent, so a release 5 machine
still takes them):
- **One backup on its way to a seat at most.** While a seat's last backup isn't acknowledged (Session::backup_through:
  the end of the last backup queued on that channel, `Reliable::backup_end`; NetPlay::backup_through adds those still
  being packed), backup_now holds the next back from it (backup::Maker::hold) and keeps the pages changed since the
  last it was sent; its next (Maker::changes_for) has them all, its `base` that last one, which the receiver's
  Copy::apply already checks. A slow line gets fewer backups, each a little bigger, never a pile; spectators on one
  board the same.
- **Each player's pace its own.** Impl::pace halves a player's channel when its own round trip rises, or when two or
  more players' do at once (this machine's uplink filling shows in everyone's); one far player's jumping no longer
  halves the near players'. Two players: as before.

**What a report now holds** (the owner's list from issue 22's findings, all in tools/problem_report.hpp and the
window; nothing sent between machines, nothing in the build id):
- **The game's Communication error** saves a bundle ("comm-error") the moment it shows: every 30 frames the shown
  board's tile layers are read for it (tools::tile_text_row, a 16 KB read), and once a game every board's state of
  that moment (`comm-error.state`, packed, as F9's network save) goes in with the recording from the game's start.
  Tests: SPIKEOUT_TEST_COMM_TEXT=STRING watches for another text ("MASTER SITE" at the link screen: the bundle saved,
  its state loaded by gamerun and run on).
- **The whole game's network timeline** (`NAME.events` beside `NAME.inputs`): net::events::record_to writes the ring's
  events to a file on a thread of its own each second (the join's exchanges first); closed when the game is left,
  pruned with its recording, in every bundle and Report a problem's zip (locked).
- **Saved again after a problem**: a hang, stall, desync or Communication error's bundle is saved a second time 60 s
  later ("<kind>-after", Saver::kAfter), or as the game is left or the program ends, with the recording and timeline
  since.
- **The newest join's state** (`join-state-<frame>.state`): the host's packed "every board's state" as it sends a
  joiner (NetPlay::on_state_packed: no extra work), a joiner's as it came; ~10 MB of memory. Proved: a two-window game
  joined at frame 1063, its bundle's join state replayed with the recording (gamerun --load-state join-state-1063.state
  --net-replay NAME.inputs): 22 of 22 RAM checks the same on each board.
- **Recordings that check themselves** (net_record.hpp version 2): each board's RAM hash at every 120th frame as the
  machines' own check takes it once settled (net_frame::Hashes::settled), written a check late; gamerun --net-replay
  says the first frame a board parts from the game ("net replay: board B parts from the recorded game at frame F").
  Version 1 recordings still read.
- **Why sends failed**: each system error code the first time (WSAGetLastError / errno, with the kind of address, no
  address), counted in the "isn't answering" line; a direct link to this machine's own public address marked (two
  PCs behind one router, issue 23's question).
- **Test switch**: SPIKEOUT_TEST_PROBLEM_AT=FRAME:KIND notes a problem at that frame (the join state and the save
  again tested with it).

## A real cabinet's long frame: a made cabinet can't follow it (net-cases g22o, 2026-11-27)

g22o (three players, one board each, rollback; the second player slowed, steps aside, comes back) failed in about one
run in three: from one frame on, the machines' boards apart for good (every board's whole state by frame, and a
board run whole on all three, the empty seat's, different on one machine). Found with NODE_DUMP=DIR:FROM-TO (gamerun:
every ring packet leaving, each machine's, each board's, its arrival cycle, kept in memory and written at exit; a file
per packet slowed the run and hid the fault) and ROLLBACK_LOG=1:

- p2 (the player who came back) took shadows of the other two boards at frame 7995/8206 (a coin: every board whole
  there). About 116 frames later (8111/8322), its own real cabinet sent, two frames running, exactly the block it had
  sent two frames before: its game took a long frame (two vblanks on one count) as its player went out (game mode 14),
  the game's own pacing (docs: the private link study's "long frames move the count gap"; the 59267 slip of report
  5139 was the same thing on a master). The other two machines' made copies of it, on side runs, didn't: two counts
  ahead from there.
- The node check paired made and real packets by the game's numbers (count, frame word), since 2026-11-23 (streams
  "numbered apart", seen as "the made one 2 counts ahead"): the repeated block matched the made packet of two frames
  before, alike, so nothing was found wrong and nothing corrected. Board main RAM stayed the same to the frame after;
  the machines' worlds apart from 8324.

Changed: made and real packets are paired by their number on the ring first (the stream's offset learned once, from
the first pair alike in every byte; learned again after a seat is taken or stepped aside, or the one board's set-up
goes), the game's numbers only as before when no offset is known. The patch puts in the real one of the same number.
The slip is now found ("54 bytes differ" at 8322) and the real packets are put in and gone back for (13 times), but
the machines stay apart anyway: the corrections are the chain this file's "safety net" section says can't hold (the
host's own real board took the wrong made packets in before the real ones came; its real nodes carried that on).

So a made cabinet can't be kept exact by corrections when its real cabinet's frame timing departs from what side runs
make. What could (for the owner's decision; not built):

1. **Put right from the owners' states.** A difference found in a made cabinet's count (a slip) treated as out of
   step: the authority names a frame a little ahead; at its end every machine sends its own board's state (the backup
   it keeps for shadows already) and every machine loads all of them, as a join does. Every machine the same again,
   with a short hitch (a shadow's state is ~0.7 MB of changes; a join's put-back took 24 ms at the host). Works for
   any cause, not only slips. Network effect: a new message pair, a protocol bump.
2. **Model the cabinet's own frame timing on side runs** (the strict finder's open item: "a cabinet's own frame
   timing", 4131/9068): side runs count the cycles the real frame's work would take and take the long frame when the
   real one would. Exact if it can be done, but side runs don't run the whole frame's work (drawing, 2D), so the count
   is an estimate of an estimate.
3. **Speak for itself sooner**: a cabinet whose player is going out speaks from that moment (step 5's provisional
   packets) instead of 30 frames after the mask says so. Still a correction by rollback: the same chain over distance.

Recommended: 1 (it also covers what 2 would miss), then 2 if slips turn out common.

## The net-cases failures, round of 2026-11-28 (protocol 9)

Each found from the case's own logs (and, where named, a test switch), fixed at its cause, the case repeated:

- **A late joiner dropped by the room's new host** (g21e, p4 "never finished", 1 run in 2): the host leaving sends its
  goodbye as several datagrams; one that came after a new player took the host's old seat was taken as that player's
  goodbye (datagrams are told apart by seat number), so the new host dropped the joiner 0.2 s after welcoming it and never
  sent to it again; the joiner closed the room after 3 s of silence. Now the addresses a dropped player sent from are kept
  for 10 s (Session's gone_from) and what still comes from them is ignored once someone else has the seat.
- **A joiner closing the room on the old host's goodbye** (g21e, the other order): before the game came, "the host gone
  quiet 3 s" fired at once on a goodbye (its time heard cleared), before the drop could send the joiner to the next host.
  A host that said goodbye is left to the drop's path ("the host left while we joined: asking ...").
- **Every machine held 1-1.5 s as the host left** (g21o): (1) the drop's question went to the players present then only;
  a joiner come since was asked at the next second's asking. Asked at once now. (2) The leaver's inputs went one frame past
  its parting frame (input delay), so the others waited for its goodbye (after its board's state had gone to each, ~0.8 s).
  Now a parting says its inputs end at its frame (kParting's new byte, protocol 9), the leaver adds none past it, and the
  others hold it none from the next frame at once. (3) The empty cabinets' inputs are the authority's to fill; a leaving
  host was the authority until its goodbye. A seat whose parting came is no longer the authority (Session's parting_seen):
  the next fills them (none, whoever fills them).
- **A false step aside and 19 frames a second for good after a player vanished** (g20o): the packets kept for a board's
  backup (tools::backup::PacketLog) were all let go at every going back (a frame run again sends its packets again, the
  same numbers, taken for a load), so the gone player's board run on from its backup took no packet at all; loaded, the
  ring was wound back ~3,900 packets to it and every board ran at 19 frames a second; the room's slowness then stepped a
  player aside. A packet numbered again replaces the log from it on now (the run on from the backup ends at the ring's
  own count, 31446 = 31446). And slow-player measures over such one-off work are let go (SlowPlay::OneOff).
- **Node check**: packets made while their seat (or ours) was aside, or before a seat was taken, or while this machine or
  that seat was still joining, aren't compared (not_the_rooms: the same rules trim_made had); made and real packets paired
  by the ring's numbers first (the long-frame section above).
- **Tests** (tools/net-cases.ps1): the PC's CPU sampled through each case (shown as "CPU n%"; over -BusyCpu, 90, speed and
  stepping aside not judged, said as notes). Measured: 4-30% on this PC, so the speed failures seen were not this PC's
  load (they were the faults above). The far player's check: its delay and lead together above each near player's delay
  (it pays by running ahead first, docs/room-timing.md); with the far player leaving (g23l), the plan from before it left.

Still open: the long frame (the section above; the owner's decision), seen in g22o, g21o and g20o as machines apart; the
small made-packet differences of G24's family, corrected (the machines stay in step) but counted by the cases.

### Option 2 looked into (2026-11-28): what makes a cabinet's frame long

Measured offline, no network (gamerun --boards 2 --parallel from build/onepc/mash-10890.state, --bot 1, 30,000 frames).
LONG_FRAME_LOG=1 (gamerun): a frame in which a board's main loop made no pass (its count 0x100004, raised every pass at
0x118B4, not moved). (0x1000A4, the header's +0, is no measure of it: the game holds it while 0x104400 bit 5 is set.)

- Not the CPU's work: counting each block at a quarter of its cycles (a CPU four times as fast, a test switch since
  removed) gave the same long frames (1,250 against 1,256), and so did Real3D DMA finishing at once (--dma-instant,
  1,248). In this emulator a frame isn't long because its work runs past the vblank; the board's timeline is its own
  code and devices only (its interrupts: the sound port, DMA, the video timing; the network board raises none).
- So what holds a pass is the game's own code: the link's rules (a node's count too old: 0x6DBE0) and code that waits
  for a vblank in the middle of a frame. The one-board game against every board whole (tools/onepc-diff.ps1, board 1
  made from 10900, no shadows): the same, byte for byte, to frame ~20036; there the made cabinet's own flow (its mode
  dispatcher, 0x492AC, in a mode change: mode 15) waited for a vblank (0x36E08) and its side run gave up ("block budget
  used up"): the real board took a frame for that wait, the made one none. That one is exact to find on a side run (it
  reaches the wait), and cheap: a wait reached outside the drawing's is a frame lost, without guessing any cycles.
- g22o's long frame is not that one (no side run failed there): most likely the link's own rule, whose result depends
  on when each node's packet arrives in a frame, and the ring's paths differ between a PC running boards whole and one
  making them. The link study's design (every cabinet shown the table of the exchange where the master had the same
  count, Supermodel's SimNetBoard semantics, arcade link mode's board) makes what the rule sees independent of timing.

So option 2 may be exact and cheap after all: (a) side runs count the cabinet's own mid-frame vblank waits instead of
the 4/5 guess; (b) the link's packets seen by count, not by when they came. Both to be proved with onepc-diff and
net-cases g22o before relying on them.

### What a made cabinet misses at a mode change, and the fix: its own mode asks for its real board (2026-11-28)

Followed further (offline, mash-10890.state, board 1 made from 10900, ONEBOARD_NO_SHADOWS=1; OWN_2D_LOG=1 compares a made
cabinet's own 2D area with its real board's by count, chunk by chunk; ONEBOARD_LOST_LOG=1):

- The set-ups (game_mode's _INT functions: mode_sel_int 0x4A630, mode_over_int ...) run frames of their own: vblank waits
  (0x36E08), the main loop's end (0x36E94: 0x36F24, 0x36F44) and the 2D picture queue's flush (0x8954, fn_00008948, until
  +904 = +906 + 1 at 0x1878A0), with no link step between. A side run of the flow went round those waits until its budget
  ran out. ONEBOARD_INNER_FRAMES=1 (off by default: not proved) made a vblank come there as the real one does (DEC loaded,
  the counts raised, the interrupt's hook run) and counted each as a frame lost: the side runs then went on. REMOVED
  2026-12-02 (the owner): never on, so nothing changed by default.
- But the first difference (frame 20034, count 18532, mode 15) stays: the real board spent two frames unpacking a picture
  (0x8EFC, from cpm_update 0x9010 through a HUD task's picture request) that the made cabinet's side run never did. Its own
  2D area matched the real one's for 7,158 counts (all 16 chunks but three that differ from the start: the drawing after
  the vblank wait, which a side run stops before), so not its state: the work. The drawing's rest after that wait costs a
  real board 0.2-1 M cycles in the frames that call it, and a side run skips it.
- What it costs to run that work: over the same 10,000 frames a board run whole (no 2D, no sound) took ~2.6 ms a frame of
  CPU, a made cabinet's side runs ~0.9 ms (7.07 s with their set-ups over ~7,960 frames). Side runs save two thirds by
  leaving out exactly the work that makes these frames long.

So the exact answer is the existing one, at the right moment: a shadow (the cabinet's real board run here from its own
machine's state) while a cabinet is in a mode change. The trigger looked only at this board's view (the link's players,
the whole boards' modes) and so came late: in g22o the made cabinet's own game_mode (0x10400A, kept as its own:
kCabinetOwn) was 14 (mode_over_int) at 8176, its first long frame came at 8322, and the link's players changed at 8374.
Now (tools/one_board.hpp, rules_each; Cabinets::own_game_mode) a made cabinet whose own game_mode isn't 7 (in the game)
and that isn't speaking for itself (step 5) is trouble for itself: its shadow is asked at once (only that one's). Test
switch ONEBOARD_NO_OWN_MODE=1: as before.

Results: net-cases g22o 6 runs out of 6 in step with no made packet differing (before: apart in about one run in three);
three of the six a machine at 54.5-54.9 frames a second (the limit 55: a shadow's load).

### More fixes and findings, 2026-11-28 (evening)

- **A late shadow state froze the room** (g23lo: a far player's parting, 3.6 s for everyone): the room a board may run
  on before waiting for a late state was the guess window (12 frames) less 20: none. It is now rollback's history (its
  snapshots' depth, the frame pinned) less 20: the parting's state came 133 frames late, the game ran on and went back
  for it; the longest pause 196 ms. (one_board Settings::history)
- **A spoken cabinet's idle records** (g28o: 58% of its guesses wrong, 1,300 goings back, 26 frames a second at worst):
  a cabinet out of play whose handshake still runs writes an idle record each count, with its buttons; the guess now
  writes that count's slot (+0xDC, +0xD9) and its buttons, those of the frame before (0x100100 is latched by the video
  interrupt at a frame's end, 0x5100; measured too: F-1 6% wrong, F 16%, F+1 24%, F-2 19%). NodeCheck::set_buttons.
- **The far player in the tests** is now far both ways (SPIKEOUT_TEST_LATENCY_IN=75 with SPIKEOUT_TEST_LATENCY=75:
  the same 150 ms round trip, half each way, as the room's timing plan reckons it).
- **Speed** (net-cases.ps1): judged as the steady speed (each 300 frames' own, gamerun's "Pace steady", the median at
  least 55) and the longest pause (at most -MaxPauseMs, 500); not judged with four games on this one PC (each game's
  threads oversubscribe it: g29o ran at 52 and at 57 on the same build).

Still open: **rollback's cost on one board** when it goes back often: a far player (g24o, three players, 150 ms round
trip: ~390 goings back of ~6.7 frames in 9,000, each ~33 ms to make up, steady 48-50) and four players pressing all the
time (g28o: steady 52-54, the PC's limit apart). Each frame run again costs this board plus every made cabinet's side
runs. Ideas, not started: cheaper side runs in a run again (what a quiet run doesn't need), going back less far (the
far player's lead), a larger input delay for one board when goings back are many (the delay tuner counts stutters,
not their cost). And g24o's far player's made packets still differ at its records' character entries (+0x14..: a side-run
fidelity matter, G24's family), corrected and in step.

### The owner's window tests, 2026-11-28 (night)

- **An internet room's host at ~64 pictures a second with smooth motion** (LAN rooms 100, the owner's 100 Hz screen):
  the window asks the lobby client for its messages every pass (tools::lobby_pump, the host of an internet room only),
  with a wait of 0 ms, and a condition variable's wait_for of 0 ms slept to Windows' next timer tick (~15.6 ms, MinGW's
  winpthreads): 1000 / 15.6 = 64. net::LobbyClient::next(0) and NetPlay::wait_start(0) (the waiting room, every
  machine) now look without waiting. Measured (smooth motion's log): 64-65 pictures a second, almost none between
  frames, before; 100, all between, after. gamerun's hosts of internet games asked the same way. Nothing sent changes.
  Window test: tools/frame-skip-window-test.ps1 fs4 (docs/test-matrix.md W7).
- **The music of a network game went on for seconds after leaving it**: the window's sound and music boards (Sound)
  outlived a game started again from power-on, so the last game's music played until the new boot's sound program
  took the board over. Now each game started again (reset_game: a room left, a network game started, a state loaded)
  has them as at power-on, as the window's first start does (Sound::power_on; a state loaded then sets them as it has
  them). Checked: a room left at frame 2100 with its music playing, the music stopped at once ("the sound board as at
  power-on (the last game's music stopped)"), single play's attract music from ~900 as from a fresh start. The
  window's own sound only: nothing in the network game.
- **Frame skip on the owner's fast PC** and its label after leaving a room: docs/slow-players.md, "Frame skip's measure
  and its checks". Its root, every room of linked cabinets' boot: the game's network test (`test_network` from
  `link_init`, each board spinning on the network board's busy bit 0xC0010110) ~90 frames of ~20 ms on this PC, in
  gamerun --pace too (a 4-board network host 50 a second over frames 1-300, plain linked boards 57.52: they aren't set
  up as a team, no network test). To do: that poll gone round at once, exactly, as the vblank waits are.


### The full test run of 2026-11-29: what it found, each cause

net-cases (70 then, every board and one board) found 14 failing; each traced to its cause with test switches added for
it (FRAME_GAP_LOG=MS: a paced frame over MS ms and where its time went; MEET_TRACE=FROM-TO: each meeting's own run, one
board's work and wait over 20 ms; BACKUP_LOG=1: a backup held up and which condition; ONEBOARD_WAIT_LOG=1 now names any
side-run button wait over 100 ms, a guess's too). Fixed, each proved 3 runs of 3:
- **A state asked for a frame to be run again told "too late"** (g15o g24o g28o g29o; g23ho hung for good, each ask
  landing on another such frame): NetPlay's board_wanted and take_board_requests judged "gone by" from the frame the board
  had reached; a frame behind it that rollback will run again (a guess wrong at or before it, or a shadow's state still to
  come late before it: one_board::Game::late_rerun_from, NetPlay::set_late_rerun) is kept for that run (boards_again_).
- **A late shadow given up at the next frame** (g16o, the spectator 25 s): the give-up went by the guess window while the
  wait went by rollback's depth (2026-11-28's late room); both by the same window now. And no machine is asked for the
  board of a player gone (no answer can come).
- **A machine at input delay 0 never sent a backup again** (g16o: the spectator ran the host's board 3,300 frames on
  from its last, 9 s): backup_due waited for every input of the frame, this machine's own among them, which at delay 0
  is set only after it. Its own aren't waited for (never guessed); the one-board rules' settled the same.
- **Side runs didn't guess a quiet player as far as the board's own read** (g20o, a vanished host, 2.7 s): Settings::
  quiet_ahead, rollback::quiet_ahead of the history, as Read's.
- **gamerun's spectators didn't catch up as the window's do** (g16e/g16o, 0.54 s at the start of watching): its own
  comment said so; the line now does (`--net-spectate` catches up).
- **The game's thread waited for the other machines' inputs** in two places, a slow player's holding the whole room
  (g18o, 0.64 s; g23ho): a shadow's frame not settled (wait_settled, now gone: such a shadow is late, on side runs, loaded
  by going back once its state has come and the frame has settled; a player leaving is never asked again for a later
  frame: its parting state is the only one) and a state asked for (board_state_when's wait_all: now StateNow::later, taken
  then and sent once the frame settles).
- **Every vanish went back ~90 frames** (g6vo, 1 s): a missing player is guessed holding what it held for
  InputTable::kGuessHeld frames, then none; a drop set none at once, so those guesses were always wrong. A vanished
  player's last input is now held net::kDropHeld (= kGuessHeld, checked at compile time) frames from its idle frame, then
  none, the same on every machine: the session's fills (Seat::hold_last), InputTable::hold_from's last_frames, the backups'
  keeper. A player whose parting said its inputs end: none at once, as before. Protocol 10.
- **A joiner's state taken while a player vanished held the room** (g6vo, 0.6-0.7 s): with rollback the capture is armed
  until every player's inputs are in ahead of it; after 2 s it was taken anyway, its frame's inputs then waited for on the
  game's thread. No giving up now: a player gone quiet is dropped in 3 s (its inputs then set), the joiner waits that
  long, the room doesn't. The rule is every player *keeping up*: its inputs here to the next frame, the state taken two
  frames on. Asking for inputs two frames ahead (first written so) never held for a player in step with us (delay 0, no
  rollback: it never runs ahead of our frames): an out-of-step window's state was never taken (net-window-cases w4p, the
  window put back in step now; the host waited 0 ms for it).
- **The window tests ran on the owner's settings** (net-window-cases, spectate-window-test): portable mode is the exe's
  own folder's, so each window is copied beside its portable.txt now; and a hashtable's `.keys` (its entries' names) had
  sent the windows "minimize want" for keys: w2 w4p w4v w5 never joined. w4v's vanish holds the window until the drop
  (3 s): a LAN room has no rollback (deferred, the owner's choice). The gamerun players end after the window. Then two
  window faults showed: "GETTING BACK IN STEP" was up only for the instant of loading the host's state, never while
  waiting for it (Session::state_asked now covers the wait); and a window ending by `--frames` on one board ran a frame
  past its own parting, its inputs ended there, and waited for them for good (w5: the cover on, every machine after it
  waiting on its seat): the run ends at that parting now (Shared::parting_ends_run), as gamerun's does.
- **A joiner of an internet room took no rollback** (the owner's two windows, after the commit): rollback was chosen by
  how each machine came in (by code: internet) and its own distance, so a joiner from the nearby list, its host 1 ms
  away, took none while the host had it. The host is right to keep it (a far player may join an internet room at any
  time, and rollback can't be switched on in a game); the joiner wasn't (such a player would be waited for every frame
  by it). Now the room's kind comes with its start (StartInfo::internet, the host's choice; protocol 11) and every
  player of an internet room takes rollback. The seat list's "LAN" is the link (how the packets go), not the room.
Still open from it: a far player's timing plan at a host change (g23ho: the new host's plan gave the near players delay 3
and the far player a lead of 1 where it had 3; the side runs waited 1.2-1.7 s for the far player's buttons), the
room-timing controller's (option A); and made packets differing (G24's family: g24o g29o g31o g23o; g17o's two counts off
for a seat taken again, the long-frame family). The second full run (same day, after the fixes above) found the family on
every board too: g10e and g21e, seat 3 taken at frame 1344, its made packets' header byte +0x69 02 where the real one
had 00 for 3-4 frames (the machines in step). In both the joiner reached its cabinet's frame 5 frames AHEAD of the room
("at our cabinet's frame 1344, the others' inputs to 1339"); in the runs that pass it is behind (g10e alone 2 of 2, its
take at 1248, the others' inputs to 1250). The lead for that work: a joiner taking its cabinet ahead of the room.

### A far player at a coin: the states asked for went whole (2026-11-30)

g23o and g23ho (a far player, one board) were set down as the room timing plan's (option A, an offset controller). Run
again with BACKUP_LOG=1 they weren't: at the bots' coin (~6030) every one-board machine asks every other for its board's
state (a mode change: a shadow, the long-frame section). With the far player guessed, that frame isn't final when asked
(StateNow::later), and a later answer was the whole board, 5-6 MB packed, for each asker: twelve at once on this PC,
sent at 6038, come at 6223 (3 s). Each machine then went back 190 frames with every board whole (the late shadow's
load) and stood 1.2-1.6 s; the others waited that long for its buttons (1.3-3.5 s). Not the plan's timing: the far
player's buttons were on time throughout.

Now a later answer to a machine that gets this board's backups is "my backup" too, as one for a final frame is: the
board copied out at that frame's end (backup::Maker::keep; m3::Snapshots::read_out, again if the frame is run again), and
once it settles the backup made from the copy (Maker::take_kept, Snapshots::save_from: compared page by page with the
last backup, the next going on from it; the backups wait meanwhile so they stay in order). The pages changed since the
last backup, ~700 KB, not 5 MB. Unit test: "a save from a copy read out earlier is that frame exactly". g23o: the states
come 7-16 frames after their frame (was 190), the longest wait for inputs 0.18-0.42 s (was 1.6-3.5 s), no pause over
0.45 s. Network effect: what is sent for a shadow's state (smaller), not the game; no protocol change (the answer "my
backup" and the backups are as before).

g23ho then showed the same at a parting (the leaving host's whole state 100 frames late at the far machine, p2's side runs
waiting 1.3 s for its buttons). Sending partings by backup too was tried and TAKEN OUT the same day: in a room of
every-board machines (g18e, a slow PC stepping aside) the step-aside's state "as its backup" put the host's boards out of
step at the next frame (2 hash checks differed): every-board machines don't take a board as a backup. Partings are whole
again. (docs/change-map-2026-11-30.md: every situation each change touches, the owner's rule after that.)

### The reliable channel's window sized to the line (2026-11-30, protocol 12; the owner's choice B)

The full run showed the backup answers above slow at a coin all the same (g23o's states 140 frames late again): each
one-board machine asks for its own frame + 30, a frame or two apart, so each answers 2-3 frames, each backup to every
machine; and on a 150 ms line the reliable channel carried ~2 MB/s at most whatever its pace, at most kWindow = 256 pieces
(~256 KB) in flight a round trip. Now the window is the channel's pace times its round trip and a half, 256 to 2048 pieces
(src/net/session.cpp pump_reliable); the acknowledgement names every piece of it (kSackWords 32: protocol 12). The pace,
the uplink's cap and the spectators' cap decide the speed as before; a near line (round trip ~1 ms) stays at 256.
Results: g23o 3 of 3 with no long wait (states 8-13 frames late, was 140-190; waits 0.12-0.35 s), g23ho no pause (the
leaver's whole state at the far machine 28 frames late, was 100+; so the parting needed no change of its own); spectator
suite 7/7, onepc-net all, g2 g14 g15 g16 g32 pass (g16o once 501 ms against 500, then 3 of 3). Network effect: protocol
12 (every machine of a room this build), big transfers on far lines faster, the game the same.

### A late shadow load given up when rollback refuses it (2026-11-30)

g27o: the room stood 30 s. Two shadows asked at one coin for different frames (6047, 6048); the first loaded at 6047 was
as far back as rollback kept, so going back for the second, late, was refused ("frame 6049 guessed wrong, too far back to
go"), and the late load waited a rollback window (~200 frames) before giving up; meanwhile every state asked of that
machine for a later frame was held for a run again that never came (boards_again_). Now a late load not gone back to within
kBackWithin (30) frames of asking is given up then (one_board Game::Late::asked_at). g27o, g23lo, g16o pass.

### A capture for a joiner no longer waits for inputs on the game's thread (2026-11-30; the owner's choice A)

g6ve (every board, a player vanishing as another joined): the host stood 2.3-3 s. The joiner's state was shared: the host
and a helper take every board at a frame 45 ahead (kShareAhead), and the helper asked was the player who then vanished;
at that frame capture_now waited for every input of it (InputTable::wait_all) on the game's thread until the drop set them
(FRAME_GAP_LOG: nothing counted; MEET_TRACE: the frame after the capture's). The host alone never waited (its frame is
chosen once every player keeps up); a shared capture, the window's F9 in network play and its recording didn't wait for
that. Now each board saves the capture's frame as it runs, and again if it runs again (LinkedState::board_saved: the
capture starts over, the ring's cut taken again at the next meeting after every board has saved); the state is sent (or
written) only once the frame is final (LinkedState::final_frame: rollback's settled), at a later meeting. New case g6vl
(the joiner a second later: the capture's frame after the vanish): 3 of 3, the host's longest gap ~50 ms (the state sent
at the drop). A first version took the ring's cut only at the capture frame's own meeting and never got one (rollback keeps
no snapshot of most frames): the first join stood for good; found by the first run, put right before anything else ran.
Checks: onepc-net all, spectator suite 7/7, g1 g2 g3 g6 g6v g7 g11 g12 g14 g15 g21 both board modes pass. Network effect:
none on the wire; a joiner's state sent when final instead of the host waiting for it.
New case g32 (a joiner whose incoming datagrams come 60 ms late: it reaches its cabinet's frame ahead of the room):
3 of 3 pass, rollback going back over the seat's frame as it should; so g10e's made packets at the seat's frame need
something more than the joiner being ahead.
### One board's "rollback cost" was gamerun hashing itself (2026-12-01)

g24o (a far player, one board on every machine) ran its near players at 46-50 frames a second, every board's at
56-57. Measured first (GAMERUN_RB_PROFILE, FRAME_GAP_LOG, MEET_TRACE, and ROLLBACK_LOG now saying whose guess was wrong):
the near players went back almost only for the far player's buttons, a steady ~6 frames late; the timing plan was
not the cause (the far player's room capped at 1, 3, 5 or every machine's at 2, SPIKEOUT_TEST_ROOM: 46-50 every time;
the near players on delay 4: 52-54). The frame gaps of ~115 ms had no wait, rollback or side run in them: every 100th
frame took 85-140 ms. In network play's one board gamerun set its --one-board option itself, and that turned on the
offline comparisons' hashes: each frame's RAM hashed and every 100th the whole board, first runs and frames run
again alike, work the window never does. The machine stalled there, fell behind its place, and everyone went back for
its late buttons.

Now network play's one board hashes only with --frame-hashes (tools/onepc-net-tests.ps1 asks for them). g24o: near
players 56.9-57.1 (twice), g23o over 55 (twice), g28o and g1o passed (twice each); the only failures left are the
made-packet check, set aside. onepc-net-tests and onepc-tests all the same. The window never had this cost: players
on one board were faster than the tests said, and the internet tests' one-board numbers (gamerun on the Codespaces)
were slowed by it too.

Also: gamerun built without SDL (the Codespaces' headless build, SPIKEOUT_GPU off) compiles again
(tools/player_report.hpp under SPIKEOUT_NO_SDL: the crash catcher only). Network effect of both: none.

### A one-board machine handing two cabinets back as spoken: out of step (2026-12-01)

The internet case mixed-host1 (the host on one board, the two joiners on every board, bots) went out of step on every
run (4 of 4, 16/9/7 hash checks each time): the host's own board 0 parted from the others' copy of it. Reproduced on
one PC (net-cases g33e/g33ne added; the internet case's exact command lines in a script), traced to its first byte
(gamerun --ram-hashes and --ram-dump on all three; the first difference of the game's own data at frame 4496, the
link's received copies before it only in bytes unread while out of the team) and to its cause (ONEBOARD_TRACE):

- Both joiners' players lost at about the same time. The host handed board 1's shadow back as spoken (its packets its
  machine's, guessed until they come) while it still ran board 2 whole; board 2's game counted board 1 in its team a
  few frames longer than the host's own board did, read its guessed packets whole, and waited on them for good: its
  count stood still and its stale packets went into board 0.
- The stop of a hand-back as spoken was the staying board's count plus the cabinet's lead. Out of the team a cabinet's
  count is its own: frozen (two at 1396 with board 0 at 1347: stopped at once), or behind (two at 3089 with board 0
  at 3301: the stop came 213 frames late, which kept that window open).

Fixed: a cabinet is spoken for only when every other cabinet run whole here (not an empty seat's) has it out of its
team too (one_board.hpp rules_each, out_to_all); and a shadow handed back as spoken stops at its next count's end,
whatever its count (remote_cabinet.hpp, stop_after 1: set at the staying board's dispatcher, before the shadows'
counts end in that frame, the same on every run). Tried and dropped first: stopping at a frame (moved the first
hand-back a frame and broke it), and the counts' difference measured two frames back (frozen counts made it 50).

Proved: g33e 3 of 3 in step on one PC (before: never); net-cases g26-g31 (one board), g26e g28e g30e, g33e, g33ne all
pass (g31o's node check too, which failed before); onepc-net-tests and onepc-tests all the same; every internet case
in step (mixed-host1 included). One spectators run had a 536 ms host pause and a fifth spectator not turned away; two
runs again passed cleanly (longest gap 59 ms): logged, not reproduced. Network effect: none on what is sent (no
protocol change); the game the same on every machine; the window and gamerun share this code.

### Every case at 4 players: the round of 2026-12-02/03

net-cases.ps1 took `-Players N` (2-4: plain opening players dropped, plain joiners added; cases that lose their meaning
skipped) and was run whole at 2, 3 and 4 players, both board modes. What 4 players found, each fixed at its cause:

- g11o: no cabinet may stay spoken for while every board is wanted whole for a joiner's state (one_board.hpp
  `wanted_whole`): it was never asked back and the joiner never got in.
- g18e (crash): the node check's "settled" test read the first machine's input table, freed when the boards are rebuilt
  after a resync; it reads NetPlay's own table now.
- g22o (crash, the window too): rollback's keep/put back of one board's made cabinets now under the staying board's
  `cabinets_lock` (a shadow's hand-back changed them on its own thread meanwhile).
- g16o: a spectator stood still about 0.5 s at each player's leave. The parting seat's cabinet now opens from the next
  frame at once (as a step aside's), so its "none" inputs are made and forwarded before the goodbye (session.cpp
  kParting); its first frame kept when the drop comes (set_idle). Then the leaver's state goes as its backup (changes,
  ~0.7 MB, not 5 MB whole; net_frame.hpp state_by_backup) and only to seats with a player; the leaver waits for that
  sender too before its goodbye. States come 1-9 frames after the leave (was 24); the spectator's longest gap 208-228 ms.
- A spectator far behind no longer loops on "too late": a board's state is asked past where that machine is now
  (NetPlay::ask_at; g16o's spectator 129 s -> 1.2 s). gamerun's spectator stops when its room has closed, as the
  window's does.
- g22jo: a catching-up player (a joiner, or a slow one back from stepping aside) was promised its seat from frame x,
  then caught up slower than it had measured (4 games on one PC: asked at 1.17x, ran at 0.68x); the room reached x and
  waited ~70 s. Now a seat promise (protocol 13; net_frame.hpp `SeatPromise`, session.cpp kPostpone/kRetaken): each
  frame short of its seat the player compares its speed with the room's over 3 s; if the room will get there first, it
  asks the authority to move x later (granted only while still kPostponeLead = 60 frames short) or, not gaining, to
  call the take off (the seat open again, the player watching and catching up as before). The player holds its own
  inputs from x back while it asks. Proved: g22jo (cancelled, then the seat taken 8 frames behind; nobody waited) and a
  new case g34 (slowed on the way to the seat: x moved 3 times, then cancelled), both modes.

Then three faults of a take called off, all in g22je at 4 players (each machine's network timeline, GAMERUN_NET_EVENTS,
and its RAM hashed per 4 KB page each frame, the new test switch GAMERUN_NET_RAM_HASHES=BOARD@FRAME,PREFIX):

- Out of step for good, "frame N guessed wrong, too far back to go": a player caught up the moment its take was called
  off and was guessing from its very next frames. The first guess is `from`'s (the frame guesses start from), and going
  back for it needs the state before it, which was never kept (snapshots from `from` on): rollback had only the last
  one before the catch-up, long let go. Fixed: the frame before `from` is always kept (rollback_frame_end). And a take
  called off, or a step aside, turns guessing off until caught up again (rollback_from ~0, as a joiner's).
- A hang after a fresh state from the host: the input table was cleared, then fed the state's inputs, while the
  session's thread could hand it new ones in between (lost, or cleared after). Now cleared under the session's lock,
  just before the feeding (Session::feed_inputs's `first`; gamerun and the window).
- A false desync at a step aside: a held seat counts as "set" from its hold on at once, while its player's last frames
  before it could still be guesses here. Taken as settled, the frame's hash went out; the real inputs came, were run
  again, and a second, different hash followed: the others called it a desync and put every board back from the
  host's state (the room held ~1.7 s, the final RAM the same everywhere). InputTable::all_set now also wants no guess
  at or before the frame.

Proved: g22je at 4 players 16 runs in step (before: out of step in the full run and the hunt's early runs); the step-aside cases again at 2 (6/6), 3 (7/8,
the other the made-packet check only) and 4 players (8/8); then the full round. Network effect: the seat promise is a
protocol change (13: kPostpone, kRetaken; a game's machines must all have it); the rest changes nothing sent, only
when a machine guesses, keeps a state or sends a hash. gamerun and the window share all of it.

### The heap damaged at a one-board hand-back: found with ThreadSanitizer (2026-12-03)

g4o (net-cases, one board, three seats, a player killed) crashed now and then on the host: the heap found damaged
(0xC0000374) a few seconds after a shadow's state came. It never repeated under a debugger (the timing moved), so the
host ran in WSL under ThreadSanitizer: Clang, `-fsanitize=thread`, with the emulator core left unchecked
(`-fsanitize-ignorelist`: src/runtime, src/recomp, the generated code, m3::Bus and recomp::Context; else ~10x slower
and the hand-back never came), under `setarch -R` (kernel 6.18). Three races, all one board with rollback:

- The cause of the crash. A board on side runs has its network board saved and put back by the staying board's
  rollback walk (the board isn't a part of its own: `Linked::active` false). A shadow's state, coming late, was
  loaded on the shadow's own thread (load_remote_shadow), its network board's packet lists cleared and refilled,
  while the staying board's walk did the same to them (a save, or going back); `set_active` came only after the load.
  Now `Linked::parts_lock()`: the walk holds it while it reads who is a part and walks the others' network boards;
  the load and `set_active(true)` hold it as one step, and so does a hand-back's `set_active(false)`
  (Settings::hold_parts; gamerun and the window).
- The module's list read by the staying board's hook while a shadow's thread changed it (stop_making as its state is
  loaded). The design already had such changes under the staying board's `cabinets_lock`; the hook didn't hold it.
  Now it does; the lock is recursive (a rollback save can come inside a side run, inside the hook, and takes it again).
- The rules (rules/rules_each) read other cabinets' RAM (their mode, the link's players, who is out of their team)
  straight from boards run whole on their own threads. Now each such board publishes those bytes where it skips its
  link (Board::seen, one atomic), and the rules read that; a board made by this one's side runs is read as before.
  None published yet (just made whole): nothing in game, no players, none out: no hand-back, nobody spoken for.
- Found by TSan once those three were fixed: a board run whole read `stop_after` (its hand-back asked) on its own
  thread while the rules wrote it (ask_hand_back) on the staying board's. Now the leaving hook drops its own lock and
  reads it under the staying board's `cabinets_lock`, where the rules write it. TSan then clean (two runs through the
  hand-backs); g4o on Windows 15 of 15 (it had crashed within two runs).

Network effect: none on what is sent or on the protocol; a one-board machine with rollback no longer damages its
memory at a shadow's late load. The rules may decide a frame later or sooner than before (the bytes as of the other
board's last link, not mid-frame), which only moves when a cabinet is handed back or spoken for.

### A spectator's pace: late frames kept as lag (2026-12-04)

Over the internet (tools/internet-tests.sh spectator-window-one: the host in UK South, a player in Central India, the
spectator's window here) a spectator on one board paused ~220 ms every second or two and ran at 1.2x between: 22 s of
its 28 judged slow, 9-11 ms a frame waiting for inputs. On every board it settled after ~25 s. Not new: the code is
the same since spectators came (the local A/B against 19cfee1 the same too). The cause, both modes:

- Session::deliver_watched gives a spectator a frame once every seat's inputs are in net::kWatchLag (120) frames
  beyond it. That moves the edge back ~2 s; it doesn't smooth it. The players' inputs reach the host in bursts over a
  far link (UK-India here; the spectator's own link was 10 ms), and the frames given out come in the same bursts.
- The spectator was paced as a player: a frame late (waiting for its inputs) was caught up at once, unpaced, back on
  the old schedule, which put it at the edge again for the next burst. Only a wait over 250 ms ("too far behind")
  reset the schedule, which kept the time: the every-board spectator had some, and so settled; one board's were just
  under it.

Now tools::WatchPace (tools/netplay.hpp; the window's pace() and gamerun --pace): a spectator's late frame moves its
schedule that much later, kept as lag, so after a few waits the bursts come in time; more than 60 frames in hand
(inputs in beyond its frame), each frame a fiftieth sooner until back to that, so the lag stays within ~1 s over
kWatchLag. Players are paced as before. Network effect: none on what is sent; a spectator only.

### gamerun paced the frames rollback runs again; the window doesn't (2026-12-04)

The window paces only frames it shows: a frame run again after going back (quiet, unseen) isn't waited for, measured
or counted by time sync. gamerun --pace (since 2026-11-04) paced every frame, re-runs too: against the rule that
gamerun and the window never differ in network play. What it changed in the tests: the speed report counted re-runs
(a second holding a rollback ended on an earlier frame number: the internet players' "52-56 a second", judged SLOW
with no stutter), the late frame after each going back was hidden among the re-runs' short gaps, and time sync took
an extra step per re-run. Now gamerun skips re-run frames there as the window does. Network effect: none on what is
sent or on the window; gamerun's timing and its speed judgments only.

### One board: late shadows loaded out of order, and the faults no test read (2026-12-04)

net-cases' one-board cases (g23o, g21o, g20o, g2o, g34o, g27o, g6vlo, about one run in three each) had a machine go out
of step: "rollback: frame N guessed wrong, too far back to go", then a board stopping with "snapshots: frame N isn't
kept: the game stops", the machine's game over at frame ~4100 of 9000. Not new (the build from before this batch's
changes does it too). Found only now because no test read stderr, where both are said (below).

The cause, shown by each board's kept frames at the refusal (rollback::Linked::describe): at one coin a one-board
machine wanted three shadows and asked the three machines for their states at their own frames (NetPlay::ask_at: each
machine's estimated frame), 6037, 6038 and 6039. They came late and out of order: the 6039 one first, so every board
went back to 6039 and loaded it there (that board's history from 6039 on). Then the 6038 one: going back to before
6039 can't be done (the board loaded at 6039 has nothing kept before it). Its shadow was never loaded, the cabinet
stayed on side runs that no longer matched, and the machine was out of step; later a going back reached a frame one
board hadn't kept. Shadows asked for the same frame were already loaded together (all_come); different frames weren't.

Fixed: a late load at frame F waits while another board's request for an earlier frame is still to come
(one_board::Game::earlier_pending): late loads in frame order. The earlier one loaded, given up or asked again later
(as before), the later one goes on. And a late shadow's going back is to its own frame exactly (kept and pinned for
it): one board's extra frame for a made cabinet (a frame ahead, reading the frame before's buttons) is for a guess
found wrong only, and with it the frame before the shadow's, rarely kept (lazy snapshots), sent rollback further
back, past the window (InputTable::run_again_from's `exact`, again_only). The node check's correction keeps the old
rule.

A second cause (g2o, once the first was fixed): a guess found wrong just after a shadow's load. A board made whole at
frame F has its first save at F + 1, and the staying board's history starts again there too (its walk saves the
network boards of those on side runs: one fewer, its buffers changed, m3::Snapshots starts again). So nothing can go
back to F after the switch. A hand-back already kept that rule (F + 1 pinned, no guesses through F + 2: the earliest
going back is to F + 1, one board's extra frame for a made cabinet included); a load pinned F and held guesses through
F + 1 only, late loads only, and set it after the load, while the staying board had already read F + 1 as a guess. Now
a load is as a hand-back: F + 1 pinned and no guesses through F + 2, set before the boards go back for a late one. And
rollback refuses (a fault, said) to go back to a board's switch frame itself, not only before it: restored there, the
board failed on a frame not kept. Effect: after each shadow's load, the next two frames wait for the other players'
real buttons instead of guessing (as after a hand-back): at most a frame's wait for a far player, at a coin or a join.

A third cause (g2o, with the second fixed): the windows were let go too soon. The rules dropped a switch's no-guess
window once the staying board's frame was 2 past its end, but a late load's window is set ahead of the boards going
back over it: frames already run here that run again. Let go by the frame alone, those frames were guessed again on
the way back, found wrong, with nothing to go back to. Now a window goes only once its last frame is settled too
(every input up to it in, none wrong).

A fourth (g21o, g34o, with the others fixed): a cabinet handed back as spoken (out of the team, its packets its own
machine's, step 5) at frame H had its first packet guessed (NodeCheck::guess: its last real one moved on) in the very
next frames, inside the hand-back's window. Its real one differed, and the node check asked to go back to before
H + 1, which no board has kept ("a board hasn't kept it", the run stopped: ROLLBACK_LOG's "frame 4102 wrong: run
again (the node check)" just after "handed back as spoken from frame 4094 ... (frame 4101)"). Now a spoken seat's
packet leaving in a frame whose going back would fall in a switch's window (Game::may_guess of the frame before) isn't
guessed: its real one is waited for (NodeCheck::set_may_guess; machines speaking for themselves send theirs as they
leave), as the inputs are there; 2 s of silence and it is guessed after all. Counted in the node check's line ("N
waited for at a switch (T s, M never came)"). Waits that end with the packet take milliseconds (the net cases: 0.01-0.46
s each). A seat whose wait ran out isn't waited for again until one of its packets comes (NodeCheck::silent_): its
machine not sending (the rules then want the cabinet whole, "its packets not coming"), each packet would be waited for
2 s again, ~2 s a frame (g22jo-p2: "2 never came", 4 s; g11o at 4 players: 3, 6 s).

A sixth (g11o at 4 players, every run: the room stood 78 s, then again): a joiner (x1, its seat taken at 5,568) had no
copy of another player's board built from its backups (none of its own made yet). At a shadow's late load the answer
"my backup of that frame" came, and NetPlay::backup_at waited for the copy kept here to reach that frame: 5,000 sleeps
of 1 ms, meant as 5 s, ~15.6 ms each on Windows, 78 s on the game's thread (found with gdb's stacks of the standing
machine). That backup comes just before its note on the same channel: the copy is at its frame then or can't be (the
existing path asks for its whole board next). Now waited for only while a base is still to come from this machine's
own run (Keeper::expect_base: the backups held meanwhile go on it), 5 s at most by the clock. Keeper::inputs (a gone
player's board run on from its backup) had the same count of sleeps: by the clock too.
Why it had no copy: its take at 7,104 was called off (SeatPromise, not gaining) and it took the seat again from 5,568,
but its copies of the others had been set (JoinBases, once only) to be made at 7,104, a frame its new seat never
passed: none made, the backups held for them, until 300 frames past 7,104 (their whole boards then asked for). The
others' side was right (cb.taken / cb.untaken: each take its frame). Now the joiner's expectations follow its seat's
frame while its join is unfinished (its first backup still waiting: NetPlay::join_bases_for); a player back from
stepping aside after a join done keeps its copies going from the backups, as before.

A fifth (g2o again, the other way round): a spoken cabinet wanted whole again (its packets not coming), its state late:
frames 6721-6723 run with its packets guessed, every board back to 6720, the shadow loaded there. The node check was
told the cabinet was no longer spoken for only at the next rules (a frame later): meanwhile it went on putting its
machine's packets or guesses over the board's own, and a real one come then was compared with a guess of the frames
gone back over and asked to go back to 6720, across the load. Now the node check is told at the load itself, and a
guess that left in a frame past the staying board's now (a run left behind) is dropped, never compared.

And a hold, not a fault (g6vlo, a player joining as another vanishes): one board wanted, guesses are held until a frame
settles (every input of it in) to set it up on. A player just vanished, none settles until it is dropped (~3 s after it
went quiet): the joiner stood 1.9 s at its first frame, the host 1.4 s waiting for the joiner. Old (it passed on timing
before). Now while any player's machine is quiet (InputTable::any_quiet, the session's 150 ms) guesses aren't held and
nothing is set up: guessed on as any rollback game, one board set up once it is heard again or dropped. The window had
its own copy of the rule; it calls gamerun's now (tools::net_frame::one_board_due).

And a window crash (net-window-cases w5, the full round): a window too slow for the room steps aside and watches;
10 s behind, it asks for every board again (this batch's) and the game stops to load them. The window's boards (each
part, its bus and context) are its game threads' own: one thread left first and its board went, while the staying
board's thread, in the one-board rules, still read it (Game::view: a bad memory access). gamerun's boards outlive its
threads, so it never did. Now no window thread lets its board go until every game thread has stopped
(Shared::parts_kept, its turn finished first so that none waits on it at a meeting).

And a hold at a hand-back's start (net-cases g22jo, a player slowed while another joins: the host stood 568 ms). From
the start of a hand-back's window no input is guessed until its frame is settled, so a player whose inputs lag far
behind (a slow PC behind in time) held the room that long; it passed before when the slow player lagged less there.
Old. A hand-back is never urgent: now one begins only while every input is in to 12 frames before (0.2 s:
Game::switch_may_start), else it waits a frame and asks again; a far player's usual distance (a few frames) never
stops one.

The test gaps, fixed with it:
- stderr was never read by any suite. gamerun and the window now count faults (tools/faults.hpp: a board failing, and
  every rollback refusal: too far back, past a switch, a frame a board hasn't kept, the boards saving different frames)
  and print "Faults: N (the first: ...)" at the end; every suite fails a machine with any (tools/faults-check.ps1, the
  internet tests' judge). A board failing on purpose (GAMERUN_TEST_FAIL) isn't one.
- A machine whose game stopped early still printed "0 hash checks differed" and passed; its board's failure is a fault
  now, and net-cases fails a machine with no fault count (never finished).
- A refusal now prints each board's part (active, since, saved, the frames kept) and the ring's cuts, and ROLLBACK_LOG=1
  says where each wrong frame came from (a guess, a held one, a last-held frame, the node check's run again): how the
  fourth cause was found.
- net-cases listed the cases failing only on the made-packet check (set aside until after 0.2.0) with the real
  failures, so a case already failing for it hid any new reason, and the suite always exited 1. Now listed apart
  ("NODE CHECK ONLY"); the exit code and the FAILED list are real failures only.

Network effect: one board with rollback only. A late shadow may be loaded a few frames later (after an earlier one);
after a hand-back as spoken, the first packets of that cabinet are waited for (its machine's are sent as they
leave: a one-way trip at most, once a switch). Nothing sent changes, no protocol change.

### One board after a catch-up: out of step, and a catch-up held by packets (2026-12-05)

net-cases g22jo (a player slowed while another joins, one board) went out of step now and then after the slowed
player's catch-up, every hash check from there; one run's catch-up stood ~6 s. Three causes, each found from the
machine's own logs, and a test for the gap (g38).

- **A catch-up's first saves raced.** A machine catching up runs without rollback, then turns it on: `rollback_from`
  (gamerun's g_rollback_from, the window's Shared::rollback_from) was set at the end of frame F to F + 2, the first frame
  to go back to, and its two saves before it (F + 1, F + 2's start) made by each board in its own frame end. But the
  boards run F on their own threads: one could already have finished F when it was set, another not, so one board saved
  at F and another didn't ("the boards saved different frames", then a going back refused). Now it is set to F + 3
  (tools::net_frame::kCatchUpRollbackAhead): every board is past F's end there and reads it at the same frame, and each
  board saves from - 1 and from - 2 itself (rollback_frame_end), not by Linked::wants.
- **A spoken seat's packet guessed before rollback was on.** The node check guessed a spoken cabinet's packet missing
  in a frame of the catch-up run (no rollback yet), and its real one, come later, asked to go back there (g22jo frame
  4960). Now no packet is guessed before rollback_from (OneBoardSetUp::rollback_from, NodeCheck::set_may_guess): it is
  waited for, as in a switch's window.
- **The packets a catch-up needs were thrown away.** A spoken seat's real packets were kept 600 behind its newest
  (kKept). A machine catching up runs frames far behind the room: by then the packets for its frames were gone, each
  waited for 2 s and guessed after all (the 6 s stand). Now a spoken seat's packets are kept until used, up to
  kSpokenKept behind (15 s at 8 a frame: a watcher further than CatchUp::kFreshBehind's 10 s behind asks for a fresh
  state instead; about 16 MB a seat at most, held only while that far behind). Tried first: 2,400 kept, too few (a
  catch-up from 10 s behind outran them: stalls, then a fresh state, then out of step: g22jo's first run with it). A
  packet older than every one kept (gone) isn't waited for: guessed at once. A wait over 0.1 s is said ("node check:
  seat N's packet S waited for T ms at frame F").

Test gap: g37 had a watcher falling 10 s behind on every board only (no rollback) and its one board never fell that
far. g38: a player slowed so long it falls over 10 s behind (every board's state asked for again, run on from it, its
seat taken back) while another joins, every board and one board, with rollback. Results: g22j 5 of 5, g38 2 of 2,
no wait over 100 ms; g22j's catch-ups 10-20 s; g38's last one 50 s at 1.03-1.04 times the game's speed (counted from
when it began watching, while the test still slowed it).

Network effect: none on the wire (nothing sent changes, no protocol change). A machine catching up turns rollback on a
frame later, and holds up to about 16 MB more memory while far behind.

### The continue screen's pick on a made cabinet (2026-12-07)

On a paid continue the game opens a pick of 4 (continue_pick_step 0x4B818: left/right move continue_choice
0x106242, written each frame into the link header at +37, the cabinet's own; ended by a button or the time out).
A one-board PC's copy of a remote cabinet must carry it. `tools/onepc-continue-pick.ps1`: two players at the gate
(build/linkstudy/joined-6250.state), every TIME out at 6300, board 1 pays a continue (coin 6540, start 6600; the
countdown takes a start only under 639, ~6531) and moves the pick every 37 frames (a move each press, 6641-7233,
picked at 7240); board 1 made from 6400, board 0 compared each frame against both boards whole (onepc-diff).
- With the rules (as a one-board PC runs): SAME in all 1,201 frames: a cabinet off play is run whole (a shadow),
  so its pick is its own code.
- `-SideRunsOnly` (no rules: side runs all along): differs from 6406, two frames after the hand-over, before the
  pick: a counter in board 1's block (0x140519, 0x140525: not its header, whose +0x24 holds 07 01 00 5F) one
  frame behind, the continue countdown's frames not followed. The reason the rules run off-play cabinets whole;
  for the made-packet work after 0.2.0 (memory lost-frame-notices).
Not related: link_frame_per_node (0x6F814) runs once, at start-up (from 0x11864: node 1 blocking, the others a
whole frame); hand-overs are mid-game, so made cabinets never meet it.

### The far hotspot's late shadow state (2026-12-07, kept for after 0.2.0)

net-cases g36o (one board; p3 a far hotspot: 60 ms each way, 40 ms of jitter, 1% lost): at the continue screen each
machine asks the others for their boards' states for the frame 30 after it wants a shadow (kAskAhead; NetPlay::ask_at
only checks the answerer hasn't passed it). A state goes once that frame is final there, then crosses the line: the
far one's came 12-70 frames after its frame, and every board was run again over them in one shown frame (~14 ms a
frame late): pauses of 0.2-0.6 s on the near machines (12 runs; the pace before this batch's sending gave 0.27-0.42 s:
run-to-run spread, not the pace). Every-board machines never ask states: only one-board (weak) devices meet it.
For after 0.2.0 (the owner's decision): ask a far machine's state further ahead, by its distance and the time a state
takes, so it comes before its frame (no re-run, no CPU needed); its cost, half a second more of side runs off play,
to be proved over every case. Spreading the re-run (slow motion instead of a pause, longer on a weak device) and a
catch-up on other cores (PCs with cores to spare run every board) fit less. Until then g36 has its own pause limit
(net-cases maxpause 800); everything else in it is judged as before. Tried and dropped: the pace set only from samples
taken while more waited to go (docs/sending.md).

### A window leaving with nobody wanting its board (2026-12-07)

net-window-cases w5 stood for good at its end: the window on one board, the others on every board, its run's end
(--frames) a parting announced 30 frames ahead. The window ended its run only once its board's state had gone to those
who wanted it; nobody did (every board there), so nothing ended it: it ran on past its parting, its own inputs stopped
there, and waited for them. Now a parting nobody wants a state of ends the run at its frame, as gamerun's leave_next
always did (the menu's Leave, which waits for the same, leaves at once there too). Nothing sent changes.

### A continue only its own board took: spoken for, its packets held back (2026-12-07)

The full round's net-cases g28o (four players, one board each, seat 3 timed out) failed once in six rounds: every machine
stood ~2.8 s, and a rerun stopped with a fault ("going back to frame 6066: a board hasn't kept it"). g34o's 1.6 s pause
the same round looked the same. With SPEAK_DEBUG=1 (new: our board's team and sync as they change, when our packets go at
once or once settled; each board's view of another back in its team):

- Seat 3's cabinet out at 5285 (its time up): its machine sent its packets at once (provisional), the others spoke for
  it with them, as built.
- At 6061 its continue: its own board's sync `20000002`, its own bit and nobody else's, team mask empty. No other board
  ever took it back (each had it out until its game over at 8570): a joining back only it had.
- `NodeCheck::own_frame` judged "out" by `out_of_team` on its own board, which counts its own sync bit as in: from 6061
  its packets went only once their frame settled here, which needs every seat's inputs. The others, still speaking for it,
  waited for them at a switch (no guessing there), and their own inputs for that frame weren't sent until they ran it:
  each waited on the other until the 2 s wait ran out (`node check: seat 3's packet 34255 waited for 2005 ms`), and the
  guess then made was gone back over across the switch: the fault.
- The others' "wanted whole" line said "its packets not coming" whatever the reason; it now names it (here "in another
  cabinet's team").

Fixed: `self_spoken::out_to_others`, a node in for the others only with its own bit in its sync or team beside another
node's (a handshake both ways; the two comebacks that both sides took, 1149 and 3536, had every node's bit). Its machine
sends at once until then. Unit test in tests/test_delay.cpp. Network effect: nothing new sent and no protocol change; a
machine in that half-joined state sends its packets at once (provisional, as when out), a few more datagrams there only.

### The spectator's window over the internet (2026-12-07)

tools/spectate-window-test.ps1 runs three windows on this PC and has said SLOW in every round. The internet cases
spectator-window and spectator-window-one (the UK Codespace hosting, India playing, only the spectator's window here)
judged the same window alone: every board, 4 slow seconds of 63 (the slowest 48.6 a second, one 174 ms gap); one board,
5 of 66 (the slowest 55.3, the longest gap 57 ms; the 220 ms pauses every second or two of 2026-12-04 gone). The local
test's SLOW is the PC running three games, not the spectator.

### A far cabinet arriving: the room standing (2026-12-13/14)

Two causes, two fixes:

- **The sending pace** (docs/sending.md, "A delay that jumps, and a send after a rest"): a delay's jump taken for a full
  line, and a send after a rest kept at a share the machine's other channels had taken since. The state a one-board
  machine asked for came 190 frames late, and the room stood 6-9 s in net-window-matrix one,every.
- **A player back from stepping aside sent its whole board to everyone** (net-cases g42o, new: 4 players, no rollback,
  the same player back at frame 7104 each time by `SPIKEOUT_TEST_SEAT_FRAME=2:7104:3000`, whose third part takes only a
  take from frame 3000 on, the seat taken back and not the first take; first seen in g37o -Players 4). A machine's
  backups start over once a state has been loaded (it was too far behind to run on), so on its return its first backup
  went whole (5-6 MB) to every player, none of it needed. About 14 s later the board a one-board machine asked for
  waited behind those on a 1 MB/s line, and the room stood 4.5-9 s (8.9 and 4.5 s without the fix; 9.3 s in an older
  run). Now, as at a join, every other machine makes its own copy of the returning player's board at its seat's new
  frame, so that machine's next backup goes to none (`NetPlay::own_base_only`, set in tools/net_frame.hpp; its copies
  of the others' boards go on). A machine that makes no copy (a spectator) gets the changes or the whole, as before
  (`own_taken`). `ASIDE_WHOLE_OLD=1` gives the old way. With both fixes g42o's longest gap on any PC was
  0.25-0.57 s, with 0 hash checks different and 0 faults.

Network effect: no format change and no protocol change. A machine sends less on returning from an aside, and paces
differently after a rest.

### A join that got no answer (issue 52, 2026-12-21)

27 tries in the reports to 0.2.1 went unanswered, 45 s each. In the two with a detailed log the host was there: its
punches (kPunch, five a second) came in through the joiner's own relay all along, and the joiner asked only straight, at
the addresses the lobby gave. Behind a router that uses another port for each address it sends to, those lead nowhere.

- Unanswered for 2 s, a joiner or spectator asks through its own relay too: back where the host's punches come from, and
  at the host's addresses; the straight ones go on, and a straight punch's address is asked at once. A join answered
  sooner never uses the relay. Players on a relay go on looking for a straight way (routes()); a spectator stays on the
  way that let it in, which is why the straight answer gets its 2 s first.
- A spectator not yet let in takes a welcome from where a punch came from as well: the room's host isn't seat 1 after a
  host change, and its welcome was dropped unless it came from an address the lobby had.
- kStatus has a byte more, the seats its sender reaches through its own relay: the others showed DIRECT for them. Read
  only if it is there, so the protocol number stays.
- The log says which ways were asked and whether the host's own packets came; the window says "The host is there, but
  hard to reach" or "it may have gone" after 15 s, and which of the two when it gives up.

Tests: tests/test_net.cpp, a relay on this machine (LocalRelay) and a host whose listed address leads nowhere: the join,
the watch after a host change (both failed before) and a straight join that never asks the relay. Not tried between two
real networks that block each other. Neither side having a relay is still no way in; a host really gone still no answer.

### A relay asked for again (issue 52, 2026-12-22)

The relay was asked for once, before a room was offered or joined, and a machine that got none had none for as long as the
room lasted. It happens: of 15 plain requests from new sockets here, 1 on the relay's port 3478, 0 on 53 and 6 on 443 got
no answer in 3.5 s of asking.

- tools/relay_keeper.hpp, the window's and gamerun's: on the internet without a relay, asked again after 3 s, then
  further apart (5 minutes at most), on a thread and a lobby connection of its own. Every port the lobby gives is tried
  in turn (3.5 s each) before it counts as failed; an asking still on is left alone. The log says why there was none.
- Come while waiting to be let in: the lobby is asked for the room again, so the host hears of the new address and we
  have the host's as they are now (Session::host_at).
- Come in the room: said in kStatus (six bytes more, read only if there), one more way for the others' routes.
- Come to the host: the lobby told ("update" with port and candidates). A lobby from before that ignores it: its half
  works once the lobby is deployed.
- An address the relay no longer keeps (437, a login a day old, or 10 minutes without an answer to its refresh) is given
  up and another asked for; it was held for good before.

Tests: tests/test_net.cpp (the late relay while waiting and in the room, the address lost, when to ask), lobby/test, and
two gamerun through the live lobby with SPIKEOUT_TEST_NO_RELAY_AT_FIRST=1 (with SPIKEOUT_TEST_RELAY_ONLY=1 on both and
the first on the joiner only: let in through its late relay).

### A host that has gone (issue 52, 2026-12-22)

A machine whose power or internet went leaves its connection to the lobby open for a long time: its room stayed on the
list and a join by its code was answered, with nobody there. The lobby (lobby/src/index.js, HOST_GONE) now takes a host
silent for 90 s as gone: every version of the game pings each 30 s when it has nothing else to say, from a thread of its
own, so that is three pings missed. The pings still don't wake the lobby: their time is the connection's own.

- Its room is hidden, not deleted: off the list, and a join by its code says the host has gone. Its next word or ping
  shows it again, under the same code.
- In progress, a player of it may host it under its code, as once the connection had closed.
- "whose" (a host back after losing everyone) is answered as before, the silent ones included.

No change to the game, so every version gets it as the lobby is deployed. Tests: lobby/test (HOST_GONE 8 s there).
