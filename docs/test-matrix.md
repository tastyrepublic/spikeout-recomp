# Network play: every case, and what tests it

The owner's rule (2026-11-26): the tests must cover every case that can happen, not only the bugs found so far. Three
bugs in one evening came from combinations no test had (a spectator coming after the host left; the host leaving while
the others ran one board; a room's pause taken for a slow PC). This list is built from the combinations, not from
memory: each cell names the test that covers it, or a gap (G-number) to build, or why it can't happen.

Arcade link mode (one cabinet a PC, lockstep) is a different game mode with its own short list at the end.

## The dimensions

- **Board mode** of each machine: E every board, O one board, A Auto (starts E, may go O), and mixed rooms.
- **Who**: H the host, P a player, J a joiner (catching up, or watching until it keeps up), S a spectator (on E or O),
  W a player who stepped aside (step 7: watching, seat kept).
- **What happens**: join; leave (goodbye); vanish (crash, cable); the host leaves; the host vanishes; watch; stop
  watching; rejoin after leaving (same seat or another); step aside and come back; coin/continue; a slow PC; a far
  player; a lossy line; the relay.
- **When**: before the start (attract, menus); fighting (game mode 7); out of play (select 5, continue/game over 15,
  ranking 13, attract 3 while others fight); during another player's join (state on its way, catching up, taking the
  seat); right after a host change; during one board's hand-back or a shadow's load; during a room plan change.
- **Where**: one PC (gamerun processes or windows), the internet (two Codespaces and this PC).

## The tests there are (what each covers)

| Test | Modes | Covers |
|---|---|---|
| onepc-tests (18) | O offline | hand-over, shadows, hand-backs, coins mid-fight, time overs, 3-4 seats, Auto |
| onepc-net-tests two, four | O | 2 / 4 seats on one board, mashing |
| apart | O | time overs, continues, a game over |
| coin1, coin0 | O | a coin mid-fight (slave's, master's) |
| poweron | O | from power-on, player 2 joining player 1's game |
| late1, late0 | O | a coin after the hand-back: a shadow from the real board |
| fourauto, three | O | 4 seats, a coin; 3 seats, the third joining |
| leave, leave3 (+LeaverFirst) | O | a player leaves, a joiner takes the seat |
| vanish, vanish3 | O | a player vanishes, its board run on from its backup |
| spectate before, late | E | a spectator from the start, or coming late |
| migrate, leave | E | the host vanishes / leaves with a spectator watching |
| leave-late (2026-11-26) | E | a spectator coming after the host left |
| oneboard, oneboard2 | S on O | a spectator on one board, a coin, a shadow from a backup |
| net-window-matrix (4 runs) | E/O/A, windows | 2-4 windows, latency 40 then 110 ms, joins in progress |
| spectate-window switch / oneboard | windows | a spectator switching seats, on one board |
| onepc-window-test joiner (also leave, crash, auto, plain) | windows | one board in the window; the suite runs joiner only |
| issue22.ps1 (history, -JoinerOne, -OthersOne, -JoinSlowMs, -SlowPlay, -Lat) | E/O | a late join into a long game, slow joiners (watching), slow players and hosts stepping aside, a far player |
| internet-tests.sh (12 cases) | E/O/mixed | two, relay, three, four, vanish, stall, spectator(s), oneboard(-rb), mixed, mixed-host1 |
| Z:\Emu\tmp window-watch / window-skip / window-step7 / play3 | windows | step 4/6/7 in the window, the owner's hand tests (not in the repo) |

## The matrix

Rows: what happens. Columns: when. A cell: the test(s), or a gap. "E/O" means both board modes need it.

