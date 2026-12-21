# Sending in step with the line (2026-12-05)

## The problem

Every machine sends its buttons each frame in tiny datagrams, and now and then something big on the reliable
channel: its board's state at a step aside or a leave (5.4 MB packed), every board's state to a joiner (4-8 MB, in
chunks from several players), backups (0.1-3 MB), states to spectators. Everything shares one queue: the line's, in
the player's router or modem. When a big send fills that queue, the buttons wait behind it.

Measured (net-cases g37, 2026-12-05: one player's uplink 1 MB/s, about 8 Mbit/s, with a router queue of up to 1 s;
no rollback): the others waited 0.55-0.99 s for that player's buttons each time it sent something big (a joiner's
state chunks at frames 748 and 1043, its state at the step aside, its backups at the seat taken back). With rollback
the same lateness becomes deep rollbacks. Real players: issue 39 (a slow mobile line). Fast lines hide it: the
internet test machines and this PC never showed it.

## Why today's pace fills the line

`Impl::pace` (each player's channel) and `Impl::pace_uplink` (all of them together) since 2026-11-05/23:

1. **It starts blind and high**: 1 MB/s a channel, 2 MB/s for the uplink (8-16 MB/s on a LAN). A line slower than that
   is full in the first second.
2. **It decides once a second.** A second spent 25% over the line's speed has already queued 250 ms.
3. **It notices late**: a round trip 40 ms over its least (2.4 frames of the buttons' lateness already), measured
   from the inputs' echoes.
4. **It keeps refilling the queue**: up a quarter every busy second until a rise, then down: a sawtooth, the queue
   full at each tooth. On the internet it reached estimates of 5.8-9 MB/s.
5. **Bursts**: its token bucket holds 0.1 s of sending, so a burst of 0.1 s goes out at once.
6. **One queue per channel, first in first out**: a small control message (a seat handed over) waits behind 5 MB.
7. **More is sent than needed**: a step aside's state goes whole (27 MB, 5.4 MB packed) where every receiver has a
   recent backup of that board, from which the changes alone (~0.7 MB) would do.

## What others do

- **Loss-based control (TCP's Reno, Cubic)** fills the queue until something is dropped: the cause of bufferbloat.
  Not this.
- **BBR (Google, 2016; v3 now in Linux and QUIC)** models the line: its bottleneck speed (the most delivered per unit of
  time lately) and its least round trip. It sends at that speed, probes a quarter above for one round trip now and
  then, then drains a quarter below. The queue stays near empty. Its weakness here: it tolerates a queue of up to a
  round trip, and it is slow to notice a line that has slowed (mobile).
- **LEDBAT (RFC 6817; BitTorrent's uTP, Apple's background uploads)** keeps the queuing delay at a target from
  one-way delay measurements, without synchronised clocks, and yields to everything else. Its standard target
  (100 ms) is 6 frames, far too much for buttons, but the measure is the right one.
- **WebRTC's congestion control (Google's GCC, transport-wide feedback; Ericsson's SCReAM, RFC 8298)** is built for
  exactly our case: real-time media and bulk on one line. Each packet's arrival time comes back to the sender, which
  watches the delay's trend over 50-100 ms groups and acts within about 100 ms. A pacer sends in bursts of at most
  5 ms, with priorities (audio before video before resends before padding).
- **L4S / ECN (2023 on, some Apple devices and cable networks)**: the router marks packets instead of queueing them.
  Too few routers do it, and UDP's ECN bits aren't set the same way on every OS: not to rely on, maybe later.
- **A QUIC library (quiche, msquic, ngtcp2)** would bring BBR or Cubic, but as a large dependency around a channel
  we already have, still with no priorities between our kinds of message. We take the ideas, not a library.

### What online games do (from their public talks and libraries; details vary by version)

- **Rollback fighting games** (GGPO and its successors; Street Fighter 6, Guilty Gear Strive, Tekken 8): only inputs
  in a match, each packet repeating the last several frames' inputs so a lost one costs nothing. Nothing big is sent
  during play; joining a match in progress isn't offered. Our game's drop-in joins and one board a PC make bulk
  sending during play unavoidable, which they avoid by design.
- **Shooters with servers** (Quake 3's model, still the base of Counter-Strike 2, Valorant, Overwatch): the client
  sends inputs many times a second; the server sends snapshots as changes from the last one the client acknowledged
  (our "backups as changes" is the same idea), under a **byte budget per client per tick**. Over budget, the
  least important things wait for the next tick (Unreal Engine's replication does the same with priorities and a
  per-connection rate). Budgets are mostly set, not measured.
- **Valve's GameNetworkingSockets** (open source, used by Steam games): reliable and unreliable messages over UDP,
  its own pacing, and **lanes with priorities and weights** (added 2021) so that bulk can't hold back what matters;
  the send rate is between limits the game sets.
- **Emulator netplay** (RetroArch, Dolphin): a joiner gets a save state, with the game paused for everyone while it's
  sent; then inputs only. We don't pause the room, so the state must go gently instead.
- **Cloud gaming and video calls** (GeForce Now, Stadia, Discord, Zoom, all built on WebRTC-style control): the
  closest to our case, a heavy stream sharing the line with something that must arrive at once. They measure the
  queue's delay per packet and adapt within ~100 ms, and pace in milliseconds. This, with game-style priorities and
  sending only changes, is what the design below takes.

## The design

One controller for this machine's uplink (every player, spectator and joiner goes through the same line), with each
peer's path watched too (a far player's own downlink may be the narrow part). Five parts:

1. **Feedback for every piece.** Each acknowledgement also says when the newest piece it names arrived (the
   receiver's clock, microseconds). The sender subtracts when it sent that piece: an unknown clock offset plus the
   path's delay plus the queue. The least of these over 10 s is the offset plus the path; the rest is **queuing
   delay, measured for each piece**, not once a second and not from the inputs. No clocks need to agree. The same
   acknowledgements give the **delivery rate** (bytes newly acknowledged over time).
2. **The model** (as BBR's): the line's speed = the most delivered per 100 ms over the last 2 s; the base delay = the
   least over 10 s (forgotten after 10 s so a changed path is found).
3. **The pace**: 90% of the line's speed (a tenth kept for the buttons and other programs). When the queuing delay
   passes **8 ms (half a frame)**, the pace drops to 75% of the line's speed until it is under 4 ms (the queue
   drained). Every 2 s, while the queue is empty, one probe at 125% for one round trip (at least 50 ms): if the delay
   rises, the line was full, and the probe's excess drains next. Acted on within one round trip, not a second.
4. **The start**: 256 KB/s on the internet, doubled each round trip while the queuing delay stays under 4 ms and the
   deliveries keep up (BBR's start-up with HyStart's delay check): 16 MB/s in ~6 round trips on a fast line,
   stopping at the first rise on a slow one. On a LAN, high as today.
5. **The pacer**: sends in bursts of at most 2 ms of the pace (at least 2 pieces), driven every millisecond. The
   buttons, time sync and urgent messages never wait in it. Reliable messages in **lanes**: control (small: seat
   requests and hand-overs, partings, plans) ahead of bulk (states, backups, spectators). **Order between lanes needs
   care**: today some messages rely on arriving after others on the same channel (a board's backup copy and its "my
   backup" note; a kTaken after the state it refers to). Each message kind gets its lane by an explicit list, and a
   control message that names bulk data says which piece it waits for, so the receiver keeps them in order. This list
   is the riskiest part: written and checked kind by kind.

And **send less**: a step aside's or a leave's state goes as changes since the last backup every receiver has
(`state_by_backup` exists for one-board receivers; every-board ones have the board whole already), whole only to a
machine without that base.

**Network effect**: a protocol bump (the acknowledgement's arrival time, the lanes); every machine in a game needs
the new version (players update anyway). gamerun and the window share all of it (it's in `net::Session`).

## How to test it

1. **A line that behaves like real ones** (`SPIKEOUT_TEST_LINK` extended, applied to each datagram on its way): upload
   speed, **queue depth in ms** (1 s for a typical home router's bloat, 50 ms for one with smart queueing, beyond
   which datagrams are dropped), download speed, a speed that changes (halved at a moment, or a mobile trace: a list of
   speeds by time), random and burst loss, **another program uploading** at a share of the line, and **bunching**
   (Wi-Fi and 4G deliver in bursts every 10-20 ms).
2. **A bench without the game** (`netbench`, built: `tools/netbench.cpp`, the matrix `tools/sending-matrix.ps1`): 2-4
   `Session`s in one process, each on its own line, buttons every 16.7 ms, a 5.4 MB message and a stream of backups.
   In real time (a simulated clock inside `Session` would have touched every timer in it; real time judges the session
   thread's own timing too): 15 s a case. Measured
   each run: each button's extra delay (median, 99th percentile, most), the transfer's time against the line's speed,
   pieces lost and sent again. Passes when the buttons' extra delay is under 1 frame for 99% and under 2 frames at
   most during the whole transfer, the bulk gets at least 70% of the line (50% on a changing mobile line), two
   senders on one line share it, and a fast line is used at 80% within 2 s. The matrix: speed 64, 128, 256 KB/s, 1, 4,
   20 MB/s × queue 50, 300, 1,000 ms × round trip 2, 40, 150, 300 ms × loss 0, 1, 3% × speed halved at 5 s or a
   mobile trace × another upload at half the line. Today's code is run through it first: the numbers to beat, in
   this file.
3. **The game's cases** (net-cases, the line above on one machine): g37 (a slow uplink at a step aside), a slow-uplink
   host with joiners (it sends the state), a slow-uplink player on one board (its backups), a mobile line, a competing
   upload; with and without rollback, every board and one board. Judged by what players feel: the others' wait for
   that player's buttons (the log's "waited N ms for its inputs") at most a frame or two beyond its distance; joins
   within their expected time; no hash differing.
4. **Real lines**: the internet cases with the line model on one Codespace (a real path plus a slow uplink); the
   owner's phone hotspot when the multi-PC tests come; and a delay-under-load test in Report a problem (the roadmap's
   item for issue 39), so players' reports say what their line does.

## Today's sending, measured (2026-12-05)

Built: the line (`src/net/test_line.hpp`: `SPIKEOUT_TEST_LINE=key=value,...`, the older `SPIKEOUT_TEST_LINK`,
`_LATENCY`, `_LATENCY_IN`, `_JITTER` still read; the way's distance now added after the queue, where the old model took
the larger of the two), a 1 ms system timer for the session's thread (`net::FineTimer`, as the direct room had), and the
bench: `netbench` (`tools/netbench.cpp`; the sessions in one process, each on its own line, buttons every 1/60 s,
backups as one board sends them, a board's state at a moment) and the matrix, `tools/sending-matrix.ps1`. The bench
runs in real time: a simulated clock inside `Session` would have touched every timer in it, and real time judges the
real thread's timing too (15 s a case, ~4 minutes the matrix).

"Later": how much later than its quickest a button came (p99 and most, ms), seat 2's weak line unless said:

| case | line | p99 | most | transfers |
|---|---|---|---|---|
| clean | 20 ms | 2 | 5 | - |
| slow-board | 1 MB/s up, a 5.4 MB state | 238 | 256 | 6.4 s |
| slow-backups | 1 MB/s up, backups of 200 KB | 168 | 175 | 72% of the line |
| far-backups | the same, 75 ms each way | 108 | 114 | 48% |
| fast-board | 8 MB/s up, a 5.4 MB state | 2 | 15 | 3.9 s (0.7 s at the line's speed) |
| mobile | 500 KB/s, 10 ms jitter | 168 | 183 | 56% |
| rate-drop | 2 MB/s, 500 KB/s from 6 s | 579 | 646 | - |
| cross | 2 MB/s, another upload of 1 MB/s | 175 | 201 | 67% |
| greedy | 2 MB/s, another upload's 50 ms standing queue | 98 | 107 | 42% |
| burst-loss | 2 MB/s, 1% bursts of 5 lost | 16 | 20 | 7% |
| wifi-bunch | 2 MB/s, delivered every 12 ms | 103 | 110 | 61% |
| shallow | 1 MB/s, a 40 ms router queue | 38 | 40 | 51% |
| three | 3 seats, 1 MB/s, backups and a state | 187 | 202 | 68% |
| four | 4 seats, 2 MB/s each, all backing up | 108 | 114 | 31-47% |
| slow-down | the receiver's download 800 KB/s, a 5.4 MB state | 341 | 371 | 8.2 s |

Every weak line fails both ways at once: the buttons wait in the router's queue behind our own transfer (6-39 frames),
and the transfer still doesn't get the line (losses halve it for seconds; a fast line is found too slowly). g37's
0.55-0.99 s waits are the slow-board row in a game.

## As built (2026-12-05)

What was built differs from the design above where the bench showed it should:
- **The measure** (protocol 14): every input and reliable datagram carries our clock (microseconds), the newest of
  theirs we've had and our clock when it came (`write_way`/`read_way`, `net::OneWay`). So each datagram gives a
  one-way sample, not each acknowledgement, and the line's speed is measured **at the receiver** (the bytes sent
  between two datagrams ~80 ms apart over the time between their arrivals there, their clock): acknowledgements
  bunching on the way back change nothing. Delivery rates from acknowledgements (the design's) were too noisy.
- **The pace** (`net::LinePace`, `src/net/pace.hpp`): the queue is the sample less the least over 10 s, the least over
  the last 30 ms taken (jitter and Wi-Fi bunching aren't a queue). 90% of the line's speed; the queue past **5 ms**
  (the design's 8 kept a standing queue): the line's speed taken as what arrives now, then 75% of it (50% past 10 ms
  or after the start, 25% when one sample passes 24 ms: the line fell) until the queue is under 2 ms. **No probes**
  (125% for a round trip queued 10 ms and more): with more to send and no queue (under 1 ms) for a round trip, the
  speed is taken 3% higher. Tried and dropped: a noise threshold taken from the samples' spread or an idle queue
  (WebRTC's way: our own pacing spreads them too, and clean lines got 8-10 ms queues back); a climb that grew faster
  each round (overshot; kept for noisy lines only, below).
- **Noisy lines** (found by the game's net-cases g35o/g36o after the rest was built: a 1.6 MB state at 55 KB/s on a fast
  line, the room stood 30 s; the matrix had no such line, now wifi-burst and far-mobile): jitter delivered in order
  (Wi-Fi, mobile hotspots) holds each datagram behind a late one, which reads as a queue no pace drains; each drain
  took its own pace for the line's speed, down and down. Now a drain whose queue stops falling (its least flat for two
  round trips in a drain of four, 100/200 ms at least, never past 50 ms) has found the line's own noise: taken off the
  queue for 10 s, up to where it reaches less the threshold. A clean line's drains always empty its queue, so nothing
  is learned there and the pace is as before (every older case the same). With noise: the climb runs while no queue
  shows past it, 3% a round growing each four rounds running (25% at most: the start stopped at the noise, far under
  the line); with noise past 10 ms the line's speed is lowered only once the bytes over the last 300 ms came under 90%
  of the speed they went at (the queue's level tells little there; its growth does, WebRTC's delay trend as bytes).
  Tried first: never lowering the line's speed but on a slowdown held 400 ms (every clean case's queue stood, buttons
  60-170 ms late); the noise as the least of every drain (clean lines' queues hidden); the noise as its least only
  (far-mobile's swings past it still pulled the speed down); a rate drop's queue taken for noise (it rose to 265 ms:
  hence the 50 ms bound). On those two lines neither pace meets the plain limits (old: boards 1.4-2.2 s, the new
  1.8-4.6 s; buttons half as late with the new), so the matrix checks there only that nothing stands still.
- **Between transfers, tried and dropped** (2026-12-07, net-cases g36o: a far hotspot, 60 ms each way, 40 ms of
  jitter, 1% loss, no speed limit): with only a player's buttons going, the jitter's queue samples end the start and
  lower the line's speed to that trickle (20-70 KB/s seen). Taking what arrives for the line only while more waited
  to go (the pace's `held`, and the window's too) kept the far hotspot at 1-2 MB/s between transfers, but g36o's
  pauses hardly moved (they come from when the state can go, below) and the matrix lost rate-drop, three and
  wifi-bunch (a line dropping while the window holds the sending isn't seen as held). Left as it was.
- **The start**: 256 KB/s (half the most on a LAN), half as much again each round trip while the least of the last
  three samples' queues stays under 4 ms (one late sample, this PC busy a moment, ended it early) and the bytes arrive
  as fast as they were sent (two rounds running: one bunched round looked slow).
- **The pacer**: bursts of 3 ms of the pace (2 pieces at least); the uplink's shared cap isn't used with it (each
  player's pace already follows the line). A piece is sent again at once when one sent after it has come (the line
  keeps order), not after the resend time: 1% burst loss had cut the line to 7%.
- **The quick lane** (`Reliable::queue_ahead`): small control messages (hashes, status, plans, seat requests and
  postponements, board/backup/state wants, partings, asides) go ahead of unsent bulk pieces. Each is one piece
  (flag 4, its own reassembly at the receiver); the bulk pieces behind it are numbered on, and the markers kept on
  them (a backup's end, a state's first and last) moved with them. Kept in order (they name what came before them):
  kTaken, kRetaken, kIdle, kBye.
- **Sending less**: a parting's or a step aside's board goes only to machines on one board (every-board machines have
  it whole already, `Settings::wait_board` reads it only on one board). Not done: sending it as changes since a backup
  (2026-11-30's try broke every-board rooms, g18e); left for later.
- `SPIKEOUT_OLD_PACE=1` gives the old pace (A/B), `SPIKEOUT_PACE_LOG=1` a line a second per player (phase, line, pace,
  queue, noise; `=2` every 200 ms).

After (the same matrix, run while the 3-player net-cases loaded the PC):

| case | p99 | most | transfers (before) |
|---|---|---|---|
| clean | 2 | 5 | - |
| slow-board | 12 | 23 | 6.2 s (6.4) |
| slow-backups | 14 | 18 | 72% (72%) |
| far-backups | 14 | 16 | 52% (48%) |
| fast-board | 10 | 22 | 1.0 s (3.9) |
| mobile | 12 | 13 | 34% (56%) |
| rate-drop | 105 | 189 | - |
| cross | 15 | 19 | 67% (67%) |
| greedy | 10 | 12 | 42% (42%) |
| burst-loss | 10 | 15 | 44% (7%) |
| wifi-bunch | 15 | 18 | 48% (61%) |
| shallow | 13 | 14 | 73% (51%) |
| three | 12 | 21 | 31% (68%), boards as before |
| four | 12 | 16 | 59% (31-47%) |
| slow-down | 9 | 20 | 7.7 s (8.2) |

The buttons: 100-650 ms late before on every weak line, under a frame now. The allowances in the matrix (each written
there): mobile's backups 1.4 times the plain limit (10 ms of jitter in every sample: the pace can't tell it from a
queue, and buttons come first), rate-drop's buttons 200/300 ms (the line falls to a quarter at once: the queue
already in the router drains at the new speed, the least possible ~90 ms), three's backups twice (seat 2 sends its
board to two machines at once: its backups wait behind it, as they should). Mobile's and wifi-bunch's backups are
slower than before: the old pace filled the router's queue, which is what made the buttons late.

With the noisy-line rule (the PC idle; p99 and most in ms, transfers):

| case | p99 | most | transfers |
|---|---|---|---|
| clean | 2 | 3 | - |
| slow-board | 10 | 25 | 6.2 s |
| slow-backups | 14 | 20 | 72% |
| far-backups | 13 | 19 | 51% |
| fast-board | 8 | 22 | 1.0 s |
| mobile | 22 | 25 | 54% |
| rate-drop | 27 | 128 | - |
| cross | 15 | 18 | 67% |
| greedy | 10 | 11 | 41% |
| burst-loss | 11 | 18 | 44% |
| wifi-bunch | 14 | 20 | 47% |
| shallow | 13 | 16 | 72% |
| three | 13 | 24 | 31%, boards 9.9 and 13.6 s |
| four | 12 | 17 | 60% |
| slow-down | 7 | 22 | 7.8 s |
| wifi-burst | 136 (its 200 ms holds) | 169 | backups 224 ms each, board 1.3 s |
| far-mobile | 33 | 36 | backups 857 ms each, board 2.8 s |

Mobile learns its noise (about 2 ms): its backups faster (54%, was 34%), its buttons a little later (22 ms at the 99th,
still within its allowance). Rate-drop's varies from run to run (27-223 at the 99th over this session's runs, nothing learned there, so as
before the rule): once its most was 308 ms, past its 300 (the queue already in the router when the line falls).

## A delay that jumps, and a send after a rest (2026-12-13/14)

Two faults froze a room while a far cabinet's state was on its way (net-window-matrix one,every: 6-9 s standing; the
game's net-cases g42o: 4.5-9 s):

- **A delay that jumped** (another route, a busy Wi-Fi: the way 70 ms longer from one moment to the next) read as a
  queue of ours, with only a few buttons going. Each drain took what arrived for the line's speed, so the pace fell to
  its least for 10 s, and the state a one-board machine asked for at a coin came 190 frames late. Now what arrives is
  taken for the line only where it says something of it (`LinePace::telling`): arriving faster than 60% of the known
  line, or slower or faster than it went. Our own buttons, or our own drain's pace, arriving as they went say nothing.
  A drain whose queue then stands still has found the new way: its least is taken at once (not after the 10 s), and
  the start begins again from a careful speed (`restart`: a quarter of the line, 256-500 KB/s).
- **A send after a rest, the line shared** (`resume`): a channel that rested (nothing waiting for two round trips)
  kept the line's speed it knew, though this machine's other channels had grown meanwhile. Three players on 1 MB/s:
  one channel rested at 660 KB/s, the other grew to the whole line, then both went: half as much again as the line,
  buttons 50-67 ms late (sending-matrix three). Cutting each such send to a quarter was too much: each small backup's
  send began at a quarter of a fair share, and a board asked for took 1.7 s (g42o). Now `others` is the pace of the
  machine's other channels that are busy or have something out; at a send after a rest, only if they grew since this
  channel last had something waiting, the line is cut by what they grew by (to a quarter at least), and the channel
  goes on in cruise at that share. Only when cut below half does it start again, and that start grows 1.2x a round
  (`kStartShared`), not 1.5x: the others fill the line, so each step up is all queue until they give way.
- `SPIKEOUT_PACE_JUMP_OLD=1` gives both old rules (A/B). New matrix case **delay-jump**: the way 40 then 110 ms at 5 s,
  a 4.4 MB board at 8 s; three unit tests in tests/test_net.cpp ("net pace: ...").

Results (the PC idle; with the sound board update, 2026-12-14): the matrix all passed (delay-jump: buttons 72 ms at
the 99th, the board 1.58 s; three: 12.5 / 21.9 ms, boards 10.3 and 13.5 s; wifi-bunch 15.6 / 17.6). Before the last
step (the 1.2x start) three failed 4 of 4 (33-40 ms, limit 33.3); with it 8 of 8. The two flaky cases, 8 runs each:
wifi-bunch 7 of 8 with the new rule, 6 of 8 with the old; rate-drop 7 of 8 new, 4 of 8 old (both the router queue's
drain when the line falls, not the new rule). g42o (4 players, with docs/netplay.md's aside fix): the longest gap on
any PC 0.25-0.38 s in 3 of 3 runs.

## A way gone dead (2026-12-12, issue 52)

The pace took "no measure lately" for "no queue": on a way gone dead in a game (a player's direct link, the room going on
through the others) its line climbed 3% a round to the most, and what waited was sent again and again at 2-7 MB/s for
minutes (three rooms' reports on 0.2.1; here 1.4 MB/s with one 200 KB backup waiting). The pace before 2026-12-05 fell to
its least there. Now (`LinePace::update`, `Impl::pace`):
- no growth, in the start or the climb, without a measure from the last 250 ms (but before a channel's first measure,
  as before: held there too, a board to a player 250 ms away took 2.4 s, not 2.1);
- pieces sent and none acknowledged for 1 s (four round trips on a far line): 16 KB/s, the oldest first, enough to find
  the way back; at the first acknowledgement the speed last measured. The log file says both moments; the room page only a
  way dead for 5 s ("Trouble reaching NAME: still trying", then "Reaching NAME again"), not someone leaving.
"None acknowledged" counts the oldest piece, or any no smaller: small control messages getting through where big datagrams
don't say nothing for a transfer. Tried first: the oldest piece alone. On lines losing 40%, or bursts of 40, it was lost four
times running now and then, and the pace fell though others got through (8-20% slower).

Not touched: the buttons (their own datagrams, never paced), the three datagrams of a drop's messages, spectators' channels
(their own rule, which halves), the direct room (`direct.cpp`), the 3 s drop. No protocol change: only how fast one side sends.
The dead way itself stays dead (no other route tried): a step of its own.

The bench: a line's `cut=SEAT@FROM-TO` (nothing sent straight to that seat arrives) and `mtu=BYTES@FROM`, netbench's
`--sent`, `--sent-most`, `--back`; the matrix's dead-pair, dead-out, dead-acks, dead-big and cut-short; unit tests "net pace".

## A way gone dead, another tried (2026-12-16, issue 52's second problem)

A player reached was sent to only where it had answered from (`send_peer`), so a way that died stayed dead for the rest
of the game, even with the player's other addresses (its network's, its router's, its relay's) still open. Now
(`Impl::routes`, kProtocol 22):

- Lost: nothing heard from it for 1 s (`kLostAfter`); or heard, but none of our clocks come back in what it sends (in
  play, where datagrams go both ways every frame: our way to it dead, its to us not); or nothing acknowledged (the pace's
  stuck, above).
- A round of small tests (kProbe) to each of its addresses, where it last sent from, and its public ones through our
  relay; the game's own datagrams still go the old way meanwhile (copied to every route they would multiply the upload).
  It answers each every way back to us: the way it came, where it sends to us, each of our addresses (its way back may
  be the dead one). A round lasts 200 ms, or one and a half round trips, up to 800 ms.
- At a round's end: the route in use answered, it stays (a slow line's late answers, not a dead one); else the first that
  did, straight before through our relay. At most once in 2 s; the route left isn't tested again for 10 s.
- The route chosen is kept (pinned): in a way dead one way only the other's datagrams still come the old way, and moving
  back to it, as every datagram did before, would lose ours again. Tested anew if it is lost in turn.
- Its pace measured anew on the new way (LinePace, the round trip's floor). The room page says "Reaching NAME another way"
  where it had said "Trouble reaching"; the log file every step ("lost on its route", "its route moved from ... to ...").
- On our relay, the straight routes are tested every 5 s and taken when one answers.
- Players only: a spectator's path and the arcade link's as before. The 3 s drop as before: a route is found in about
  1.2-1.8 s, inside it, so the host's way to a player can come back before it is let go.

The bench: a line's `route=SEAT@FROM-TO` (only the way in use as the cut began; `cut=` now every address of that seat);
net cases g44 (two players' way, both ways), g45 (the host's way to a player), g46 (one way only), both board modes; unit
tests "a way gone dead in play" and "a way dead one way only".

## Order of work

1. The line model and the bench (real time); today's sending measured through the matrix. DONE (above).
2. Feedback for every piece, the model, the pace and the start; the bench again. DONE (As built).
3. The pacer's bursts and the lanes (message kind by kind). DONE.
4. Sending less at a step aside and a leave. Partly (every-board machines sent nothing).
5. Every local suite, the window tests and every internet case, before and after numbers here.
