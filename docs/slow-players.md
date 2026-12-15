# Slow players: the plan (draft, 2026-11-24)

## Starting (hand-off for the session that builds it)

Read this file, then docs/netplay.md "Joins, big transfers and the link: the round of 2026-11-23/24" (what changed
just before: the seat's frame a multiple of 32, a joiner's state from several players, the transfers' pace, the
report request). The owner's rules that bind every step: gamerun and the window never differ in network play (one
shared code path, tools/*.hpp); every network change passes the full test list (both local suites, the spectator
tests, every internet case, the window tests, the report replays) before it is committed; say each change's network
effect; prove "same output" with hashes; commits only on the owner's word; the best design, never held back to stay
compatible with an older version (raise kProtocol).

Where each step works (the code as it stands):
- Catching up and "taken anyway": tools/net_frame.hpp `CatchUp::frame_end` (the "front"/"least" inputs, fix A's
  `kSpreadMost` and 1 s rule, the meeting `take_at` with `kMeetMost`, the "taken anyway" branch at "Not faster than
  the game"). Steps 2 and 4 replace most of it.
- Where the room is: tools/netplay.hpp `NetPlay::lead` (each other player's last input frame, half the round trip,
  their input delay) and `TimeSync` (the pace it drives). Step 2's room frame builds on `lead`, adding how long ago
  each player's last input came (Session's timing: `quiet_ms`).
- Taking the seat: src/net/session.hpp `Session::take_seat(at, frame, rate)` (kTake, the authority's seat frame,
  rounded to `kSeatFrameEvery`). Step 4's reserved seat is a seat that isn't taken: the authority already fills an
  open seat's inputs (`kOpenAhead`), and the lobby/status show seat states (`SeatView::State`).
- One board for a slow every-board joiner (step 3): tools/net_frame.hpp `AutoBoard` (`decide`, the window's Auto),
  and how a running machine switches (`one_board_due`, net_set_up_one_board in gamerun, the window's one_board_wanted).
- Cheaper one-board joins (step 5): tools/net_frame.hpp `JoinBases` (exact copies at the seat's frame) and
  tools/one_board.hpp (hand-backs, "held whole until the game is calm" after a set-up: ~50 s in an internet test,
  every rollback then re-running every board).
- Frame skip (step 6): the window's frame end, tools/spikeout.cpp `timing.on_frame_end` (the `unseen` path already
  draws nothing while catching up); `SPIKEOUT_NET_DEBUG=1` prints a frame's split every 300 frames (running, its end,
  waiting for inputs, side runs).
- Notices: the window's network status (bottom notices, the seat list); Session::log lines for gamerun.

Tests and tools: tools/onepc-tests.ps1, onepc-net-tests.ps1, spectate-tests.ps1, internet-tests.sh, the window tests
(net-window-matrix.ps1, spectate-window-test.ps1, onepc-window-test.ps1). A slow joiner on one PC:
`SPIKEOUT_TEST_CATCHUP_MS=N` (each frame caught up N ms longer); the room's longest wait for inputs is printed by every
gamerun ("longest wait for inputs", "Network: the longest a frame waited"). The players' reports: 131 "slow" and 4
"join" bundles of 2026-11-18..24 (each with the PC's numbers and the game's recording) to measure step 1 on real PCs.

The owner's rules (2026-11-23): both board modes; a player too slow for the room is moved to **watching**, never
kicked; the move is **automatic** (no question to the host); **both** the host and that player are told on screen,
when it happens and when the seat is taken back. The seat stays theirs while they watch (their character stands
idle, as on a disconnect).

Why: in the reports, about 5% of real catch-ups ran under 1.05x the game's speed. Today such a joiner is "taken
anyway" after 5 s: it gets its cabinet hundreds of frames ahead of itself, and the whole room stands still while it
runs them (3-16 s seen). A slow joiner in a one-board room ran the room at 19-30 fps (2026-11-23 tests).

## What a slow PC can and can't do (the facts the plan rests on)

- Catching up draws nothing, so it runs about 2.3x faster than playing (1.5x vs 0.64x on the slow test PC,
  docs/netplay.md "Catching up draws nothing"). A joiner that catches up at under 1.05x cannot play at full speed
  in that board mode at all: once it draws, it is slower still.
- A spectator runs every board too, at the room's pace (2 s behind). A PC too slow to play every board is too slow
  to watch every board. Watching only helps if it is cheaper than playing: on **one board** (spectators on one
  board exist: shadows from the players' backups), or with drawing thinned out (frame skip).
- So the order is: make the PC's work lighter first (one board, then frame skip). Watching is the last resort, and a
  watching slow PC watches on one board.

## Steps (in order; each one through the full network test list before the next)

### 1. Measure (no change to play)

On a weak setup, each board mode, both catching up and in play: per frame, game logic (every board, or one board
plus side runs), 2D, GPU frame, present, sound. Weak setups: this PC with the game held to 2 cores (CPU affinity),
`SPIKEOUT_TEST_CATCHUP_MS` (each frame N ms longer), and an Android or old-laptop number if one is at hand. gamerun
and the window both log the split once a second with `SPIKEOUT_FRAME_SPLIT=1` (new). Output: a table in this file,
which decides the thresholds below.

First numbers (2026-11-26, Z:\Emu\tmp\measure-split.ps1: the window matrix's two windows on this PC, seat 1 every
board and seat 2 one board, 9 ms apart, `SPIKEOUT_FRAME_SPLIT=1`, frames 3000-6000 averaged; "2 cores" = each window
held to two cores of its own). Milliseconds a frame (the game's 17.4):

| Setup | Board mode | 2D | GPU frame built | Rest (logic, sound, link, side runs, the meetings' waits) | Spare (waiting for the pace) |
|---|---|---|---|---|---|
| Whole PC | every board | 2.12 | 2.96 | 12.34 | 0.01 |
| Whole PC | one board | 1.97 | 2.23 | 3.85 | 9.37 |
| 2 cores | every board | 3.05 | 4.16 | 10.22 | 0.01 (23 fps at its worst) |
| 2 cores | one board | 2.99 | 2.87 | 5.38 | 6.21 |

Drawing on the game thread (the 2D line by line, the GPU frame built) is 4-7 ms a frame: what a skipped frame saves
(step 6). One board leaves spare time where every board has none, so a slow PC goes to one board first (step 3) and
skips frames after. The window thread (the 3D drawn on the GPU, the picture shown) runs beside the game thread: 2.5-3 ms
drawing, timed on one of its paths only (55-108 of each 300 frames: to complete). Still to measure: catching up, and a
real weak device (an old laptop, Android).

### 2. Where the room is (fix C; replaces fix A)

Today "caught up" and "too slow" are judged from the inputs received. Those keep pouring in for the seconds the
state was on its way, so a joiner gaining on the room can look like it's falling behind. Fix A (caught up once every
input-complete frame has been run for 1 s and the seats are within 30 frames) patched one symptom.

New (written 2026-11-25, `NetPlay::room_frame`, `CatchUp::by_room`; nothing new sent): every input datagram's
header already carries the sender's own next input frame (its "ack" of its own seat), backlog or not, and the joiner
reads it before its game has even started. So for each other player whose cabinet is a player's (not an open seat)
and heard from within 1 s: its own input frame, its input delay off, plus half the round trip and the time since that
datagram came, at the game's pace. The room's frame is the furthest of them (a player still catching up itself
doesn't hold it back). With it, the **backlog**: the most frames a player's datagram says exist that haven't come
here in order yet.

- **Caught up** = the backlog in (4 frames at most: one datagram's) and every frame whose inputs are all here run (to
  4 frames). What's left is only the wire, so a joiner with no input delay over a long line isn't asked to reach a
  frame it can't (the room's frame includes the transit). This replaces both "4 frames of the furthest input" and
  fix A.
- **Speed** = the gain on the room over the last 3 s (our frames run minus the room's progress), not the average
  since the start. A slow stretch no longer marks a joiner slow for good.
- **The meeting** = the room's input frame now + (the gap / the gain + 1 s) at the game's pace. Today's rule (ask for
  the cabinet from where we'll meet, the room playing on) stays, with this better measure.
- Not gaining 5% after 5 s of running: taken anyway, as before, until step 4 replaces it with watching.

Spectators keep today's rules (they talk to the host only, and run kWatchLag behind), and so does a player with no
estimate (nobody heard from for a second).

### 3. A slow every-board joiner switches to one board

If its gain is under 5% of the game's speed after 3 s of running (step 2's measure), an every-board joiner switches to
one board before going on: the same switch as the window's Auto board mode under load. Its own cabinet's board stays
whole, the others are made from side runs and backups. It then catches up again. Told: "This PC is slow for every
board: one board from now on" (player only; it changes nobody else's game).

Built (2026-11-26) as "one board from the seat", since one board can't make a joiner's catch-up cheaper (step 5's
finding: until its character is in, every board runs whole on one board too). The catch-up measures this PC's own speed
(`CatchUp::speed`: the frames that had their next frames' inputs here already, so none waited for the wire; at least
120 of them), printed as "this PC catching up, drawing nothing: N.NNx". Under `CatchUp::kEveryBoardSpeed` (1.6x: playing
costs ~1.5x catching up on the window's game thread, step 1's numbers, `AutoBoard::kPlayCost`; plus 5%), an Auto joiner wants one board at once (`AutoBoard::slow_catch_up`, its every-board time
guessed from that speed for the later verdict) instead of after 600 + 300 frames of play too slow. The window says "THIS
PC IS SLOW FOR EVERY BOARD: ONE BOARD FROM NOW ON" (6 s, the player only). gamerun: --net-auto-board, as the window's
Auto. Tried (build/t-i22/issue22.ps1 -JoinerAuto -NoHistory, four gamerun processes on this PC): a joiner caught up at
1.18x its own speed, so one board at once ("about 33.9 ms a frame" guessed for every board), set up 2,200 frames before
its seat; 0 hash checks differed on every machine, the room's longest wait for inputs 113-331 ms (the same range as
every-board joiners in these runs). A joiner slowed to ~0.6x (-JoinSlowMs 6) never gained: it watched (step 4), as it
should; one board wouldn't have helped it (step 5's finding). Then every local suite, leaver-first, the spectator tests
and the 7 window tests passed (hashes the same everywhere; "SLOW" only from several windows on one PC, as for step 4).
Internet cases: December.

### 4. Watching until it keeps up (both modes; the safety net)

Still under 5% gain after the switch (or already on one board): the joiner does **not** take its cabinet. Instead:

- It stays in the room as a player-in-waiting: its seat reserved, its cabinet empty (the authority fills empty inputs,
  as for an open seat), its character standing idle. No new kind of peer: the seat simply isn't taken.
- It runs the game on one board, showing it (watching), at most the room's pace. Every other machine plays on:
  nobody waits for a seat that isn't taken.
- If it falls more than about 10 s behind the room, it asks the host for a fresh state (the join's state path) and
  starts from there, rather than keeping everyone's inputs for ever.
- It takes its seat once it has held at least 1.15x the game's speed with the frame skip of step 6 on for 10 s (spare
  time measured per frame while watching), then catches up as in step 2 and asks for its cabinet from the meeting
  frame.
- Told, on screen: to the player, "Watching: this PC can't keep up with the room yet. You'll join automatically when
  it can." To the host (and the room), "<name> is watching until their PC keeps up". Then "<name> took their seat"
  to everyone.

The "taken anyway" rule is removed. A joiner either meets the room or watches; the room never stands still for it.

Built (2026-11-25, kProtocol 6): `CatchUp::watching` (by_room: not gaining after 5 s, it watches; a watcher never falls
back to the old rules), `Session::Status::watching` (sent; `SeatView::Joining::watching`, the seat list's WATCHING, a log
line on every machine as it starts and ends), `Session::ask_fresh_state` (10 s behind the room: kWantState to the
authority; the next only 10 s further behind from where that state left it, as a one-board host's state comes seconds
old). A state asked for while running is sent whole (`Peer::state_whole`): the joiner's chunked plan, which only a joiner
not yet started takes, had been sent to it (and to any machine out of step) and never came. The window shows the game
while watching (still unpaced, so the seat comes as soon as the PC can), with notices: to the player "WATCHING: THIS
PC CAN'T KEEP UP WITH THE ROOM YET · YOU'LL JOIN WHEN IT CAN", then "YOUR PC KEEPS UP NOW: TAKING YOUR SEAT"; to the
others "<NAME> IS WATCHING UNTIL THEIR PC KEEPS UP", then "<NAME> TOOK THEIR SEAT". No "stuck join" report while
watching. Measured (issue22.ps1 -JoinSlowMs 8, a joiner at ~0.55x): the room's longest wait 51-145 ms on every board and
one board (it was 1.6-2.4 s, taken anyway), hashes equal. The window (Z:\Emu\tmp\window-watch.ps1: a gamerun host, the
window joining by code with SPIKEOUT_TEST_CATCHUP_MS=16, ~0.70x): watched, its notice shown once, a fresh state each
~30 s, the host never waiting (0 ms, 57.52 fps). The window makes its boards and so its CatchUp anew at a fresh state:
`CatchUp::keep_watching` carries the watching on (it had said "stopped watching" and watching again each time).
Every local suite, leaver-first, the spectator tests and the 7 window tests passed on step 4; the internet cases wait
for December (Codespaces billing).

A seat promise (2026-12-02, protocol 13; docs/netplay.md "Every case at 4 players"): the meeting frame is a promise made
from a speed measured before, and a PC can then run slower (4 games on one PC: asked at 1.17x, ran at 0.68x; the room
reached the frame and waited ~70 s). Each frame short of its seat, the player (a joiner, or one back from stepping
aside) compares its own speed with the room's over 3 s (`SeatPromise`, net_frame.hpp, the window and gamerun); if the
room will get there first it asks the authority to move the frame later (only while still 60 frames short), or, not
gaining, to call the take off: the seat open again, the player watching as above, asking again by the same rules. So
nobody waits for a promise that can't be kept. A take called off turns rollback's guessing off until caught up again,
and the frame before the first guess is always kept (two faults found by it, in netplay.md).

### 5. Cheaper one-board joins

Today a one-board joiner runs every board whole until its player is in (about 80 s through a join). Hand the other
cabinets back to side runs as soon as the state is loaded and their bases are in (item 3's join bases give exact
copies at the seat frame). The 2026-11-22 late-joiner desync came from handing back early without those bases. With
them, the hand-back is at a known, exact frame. Proved by the node check and hashes against every board whole.

Found (2026-11-26, not built): it can't be earlier than the joiner's own character in the game. Side runs make the other
cabinets from this board's world (their records' bodies copied from this board's own), and a cabinet in attract or
character select has no world: handing back before that was cause 1 of the 2026-11-22 desync (docs/netplay.md "A late
joiner on one board going out of step at a hand-back"), proved then, and the join bases don't change it. What holds the
hand-back, logged with `ONEBOARD_WHY=1` (every 300 frames, each cabinet: this board whole, a player's time low, a
cabinet out of the game, its mask differs, ours not in yet, a coin or start coming) on issue22.ps1 -JoinerOne: the
catch-up (every board whole: there is no world here to make the others from), then "ours not in yet" until the joiner
reaches its seat frame and its character enters (~30 s in that run, the select screen's), then the room's own trouble
(players' time low, coins). The ~80 s are those, not a rule to loosen. So a slow joiner's cheaper path is: catch up on
every board drawing nothing (already ~2.3x cheaper than playing), then one board from its seat (step 3), handed back
once its character is in; the frames between its seat and that are where step 6's frame skip helps.

Tried next (2026-11-26, the owner's "best way"): one board around another seat (a player already in the game, as a
spectator's one board is), the joiner's own cabinet run whole beside it, so that its own character needn't be in. The
experiment first (ONEBOARD_JOIN_CALM, not kept): a room on one board (issue22.ps1 -OthersOne -JoinerOne -NoHistory)
with a cabinet out of the game kept whole and not holding the others, coins and starts no trouble. It fails for a
game reason: a join takes every cabinet out of play, not only the joiner's. The host's own board read mask 0 and left
the game's mode for ~2,700 frames (~47 s) while the third player joined (the linking screens, every cabinet's), and
the made cabinets' packets differed from the real ones at once (node check, frame 102957: +127/+327/+727 e6 real, e1
made; the hashes stayed equal only because the shadows came and replaced them). So during a join there is no board
in the game to build the others on, on any machine: every one-board machine in the room runs every board whole
through every join (~60 s from the coin to the hand-back in that run), the joiner's included. The only way left would
be side runs that follow the join's own screens (a cabinet made while out of the game), not exact today and a large
change; not planned. Frame skip (step 6) is what lightens those seconds, for the joiner and the room's one-board PCs.

Measured then (2026-11-26): what every board costs out of play against in play. GAMERUN_COST_EVERY=300 (gamerun: board
0's time a frame every N frames, its mode and players; a --net-replay then runs its boards in turns, as one thread
would) on issue 22's room (build/t-i22/rec1383, 4 boards, 101,457 frames, --no-2d --no-sound, i7-8700K): in play
(mode 7, players in) 22.0 ms a frame on average (198 samples); out of play, the join and continue screens (modes 3, 5,
13, 15) 19.9-23.5 (mode 3, 103 samples, 21.3). The screens are no cheaper: a PC that can't run every board in play
can't run them either. And they are a third of that game: 103 of 338 samples in mode 3 with nobody in (~9 of its 29
minutes), every one-board machine running every board meanwhile. So one board only pays off if side runs can follow
those screens: the large change above, the only real step 5 (decided by the owner, see the plan's order).

Found and built (2026-11-27, side runs following the screens out of play). Measured with tools/onepc-diff.ps1
-NoShadows (two boards from build/onepc/mash-5990.state, board 1 made from 6000, every player's time poked to 30
frames at 6500: a time over at ~7145, continues, a game over, a new game):

1. **A made cabinet never took its frame interrupt.** The decrementer's interrupt (0x4878, once a frame) reads the
   cabinet buttons (0x5114: 0x100110 held, +4 new, +8 released, +0xC toggled) and calls the hook at -32744(r13)
   (0x11D54): frame_2d_jobs (0xB4AC: the 2D picture manager's slots aged, wipes, the credits' roll, queued picture
   requests), the coin meters (0x11280), and outside the test modes the coin count (0x10B04), start_buttons (a START on
   the continue screen or in attract: a credit spent, a continue, a new game), the statistics and PLEASE WAIT /
   LINKING NOW. Side runs take no interrupts (only its vblank count and countdowns were added at the frame's end), so a
   made cabinet on its continue screen ran out of picture slots and the game halted itself (0x8704, cpm_pic_get's
   "run out" loop: "side run ... 00008704: block budget used up"), and its START could never be seen. Built:
   Cabinets::frame_interrupt, in the tasks side run at its drawing's vblank wait, or after its frame's work for a
   cabinet past the wait for good (most frames); its cycles not counted in its world step (lost frames are judged
   without them). The halt is gone. ONEBOARD_NO_INTERRUPT=1 for the old behaviour.
2. **A screen change costs frames the side-run model doesn't place right.** Entering the continue screen the made
   cabinet's world step took 3.9 M cycles (count 5965); the real board 1 lost one frame (7150, its logic counter
   0x174C then 0x174D at 7151), the model one count late (7151): the first difference, the staying board a count
   behind from 7153. The same family as the strict finder's open "a cabinet's own frame timing" (4131/9068).
3. **A new game loads its stage over several frames.** After the game over the bot's START began a game: the made
   cabinet's flow called stage_coli_load (0x50154), which waits for the next frame (wait_vblank 0x36E04, LR 0x50180)
   inside the load: a side run can't span frames, so it stopped there (0x36E08, block budget).

So the design (2026-11-27): the changes of screen (a time over, a continue's end, a START: a join or a new game with
its stage load) keep the real board (a shadow, as before, its trouble seen ahead: a player's time low, a coin or start
coming, a continue's countdown ending); the steady screens out of play (waiting on continue, game over, ranking,
attract) go back to side runs, which (1) now makes possible. The hand-back rule "every cabinet in the game's mode"
becomes "every cabinet run whole here steady on its screen" (no mode change for the calm frames).

Option 3 checked (2026-11-27, the owner's "any other real fix"): a cabinet out of play speaks for itself (its own
machine runs it whole anyway; the others build its packet from the few fields the game reads, sent with its inputs,
guessed "as before" and put right by rollback), no side run for it at all. What the game's code says, and what two
boards measured (mash-5990.state, only player 2's time run out at 6500):

- **Who waits on whom.** The wait rule (0x6DBE0) and the error checks (0x741A8, 0x7435C) go over sync_flag's nodes
  (0x14002C) only. Measured: through the continue screen (7145-7347) player 2's cabinet stays in the team (mask c0)
  and in sync; at its game over (7347) the playing board's team mask and sync_flag drop it (80, 0x80000001), and from
  there nobody waits on it or checks it: ranking, attract, its demo.
- **What the others read of a cabinet out of the team.** Both copy steps (0x6EFD8 headers, 0x6F0A0 records by count)
  take every node, but every read of another node's copy (about 70 places, listed through the node table) is either
  over the team or sync nodes only (the times, play_time_frame, join_flag_ack, the script's player tests, the checks)
  or reads only header words (+4, +6, +8, +0x10..+0x18, +0x25/+0x26, +0x2C, +0x3C..+0x5F) and the record's flags word
  (+0x100), +0x10, +0xD4..+0xDC (the select, team and join screens, the join handshake, player_join_enter/leave).
- **How often those change** (board 1 out of the team, 7350-9900): besides its counters (header +0, +0x1C, +0x58,
  record +0xD8..+0xDC, one up a frame: predictable) and its buttons (+4: already every machine's input), 116 frames
  in 42 s, most of them the attract demo's player word (+0x10) and screen changes, then its join's handshake (every
  4 frames for ~70 frames while it loads).
- **A join takes only the joiner out**: board 1's START at ~9067, its handshake (mode 5) to ~9850, board 0 in play
  (mode 7) all along; the team took it back at 9700, 150 frames before its stage load ended.

Verdict: option 3 holds for every screen out of the team (ranking, attract, its demo, a joiner's handshake until the
team takes it), with these to build: (1) RAM the game never reads differs between machines (the unread parts of an
out-of-team node's copies at 0x140400 + 0x300 n): the room's state hashes and transfers must leave exactly those
bytes out (a rule from the shared sync_flag), or every record would have to be sent (its demo changes them every
frame: rollbacks without end); (2) the join package (the giver's part +0x900..+0xBFF, area_state etc.) from a made
giver: its link side run keeping what join_package_save writes, made from this board's world (the same on every
board); (3) the edges stay with the real board: the continue screen is in the team (made exactly by side runs, now
possible with its interrupt; a shadow at a time over and at its end), and so are the joiner's ~150 frames in the team
while its stage still loads. Rollbacks: about one a second out of the team (screen changes), each the owner's
latency, none for the others' cabinets in play.

Proved (2026-11-27, gamerun --self-spoken N@FROM, tools/self_spoken.hpp, a hook at the link's handshake 0x6DCB0,
right after the copies are made and before anything reads them): the same two-board run twice, board 0's RAM hashed
each frame from 7340 (--ram-hashes) with node 1's unread record bytes left out (RAM_HASH_IGNORE: its copy's record and
the four records of its received part, but the read words); in one, board 0 saw node 1, whenever out of its team and
sync, with every other byte of its records zeroed (from 7348, its game over, to 9659, the team taking it back after
its START: ranking, attract, its demo, its join's handshake). 2,561 frames, no difference: board 0's game reads
nothing else of a cabinet out of the team. (Its header was left whole: it will be sent whole, its words change
rarely.) Then its header's counters tried the same way: its count (+0x1C) is never read (2,561 frames equal again
with it zeroed too: tools/self_spoken.hpp kCounters), but its frames (+0x00) and its header's number (+0x58) are:
each zeroed, board 0 parted from the real game 5 frames on (+0x00: the link takes comm_timer each frame from the
+0x00 of the copy 0x14000C points at, whoever's that is). Both go up one a frame, so a guess carries them.

How it is built (2026-11-27, the design): no new transport. Every machine already sends its own board's node (its
link packet's first 0x900 bytes) to the others, reliably, each packet numbered alike on every machine
(tools/node_check.hpp, Session::send_node), and NodeCheck's step 3 (off for cabinets in play: their packets change
every frame, and correcting them over distance failed, docs/netplay.md) already puts a real node into the ring's packet
as it leaves (patch) and goes back (rollback) when one comes later and differs. For a cabinet out of the team: its own
machine sends its nodes as soon as they are made (not once its frame is settled, a round trip later; a frame run again
that changes one sends it again, as now); a machine making it runs nothing for it (no side runs, no board): each of its
packets is its real node if come, else the last real one with its frames and header number one up a packet (and its
record for the next count from its last, its count in it); a real one come later that differs in what is read (its
header but +0x1C, its records' read words) sends rollback back to that packet's frame. Rollback only (a room without
it keeps today's way); its unread bytes may differ between machines, which net_hash leaves out.

Built and run (2026-11-27, uncommitted): NodeCheck set_spoken / guess / read_differs / set_send_now / own_frame,
Cabinets speak (no side runs; a shadow handed back as spoken without a seed), the rule in one_board's rules_each
(out of this board's team and sync 30 frames, its real nodes coming, no coin or start of its own coming, this board's
own cabinet in the team), ONEBOARD_NO_SPEAK=1 off, SPEAK_DEBUG=1 each wrong guess's first read word. The guess learned
from the runs: a link's data packets come every 6 numbers with two cabinets (its pace taken from its last two real
nodes), and an out-of-sync cabinet writes no records (its counts stand still): only +0x00 and +0x58 move. Two
machines on one board (Z:\Emu\tmp\s5\speak2.ps1, the host's player out at 4500): spoken from its game over (5402)
through ranking, attract, its START (shadow), its handshake (spoken again), whole when the team took it (6699), side
runs from 7473: 0 hash checks differed on both; 14 wrong guesses (its frames counter standing still on loading
screens, one player word) against 390 to 736 before the guess was right. New cases tools/net-cases.ps1 g26o / g27o
(three players, one timed out): spoken as wanted, 0 hash checks differed, but the node check flags the third cabinet's
made packets around the rejoin (6660-6690); with ONEBOARD_NO_SPEAK=1 g27o flags made packets too (8736, 32 bytes), so
at least part is the known false-alarm family (G24: made packets compared from guessed runs). To sort out next.
Later (2026-11-27): fixed the made-packet alarms of runs gone back over (NodeCheck::forget_made_from), the count +0x1C
now guessed and compared (read at a rejoin), and an out cabinet's coin/start keeps it whole until the team takes it
(kJoinGiveUp 1200). g26o, g27o, g29o (4 players, two out) pass. OPEN: g28o (4 players, one out) stands still: gdb
(Z:\Emu\tmp\s5\hang.txt, Z:\Emu\tmp\s5\hangwatch.ps1) shows p2's board threads all in Turns::pass (the parallel
barrier), one board thread gone, after a shadow of board 2 loaded at 7605 that kept being "guessed wrong" (asked again
every 30 frames: 7545, 7575, 7605); next: why that thread ended without Turns::finish freeing the barrier, and why the
shadow's frames kept being guessed wrong (an out-of-sync board's count far from the staying board's: a hand-back's
stop point, logic + ahead, is meaningless for it). Also: the hand-back stop for an out-of-team board.
Fixed then (2026-11-27, all proved by runs):
- g28o's stand-still: a machine whose own player was joining back (its handshake: its own sync bit only) took every
  other cabinet, in play, for out of the team and spoke for them. Now spoken for only by a full member (fighting, its
  own bit in its team mask and sync) or with everyone out (attract).
- The attract stall, two causes: (1) "settled" (every input in, none guessed wrong) left out guessed packets: a
  switch (a shadow loaded, pinned) came on a frame thought settled, a guess before it then found wrong, rollback went
  back past the switch, and the board's load failed ("save state: expected spikeout save state 1"). Guessed packets
  now count (InputTable::packet_guessed / packet_confirmed from NodeCheck): never waited for (a blocking wait did:
  every pair stood still), asked by the state answers and the switch's wait (packets_unconfirmed_through), which try
  again later. (2) Both machines speaking for each other, then linked by attract: each sent its packets only once its
  frames settled, which waited for the other's packets. A machine now sends them as made for kSendNowAfter (600)
  frames after its cabinet comes back in the team.
- A board failing (any error) no longer leaves the others waiting at the meetings for good: tools::Turns::abort stops
  every board, each ending "the game stopped: board N failed: ..."; the machine leaves with a goodbye (the others play
  on); the window's board threads catch errors too (they didn't: it closed with no word). GAMERUN_TEST_FAIL=B@F tests
  it. Rollback says at once if it ever goes back past a switch ("rollback: going back to frame ... past the switch").
Proved: 30 pairs in attract with everyone out (60 machines), none stood still, 0 hash checks differed; g26o-g29o.

Was open: a room all out of play (attract) left as before, after one stall seen there (both machines speaking for
each other, then asking each other's board at once; the host's port one packet off, 4915 sent for 4914).

### 6. Frame skip in play

A machine behind the room (time sync says behind by more than 2 frames, or its last frame went over the frame's
time) runs the next frame's logic and sends its inputs first, and skips drawing that frame: 2D, the GPU frame,
present. Sound is never skipped. At most 1 skipped frame in a row (30 fps at worst): the logic stays at full speed,
so nobody waits. The player sees a lower frame rate instead of the whole room slowing. Shown in the FPS corner as
"FRAME SKIP". Off when the machine has spare time again for 2 s.

Built (2026-11-26): tools/frame_skip.hpp (`FrameSkip`, the rule; unit tests in tests/test_delay.cpp), used by the
window's shown board (tools/spikeout.cpp, at each frame's end after its pace): on when a frame ended past its time
(pace_now's `paced_late`; time sync's "far behind, unpaced" counts as late) or more than 2 frames behind the furthest
player (NetPlay::lead); off after 120 drawn frames in a row each with 0.5 ms or more to spare and not behind (a skipped
frame's spare time not counted). A skipped frame draws no 2D lines, builds no GPU frame and wakes the window for
nothing; its texture rows stay marked for the next frame drawn (Real3d::take_written_rows). Catching up and on to our
seat reset it; a rollback's quiet re-runs aren't paced and aren't measured. The window logs each turn on and off
("frame skip on at frame N (... ms late, ... frames from the furthest player; ... skipped so far)"); "FRAME SKIP" after
the FPS, or alone with the FPS off. Tests: SPIKEOUT_TEST_DRAW_MS=N (each drawn frame N ms longer: a PC slow to draw),
SPIKEOUT_NO_FRAME_SKIP=1 (measured, never skipped), Z:\Emu\tmp\window-skip.ps1 (a gamerun host and bot, the window
joining by code). Gamerun draws nothing in network play, so it has nothing to skip: the game and what is sent are the
same either way.
- The window drawing 14 ms longer a frame, frame skip on: the room at 57.52 frames a second (the host's pace), the
  window running 55-60 frames a second and showing 29-31, the longest wait for its inputs 0 ms, 0 hash checks differed.
- The same with SPIKEOUT_NO_FRAME_SKIP: the whole room at 50.45 frames a second (the window 46-48, holding everyone
  back), 0 hash checks differed.

### 7. A player already in play who is too slow

In order: frame skip (step 6); then one board (Auto); then, if the room is still held (it waits for this machine's
inputs over 100 ms a frame, for 5 s), the move to watching as in step 4, its seat reserved, character idle, the same
notices. It takes the seat back by the same rule as a joiner.
While watching (here and a step 4 joiner's), that player's picture is dimmed (the spectator switch's dimmed cover)
with a line over it: "WATCHING: THIS PC CAN'T KEEP UP. YOUR SEAT IS KEPT"; the game goes on behind it. The dim lifts
when the seat is taken back (owner, 2026-11-26). Local only: nothing sent changes.
The same dimmed cover, built with it (owner, 2026-11-26), each only once the player's buttons have done nothing for
0.5 s (no flash at a short hitch): the room waiting for a player ("WAITING FOR NAME", up to the drop); this machine
hearing nobody ("CONNECTION LOST, RECONNECTING"); this machine put back from the host's state ("GETTING BACK IN
STEP"); a host change ("NEW HOST"). Not over the menu in network play (the fight goes on behind it), not for frame skip
(still playing), not in single play.

Built (2026-11-26, as written; tests below):
- The rule, tools/net_frame.hpp `SlowPlay` (the window and gamerun the same): over 300 frames (~5 s) this PC's own
  time a frame (its run, the waits for the others' inputs and for its other boards at the meetings not counted: Auto's
  measure, `AutoBoard::last_work_ms` / `busiest_last_ms`, gamerun's `last_work_ms`) over 1.05 of a frame's time, and the
  room held meanwhile (the furthest other player's game, NetPlay::room_frame, moving under 0.95 of the game's speed).
  Not while Auto can still go to one board (`AutoBoard::may_switch`: that comes first), nor in the 20 s after taking
  a seat. A PC that is slow but not holding anyone keeps playing; a room held by someone else doesn't move a fast PC
  (its own time is short).
- Stepping aside, src/net/session.cpp `Session::step_aside(F)` (kAside, kProtocol 7): told 35 frames ahead (as a
  parting), our inputs ours to F, our cabinet open from F + 1 on every machine (`cabinets[s]`, the seat a joiner's:
  SeatView joining, kept for us), our board's state at F's end to every machine (the parting's path: one-board
  machines run our cabinet whole from it, `SeatNews`). Here, from F + 1 a joiner of our own seat (`become_joiner`:
  late, no mine_from; our inputs held as a joiner's), catching up as a watcher (step 4's CatchUp: shown, unpaced,
  fresh states when 10 s behind), and the seat asked for again by the same rules (kTake, kTaken). NetPlay's
  `cb.aside`: the seat's inputs none from F + 1 at once (as a drop's), its board whole from F (as a parting's); no
  drop, the player stays.
- The authority (empty cabinets' inputs, seats handed over) is never a seat open to a joiner: a host stepped aside is
  passed over for the lowest seat still playing (Impl::authority), so a slow host neither fills the room's empty
  cabinets late nor answers its own request for its seat; `ask_fresh_state` works for a host so (it asks that seat).
- Notices: the room's "NAME IS WATCHING UNTIL THEIR PC KEEPS UP" and "NAME TOOK THEIR SEAT" (step 4's, from the seat
  states); the player's own "WATCHING: THIS PC CAN'T KEEP UP · YOUR SEAT IS KEPT, BACK WHEN IT CAN".
- The dimmed cover (the spectator switch's, Menu::set_switch_cover): "WATCHING · THIS PC CAN'T KEEP UP · YOUR SEAT IS
  KEPT" (or "... WITH THE ROOM YET" for a joiner); "WAITING FOR NAME (nP)..." once the shown board has waited half a
  second for inputs (the seat with the fewest in), "CONNECTION LOST · RECONNECTING..." when none of the others has
  been heard from for a second; "GETTING BACK IN STEP..." while a resync is pending. A host change needs no line of
  its own: the room waits through the drop, which "WAITING FOR" covers.
- Tests: SPIKEOUT_TEST_PLAY_MS=FROM:MS[:UNTIL] (each frame from FROM, to UNTIL, MS longer here: a PC slowed in play);
  both programs log "stepping aside after frame F" and "stepped aside at frame F: watching, the seat kept"; the window
  logs each cover as it changes ("cover: ..."). build/t-i22/issue22.ps1 -SlowPlay FROM:MS[:UNTIL] -SlowWho NAME
  (host, early1, ...); Z:\Emu\tmp\window-step7.ps1 -PlayMs FROM:MS:UNTIL (a gamerun host, the window joining).
- Found and fixed on the way: a host given its seat back (kTaken, the seat its own from a frame ahead) was the
  authority again at once, while its frames up to that one were still to be filled and it couldn't (its own seat,
  not yet its own): every machine waited for good (issue22.ps1 -SlowWho host, 225 s). Now a seat counts as playing
  (for the authority) only once its stream has reached the frame it was handed over at (`settle_open`, the same point
  on every machine; only the filling machine cleared `open` before). The same gap, hidden, for an ordinary joiner
  taken while the host was gone.
- Proved (2026-11-26, i7-8700K, four gamerun machines from issue 22's room, bots, rollback 12, every board):
  - a player slowed 25 ms a frame (to ~0.4x): stepped aside after a 5 s measure (37.7 ms a frame, the room at 0.39x),
    the room at full speed again at once, the slow PC watching (fresh states at 10 s behind), its seat taken back
    when fast again; the late joiner joined and took its seat meanwhile; 0 hash checks differed on all four.
  - the host slowed the same: stepped aside (37.6 ms, the room at 0.40x), the authority passed to seat 2, the late
    joiner given seat 4 by it, the host given seat 1 back at frame 106,688; 0 hash checks differed on all four.
  - the window slowed 25 ms a frame: frame skip on, then Auto's one board (29.6 ms a frame on every board), still too
    slow: stepped aside (29.8 ms, the room at 0.51x), the notice and the dimmed "WATCHING · THIS PC CAN'T KEEP UP ·
    YOUR SEAT IS KEPT", back once fast (the dim gone), the host's longest wait for inputs 58 ms, 0 differed.
  - A measure of 300 frames held the room 13 s before stepping aside (a slow PC runs them slowly): 5 s now.
- The room while a slow PC decides (2026-12-05, net-cases g18o; kept as it is for now, the owner: "see how players
  think"). From its slowing to its step aside (two 5 s measures, then told 35 frames ahead: in g18o frames 6000-6296,
  ~13 s) the room runs at the slow PC's speed (~0.4x), and the others run at rollback's edge: time sync moves a frame
  at most half a frame later, the slow PC needs ~1.6 frames more, so they guess its buttons ~13 frames ahead (the
  12-frame window) and each wrong guess goes back that far. On one board with side runs that is ~20 ms a frame run
  again: 150-300 ms stands, and at the continue screen's shadows (a wrong guess, a second, then the late states, one
  after another with no frame shown) 0.52-0.56 s on the host and the other player. A player sees slow motion with
  stands and the slow player's character jumping, then full speed once it watches. gamerun counted re-run frames as
  shown until 2026-12-04 (each re-run cut into short gaps), so this was always so, not new.
  Input delay can't help (a head start, used up in ~0.3 s by a PC 35 frames a second short). Offered, not built:
  (1) stepping aside in ~1.5 s when clearly slow (its own work over 1.3x a frame, the room under 0.8x; the 5 s
  measures for the borderline), the risk a false step aside at a 1.5 s slow spell; (2) time sync holding harder only
  while a player's game is over 8 frames behind (transit and the plan's offsets already off), so the deciding
  seconds are slow motion without the stands. net-cases judges an -Aside case's other machines' pauses inside the
  held stretch (the slowing's first frame to the step aside) as notes, each gap from SPIKEOUT_STUTTER_LOG's lines;
  after it, as every case.
- Back only once it keeps up (2026-12-05, the internet case oneboard: one board a PC, no rollback, the UK host at 25.7 ms
  a frame stepped aside, the others stood ~2 s for its board's state from 140 ms away, and in that stand it was
  "caught up" (it was at the room's frame: the room had waited for it) and asked for its seat 46 frames later, as slow
  as before. Kept going, it would step aside again every ~30 s, the others standing ~2 s each time). A watcher (stepped
  aside, its take called off, or run on from a fresh state) now proves its pace first: `CatchUp::work`, each frame's
  own work measured as SlowPlay measures it, over a measure of SlowPlay's length (5 s, at least 60 frames, one with a
  10-frame spike let go) at most a frame's time a frame (stepping aside was over 1.05x of it); only then do "caught up"
  and "gaining" ask for the seat. A PC still slow watches on (fresh states each 10 s behind), as step 4 meant. Found
  with it: the ask in that case went out on the step aside's own frame, before the session had stepped aside, so it was
  dropped and never sent again (the seat lost for the game); a proved pace takes 5 s, so it can't come that early now.
  The window's joining screen also covered the game while watching (its "seating" stage is every watcher's, waiting
  for no cabinet yet): the game is shown under the watching cover now, and the window logs the joining screen's
  comings and goings. net-cases g37 (slowed 3000-6000 with a 1000 KB/s uplink, no rollback: the room stands for its
  state) and every -Aside case: the seat back only once the slowing has ended.
- A fast PC judged slow (2026-12-05, the internet case oneboard run again): this PC (i7-8700K) "took 22.7 ms a frame"
  and stepped aside, while its whole process used 47 s of CPU in 83 s on every thread. On one board the other
  cabinets' side runs wait for their players' buttons inside the frame's meetings (`held_wait_seconds`, ~5 ms a
  frame for a 140 ms player without rollback), and that wait counted as this PC's work, for SlowPlay, Auto and frame
  skip alike. Taken off now (gamerun and the window, the staying board only; the count atomic, read by other boards'
  threads). Before the pace proof above it came back at once; with it, such a PC would have watched for good.

## Network effect

- Step 2: joins judged differently. No change to what is sent, except the inputs carrying their send time, which
  they already do (TimeSync). Same build id rules.
- Step 3: one board on the joiner only: nothing changes for the others (one board is already allowed in any room).
- Step 4: a new seat state (reserved, not taken) the host and the lobby show; a protocol bump. The room never waits
  for a joiner again.
- Step 5: when a one-board joiner hands back. Same messages.
- Step 6: local only (drawing). Nothing sent changes; no protocol change. A slow PC no longer holds the room back by its drawing.
- Step 7: a protocol bump (kProtocol 7, kAside): a slow player steps aside for the room, its seat kept; the authority passes over a host that has stepped aside. The dimmed cover is local only.

## Tests (each step, before the next)

- issue22.ps1 with `-JoinSlowMs` (a joiner slower than the game), `-JoinerOne`, `-OthersOne`, and with the game held
  to 2 cores; every combination of board modes. Checked: the room's longest wait for inputs at every join (under
  0.2 s), hashes equal, the notices said on both sides.
- A new in-play slow test: `SPIKEOUT_TEST_SLOW_MS=N@FRAME` (a machine becomes slow mid-game) for step 7.
- Both local suites, the spectator tests, the internet cases, the window tests.

## Frame skip's measure and its checks (2026-11-28)

The owner's fast PC (i7-8700K, GTX 1080, 100 Hz) showed FRAME SKIP hosting an internet room of four, and kept the
label in single play after leaving. Found: every room of linked cabinets starts with the game's boot, and in it the
game's network test (`test_network`, from `link_init`: each board spinning on the network board's busy bit,
0xC0010110), ~90 frames of ~20 ms on that PC, LAN and internet alike (plain linked boards in gamerun skip it: they
aren't set up as a team). Leaving the drawing out there didn't speed the game at all (41 frames a second skipping, 42
not): the time is the boards', not the drawing's. Now (tools/frame_skip.hpp): the measure is the wall clock from one
pace to the next less the wait for the other players' inputs; a room's first 600 frames (its boot, as Auto) aren't
judged; once on, the next 60 frames are compared with the drawn frames before: off again if half the drawing left out
saved under half its time (backed off 10 s, doubled up to ~2.8 min), or if the drawn frames already fit well (the
slowness passed); the label cleared on leaving the room. Tested: tests/test_delay.cpp, tools/frame-skip-window-test.ps1
(fs1-fs3). Drawing only: nothing sent, the network game unchanged. To do: the network test's busy-bit poll gone round
at once (exact, as the vblank waits), which would make every room's start ~1.5 s faster.

## Frame skip stuck on for a joiner (2026-11-29)

The owner's two windows, an internet room of four, the second joining: FRAME SKIP from 60 frames after its catch-up to
the game's end, the game at 57.7 frames a second all along. Reproduced at once (a gamerun host with rollback, the
window joining with none, every board). Two faults:
- **The measure took waits for the other players as this PC's work.** Only the shown board's own wait for inputs was
  taken off; its boards wait for each other at the meetings, and the other boards there were waiting for the host's
  inputs: ~13 ms of the shown board's 17.4 a frame, its own run ~2.5. Now the frame's run is counted as the busiest
  board's own work (its run less its meetings' waits: AutoBoard's measure, SlowPlay's too), the rest of the frame (its
  end, drawing) as measured. That joiner: ~4 ms a frame, frame skip never on. A board really slow on this PC still
  counts (the busiest's own work).
- **Once on, it went off only if the frames still drawn came under kOff** (85% of a frame). A PC at ~16 ms a frame,
  under a frame's time when drawing all of them, never got there: on for good. Now a trial every kTry frames (~21 s):
  off, every frame drawn, its average from the trial's own frames; still over a frame, on again at once and the next
  trial twice as far (to ~2.8 min); kept up for kTrialFrames drawn frames, off. Log: "frame skip off at frame N for a
  trial", "frame skip stays off at frame N".
Not a fixed wait after a join: those frames' slowness was the measure's fault, and real one-offs are left out already
(over kSpike frames). Tests: tests/test_delay.cpp (a PC a little faster since it came on: off at its trial; still too
slow: on again, the next trial twice as far); tools/frame-skip-window-test.ps1 fs5 (a joiner in the owner's room:
never on), fs6 (slow to draw to frame 1500, then ~16 ms: off at its trial), fs2 (still slow: its trial back on).
Drawing only: nothing sent, the network game unchanged.

## Rollback switched off with guesses not settled (2026-12-13)

net-cases g38e with 3 players: a slowed player, stepped aside and on its way back, ran with the room (guessing) when its
cabinet was called off ("not taken after all"). It went out of step for good, and no check said so but the node check.
Three faults (the third found by -Players 4 g18o the same day):
- **Rollback was switched off at once** (rollback_from ~0: no guesses, no history while watching) with frames just run
  on guesses. One of them, 6943, was found wrong a moment later; nothing goes back while rollback is off, and when it
  came on again (7233) that frame's history was long gone: "guessed wrong, too far back to go". Stepping aside switched
  it off the same way. Now (tools/rollback_end.hpp, the window and gamerun the same): no new guesses from three frames
  on, the history kept and gone back in until every guess is settled, then off and watching (a few frames; 600 at most,
  then off with a fault noted).
- **The machines' check stopped for good.** A frame's hash waits until the frame is settled; held up longer than the
  table keeps its inputs, it never can be, and every later hash waited behind it. Such a frame is let go now ("never
  settled before its inputs were let go: not sent"): the next ones are compared, and a machine out of step is put right
  from the host's state.
- **One board: the other cabinets' buttons were guessed with rollback off.** The module's own read of them (one_board::Game::
  set_up, `held`) asked only whether a switch was going on, not whether rollback was on, as this board's own read does.
  A player stepped aside and watching right behind the room guessed there (a made cabinet runs a frame ahead), with no
  history: frame 4495 found wrong at 5055, as rollback came on again. Now waited for there (Settings::guess_allowed);
  ONEBOARD_HELD_GUESS_OLD=1 guesses as before and says each one.
Each machine's own business: nothing sent changes, a machine with this plays with one without.
Tests: tests/test_rollback_end.cpp; net-cases g39 (a far joiner, its cabinet given up once as it runs with the room:
SPIKEOUT_TEST_GIVE_UP_SEAT=1) and g40 (a far player slowed: steps aside); g41o (slowed
only long enough to step aside, its other cabinets on side runs: the third fault, the same error at once the old way, with
12,402 such guesses). ROLLBACK_END_AT_ONCE=1 switches it off at once, as before.