| What happens | Before the start | Fighting | Out of play (select / continue / game over) | During another's join | Right after a host change |
|---|---|---|---|---|---|
| A player joins | poweron, three | issue22, matrix, internet two/three | **G1** (joins while the others are on continue: the owner's case) | **G2** (two joiners at once) | **G3** (a join right after the host left) |
| A player leaves (goodbye) | **G4** (in the lobby / before the start) | leave, leave3 | **G5** | **G6** (the joiner's state on its way) | **G7** |
| A player vanishes | **G4** | vanish, vanish3, internet vanish | **G5** | **G6** | **G7** |
| The host leaves | can't: the room closes before the start (tested by hand only: **G8**) | spectate leave; **G9** (E/O players, no spectator) | **G10** | **G11** (a joiner catching up) | **G12** (a second host change) |
| The host vanishes | **G8** | spectate migrate, internet mixed-host1 | **G10** | **G11** | **G12** |
| Host leaves, others on one board | - | **G13** (the owner's hang, 2026-11-26) | **G13** | **G13** | **G13** |
| A spectator comes | spectate before | spectate late | **G14** | **G15** | spectate leave-late |
| A spectator leaves / switches | - | spectate-window switch | **G14** | **G15** | **G16** (the watched player leaves) |
| Rejoin after leaving | - | **G17** (same seat, E/O; the owner did it) | **G17** | **G17** | **G17** |
| Step aside (slow PC) | - | issue22 -SlowPlay (player, host) | **G18** | **G19** (no false step aside during a join) | **G20** (no false step aside at a host change: the 2026-11-26 bug) |
| Take the seat back | - | issue22 -SlowPlay | **G18** | **G19** | **G20** |
| A coin / continue | poweron | coin0/1, late0/1, fourauto | apart | **G21** | **G21** |
| A slow PC (frame skip, Auto one board) | - | window-skip (by hand), onepc-window auto | **G22** | **G22** | **G22** |
| A far player (room plan) | - | issue22 -Lat (E) | **G23** | **G23** | **G23** |
| A far player on one board | - | **G24** (the node check's false alarms) | **G24** | **G24** | **G24** |
| A lossy line / the relay | - | internet relay, SPIKEOUT_TEST_LINK in issue22 | **G25** | issue22 (2000 KB/s, 0.5%) | **G25** |

## The gaps, and how each will be tested

Each becomes a case in an existing suite (gamerun processes, so they run on every build and the internet harness can
take them later), unless it is about the window alone. Every case checks: all hash checks equal; nobody waits more
than 1 s (the longest wait for inputs); no machine stands still (the hang watchdog); the right seats taken; no false
"problem" report saved (slow, node).

- **G1** a player joins while every other player is on continue / game over, E and O. (issue22: the early players'
  bots out of lives: `--net-leave-at`-style timing or a state at a continue.)
- **G2** two players join at the same time (states to two joiners, chunks from the others), E and O.
- **G3 / G7 / G11 / G12** host changes combined: a join right after the host left; a player leaving or vanishing
  right after; the host leaving while a joiner catches up; a second host change (the new host leaves too).
- **G4 / G8** before the start: a player leaves or vanishes in the room's lobby; the host leaves before the start
  (the room closes for everyone, no hang).
- **G5 / G10** out of play: a player leaves / vanishes / the host leaves while others are on select or continue.
- **G6** a player leaves or vanishes while a joiner's state is on its way (the chunks it was to send).
- **G9** the host leaves with players only (E and O), no spectator.
- **G13** the host leaves while the other players run one board (the owner's hang): the new host's board requests
  answered whole to a seat that gets no backups (fixed 2026-11-26), nobody stepping aside.
- **G14 / G15 / G16** spectators: one coming while players are out of play; one coming during a join; the watched
  player leaving (the spectator moves to another seat).
- **G17** rejoining after leaving: the same machine joins again, the same seat and another, E and O; also as a
  spectator first, then as a player (the owner's sequence).
- **G18 / G19 / G20** step aside: while out of play; never because of a join's or a host change's pause (the false
  step aside of 2026-11-26); coming back during those.
- **G21** a coin while a join or a host change is going on (one board's shadows asked of a machine that is changing).
- **G22** a slow PC (SPIKEOUT_TEST_PLAY_MS / SPIKEOUT_TEST_DRAW_MS) at each moment: frame skip, Auto one board,
  stepping aside, in order, nobody else slowed.
- **G23** a far player (SPIKEOUT_TEST_LATENCY 150) at each moment: the plan's change when players come and go,
  a joiner catching up to a room whose far player runs ahead.
- **G24** a far player with one board: the node check's false alarms (packets compared from a run on guesses) fixed,
  then 0 alarms in a bot run.
- **G25** a lossy line and the relay out of play and at host changes (internet, December).

## Window-only cases (the window's own code: menus, focus, pictures)

- **W1** the menu open in a network game (the fight goes on; frames not held).
- **W2** the window minimized / not focused (the OS may slow it: the room must not wait).
- **W3** F9 save in a network game (with --net-save-key), F10 refused.
- **W4** the dimmed covers (watching, WAITING FOR, CONNECTION LOST, GETTING BACK IN STEP) shown and gone at the right
  moments ("cover:" lines in the log).
- **W5** the notices (step 4, step 7, host changes) to the right players.
- **W6** leaving from the menu, closing the window with the X, a crash (the others' view of each).
- **W7** frame skip (tools/frame-skip-window-test.ps1, 2026-11-28; the owner found it, no test had): fs1 an internet
  room on a fast PC, nothing slowed: frame skip never on, the room's start included; fs2 a LAN room with the drawing
  slowed on purpose (SPIKEOUT_TEST_DRAW_MS=14): on, kept on, the game at full speed; fs3 as fs2, then the room left
  (SPIKEOUT_TEST_LEAVE_AT): off in single play; fs4 an internet room with smooth motion on: a picture every refresh
  (the owner's ~64 a second on 100 Hz: a 0 ms wait for the lobby's messages slept a Windows timer tick each pass).
These run as windows (no real keystrokes: SPIKEOUT_MENU_KEYS / SPIKEOUT_TEST_PRESS / SPIKEOUT_TEST_BOT).

## Arcade link mode (its own list)

- Start with 2, 3, 4 cabinets (Ready only when every link is short enough).
- A player gone (goodbye, vanish, 10 s): the room ends for everyone, nobody hangs.
- A coin later on an idle cabinet (as at the arcade).
- The Ready limit on a slow line; the in-game speed bar.
Tests: direct-connect tests in docs/direct-connect.md (to be listed here with their names).

## Where the gaps' tests are (written 2026-11-27)

- **tools/net-cases.ps1**: G1-G8, G10-G18, G20-G24 as gamerun cases (bots from power-on, --pace, rollback 12,
  delay auto; each case in E and O where both apply: g13, g20, g17, g3, g11, g2, g6, g6v, g7, g12, g1, g5, g5v, g10,
  g14, g18, g15, g16, g21, g22, g22j, g23, g23l, g23h, g24o, g4, g8). `-Only g13,g17` runs some.
- **net-cases.ps1 g26o-g31o** (2026-11-27, step 5): one player out while 2-3 fight (g26o host out, g27o a joiner
  out, g28o one of four), two of four out (g29o), a machine's board failing (g30o, GAMERUN_TEST_FAIL: the game stops
  there with the reason, the others see a goodbye and play on), everyone out in attract (g31o).
- **tools/net-attract-stress.ps1**: many rooms at once with everyone out (pairs on one board, -Pairs/-Rounds); a room
  standing still stops it with every machine's thread stacks (gdb). Found the stalls of 2026-11-27.
- **tools/net-window-cases.ps1**: W1-W6 (w1, w2, w3, w4p, w4v, w5, w6c, w6k): a gamerun host and the window joining
  it through its menu keys, both played by bots.
- **tools/room-return-tests.ps1** (2026-12-19, issue 52): every other player lost at once with no goodbye (r1-r8 gamerun,
  w1-w7 the window; `-Modes e,o`): our internet gone and back, the host gone, silent or full, going on alone, a third
  player never held. On the real lobby, private rooms (`-LocalLobby`: lobby/ run on this PC). And the room's own host
  losing everyone (2026-12-20; h2-h6 gamerun, v2-v6 the window): its internet gone for a short and a long while and for
  good, only the way to the others gone, the player gone (never held: r1 too).
- G9 is spectate leave without the spectator (net-cases g13 in E covers it); G19 is g20's join twin (g22j); G25 waits
  for the internet runs in December.

## Order

1. G13, G17, G20 (today's bugs, as regression tests).
2. G1, G2, G3, G6, G11 (joins combined with other events: the most common reports are join problems).
3. G24 (the node check's false alarms) before the release: they would fill the problem reports.
4. The rest; G25 in December.
5. W1-W6 as one window script.

## Test switches added 2026-11-28 (gamerun and the one-board side runs; docs/netplay.md has what each found)

- `NODE_DUMP=DIR:FROM-TO`: every ring packet numbered FROM-TO, as it leaves, each machine's and each board's, with its
  arrival cycle, kept in memory and written at exit to DIR/m<seat>.bin (writing at once slowed the run and hid faults).
- `LONG_FRAME_LOG=1`: a frame in which a board's main loop made no pass (0x100004 not moved), with its mode and link step.
- `OWN_2D_LOG=1`: a made cabinet's own 2D area (16 chunks' hashes) after its frame's tasks, and every real board's, by count.
- `ONEBOARD_LOST_LOG=1` now also tells the world step's interrupt cycles.
- `ONEBOARD_NO_OWN_MODE=1`: no shadow asked for a made cabinet whose own game mode leaves 7 (as before 2026-11-28).
- net-cases.ps1: `-BusyCpu N` (the PC's CPU sampled through each case, shown as "CPU n%").
