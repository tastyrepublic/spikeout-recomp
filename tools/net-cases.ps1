# Network play's combined cases (docs/test-matrix.md: every gap the owner asked to have tested, 2026-11-26/27):
# gamerun players on this PC from power-on (no saved state needed), each a bot (--bot: pressing all the time, coins
# every 3,000 frames), at the arcade's pace with rollback 12 and the room timing plan (--input-delay auto), joining,
# leaving, vanishing, watching and slowed on a schedule. A case passes when every machine still there at the end:
#   - ended with "0 hash checks differed" (all the same game);
#   - waited at most 1 s for inputs (the room not held), unless the case is about a wait;
#   - got to its last frame (nothing stood still: still running 90 s after its time is a failure);
#   - stepped aside only where the case wants it (a room's pause isn't a slow PC: the 2026-11-26 bug);
#   - took its seat, if it joined as a player; got the game, if it watched;
#   - saved no false "node" problem (the made-packet check) and no "no state of it came" wait.
#
#   tools/net-cases.ps1 [-Only g13o,g17,...] [-Exe buildgamerun.exe] [-Modes e,o] [-Frames 9000] [-MinFps 55] [-MaxPauseMs 500] [-BusyCpu 90] [-StutterLog]
#
# Each case runs in every board (e) and one board (o) unless its name ends in e or o already. Out-of-play moments are
# made by setting every player's TIME (game_timer1-4, 0x1062B0: frames, big-endian words) to 30 frames on every
# machine at the same frame (so every machine's game stays the same): every player on the continue screen ~30
# frames later. Outputs: build/net-cases/CASE-MACHINE.txt.
param([string[]]$Only, [string]$Exe = 'build\gamerun.exe', [string[]]$Modes = @('e', 'o'), [int]$Frames = 9000, [double]$MinFps = 55.0, [int]$BusyCpu = 90, [int]$MaxPauseMs = 500, [int]$Players = 0, [switch]$List, [switch]$StutterLog)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
Set-Location $root
$out = 'build/net-cases'
New-Item -ItemType Directory -Force $out | Out-Null
$roms = if (Test-Path 'build/roms/spikeofe') { (Resolve-Path 'build/roms/spikeofe').Path } else { 'Z:\Emu\spikeout-recomp\build\roms\spikeofe' }
$exe = (Resolve-Path $Exe).Path
$fps = 57.52
function F($frame) { [int]($frame / $fps) } # (the seconds after the host's start a frame comes, at the arcade's pace)

# A machine: its name, when it starts (s after the host), its options; -Env its own environment; -Kill s: stopped then
# without a word (a closed lobby, a crash before the start); -Watch: a spectator; -Aside: slowed, must step aside and come back (the case's
# slowed player); -Slowed: slowed, its speed not judged, may step aside, need not; -Leaves: leaves on purpose (its own end not checked).
function M($name, $at, $opts = @(), [hashtable]$Env = @{}, $Kill = 0, [switch]$Watch, [switch]$Aside, [switch]$Slowed, [switch]$Leaves) {
    @{ name = $name; at = $at; opts = $opts; env = $Env; kill = $Kill; watch = [bool]$Watch; aside = [bool]$Aside;
       slowed = [bool]$Aside -or [bool]$Slowed;
       leaves = [bool]$Leaves -or ($opts -contains '--net-leave-at') -or ($opts -contains '--net-vanish-at') }
}
# Every player's time set to 30 frames at FRAME on every board (the out-of-play cases: everyone on continue soon after)
function TimeOut($frame) {
    $p = @()
    foreach ($b in 0..3) { foreach ($t in 0..3) {
        $a = 0x1062B0 + 2 * $t
        $p += @('--poke', ('{0}:{1:X}=00@{2}' -f $b, $a, $frame), '--poke', ('{0}:{1:X}=1E@{2}' -f $b, ($a + 1), $frame))
    } }
    $p
}
# One seat's player's time held at 0 for 600 frames from FRAME on every board (time up comes only while the player stands,
# player_time_up 0x5B938: a bot pressing all the time stands now and then): that player alone out of play (its game
# over ~840 frames on; its bot's next start, at a multiple of 3,000 frames, a new game), the others fighting on. (Set
# to 30 once, a 3-player game gave that player time back before it ran out, 2026-11-27)
function TimeOutSeat($seat, $frame) {
    $p = @()
    $a = 0x1062B0 + 2 * $seat
    foreach ($b in 0..3) { $p += @('--poke', ('{0}:{1:X}=00@{2}:600' -f $b, $a, $frame), '--poke', ('{0}:{1:X}=00@{2}:600' -f $b, ($a + 1), $frame)) }
    $p
}
# -Players N (the owner, 2026-12-01: every case at 2, 3 and 4 machines): a case made again with N players. Plain players
# (the opening ones, joining by 20 s, with no options, environment, kill, slowness or wanted line: none the case is about;
# a later joiner is an event of the case) are dropped, the latest first; or
# plain joiners added after the others. The host and every player the case is about stay; a case that can't be made
# so (too many of those, a lobby case, a seat-numbered time out past N) is skipped. Spectators kept as they are.
function Resize($def, [int]$n) {
    if ($def.wait) { return $null } # (the lobby cases: their seats are what they test)
    if ($def.least -and $n -lt $def.least) { return $null } # (a case needing that many players: g46's third is what it tests)
    $playing = @($def.m | Where-Object { -not $_.watch })
    $named = if ($def.want) { @($def.want.Keys) } else { @() }
    $plain = { param($x) $x.name -ne 'host' -and $x.at -le 20 -and $x.opts.Count -eq 0 -and $x.env.Count -eq 0 -and -not $x.kill -and -not $x.slowed -and -not $x.leaves -and $named -notcontains $x.name }
    $m = @($def.m)
    if ($playing.Count -gt $n) {
        $drop = @($playing | Where-Object { & $plain $_ } | Sort-Object { $_.at } -Descending | Select-Object -First ($playing.Count - $n))
        if ($playing.Count - $drop.Count -ne $n) { return $null }
        $m = @($m | Where-Object { $drop -notcontains $_ })
        # (a case with a leaver keeps an opening player who stays: else a later joiner finds the room gone, g3, g21)
        $left = @($m | Where-Object { -not $_.watch })
        if (@($left | Where-Object { $_.leaves -or $_.kill }).Count -and
            -not @($left | Where-Object { $_.at -le 20 -and -not $_.leaves -and -not $_.kill }).Count) { return $null }
    } elseif ($playing.Count -lt $n) {
        $last = ($playing | ForEach-Object { $_.at } | Measure-Object -Maximum).Maximum
        for ($k = 1; $k -le $n - $playing.Count; $k++) { $m += M "x$k" ($last + 10 * $k) }
    }
    if ($def.all) { # (TimeOutSeat: its seat must be there)
        foreach ($s in [regex]::Matches(($def.all -join ' '), '0:(1062B[0-9A-F])=00@\d+:600')) {
            if ((([Convert]::ToInt32($s.Groups[1].Value, 16) - 0x1062B0) / 2) -ge $n) { return $null }
        }
    }
    $copy = @{}
    foreach ($k in $def.Keys) { $copy[$k] = $def[$k] }
    $copy.m = $m
    if ($copy.seats -and $copy.seats -lt $n) { $copy.seats = $n }
    $copy
}
$leave = { param($f) @('--net-leave-at', "$f") }
$vanish = { param($f) @('--net-vanish-at', "$f") }
$oneHere = @('--net-one-board', '100', '--one-board-auto', '--one-board-held') # (this machine alone on one board, in an every-board case)
$far = @{ SPIKEOUT_TEST_LATENCY = '75'; SPIKEOUT_TEST_LATENCY_IN = '75' } # (150 ms round trip, half each way as a real link: 2026-11-28)
$slow = { param($from, $to) @{ SPIKEOUT_TEST_PLAY_MS = "${from}:25:${to}" } }
$out6 = 6000 # (the out-of-play moment: every time out at 6,000, the continue screens from ~6,030)

$moved = 'its route moved|answers on its route' # (a route lost: moved by its tests, or following the other's new way back)
$cases = [ordered]@{
    # --- today's bugs, as regression tests
    'g13' = @{ m = @((M 'host' 0 (& $leave 5000)), (M 'p2' 4), (M 'p3' 20)) }                            # the host leaves (one board: the owner's hang)
    'g20' = @{ m = @((M 'host' 0 (& $vanish 5000)), (M 'p2' 4), (M 'p3' 20)) }                           # the host vanishes: no false step aside in the drop
    'g17' = @{ m = @((M 'host' 0), (M 'p2' 4), (M 'p3' 20 (& $leave 4000)), (M 'p4' ((F 4000) + 15))) }  # a player leaves, another joins (a rejoin)
    # --- joins combined with other events
    'g3'  = @{ m = @((M 'host' 0 (& $leave 4000)), (M 'p2' 4), (M 'p3' 20), (M 'p4' ((F 4000) + 15))) }  # a join after the host left
    'g11' = @{ m = @((M 'host' 0 (& $leave 4100)), (M 'p2' 4), (M 'p3' (F 4000))) }                      # the host leaves while a joiner catches up
    'g2'  = @{ m = @((M 'host' 0), (M 'p2' 4), (M 'p3' 60), (M 'p4' 60)) }                               # two joiners at once
    'g6'  = @{ m = @((M 'host' 0), (M 'p2' 4 (& $leave ((60 * $fps) + 40))), (M 'p3' 60)) }              # a leave while the joiner's state is on its way
    'g6v' = @{ m = @((M 'host' 0), (M 'p2' 4 (& $vanish ((60 * $fps) + 40))), (M 'p3' 60)) }             # the same, a vanish
    # (the joiner a second later: every board's state shared at a frame after the vanish, a helper gone by then: the host
    # and helpers stood ~3 s there until the drop, waiting for its inputs, 2026-11-30)
    'g6vl'= @{ m = @((M 'host' 0), (M 'p2' 4 (& $vanish ((60 * $fps) + 40))), (M 'p3' 61)) }
    'g7'  = @{ m = @((M 'host' 0 (& $leave 4000)), (M 'p2' 4), (M 'p3' 20 (& $leave 4100)), (M 'p4' 30)) } # a player leaves right after the host change
    'g12' = @{ m = @((M 'host' 0 (& $leave 4000)), (M 'p2' 4 (& $leave 4600)), (M 'p3' 20), (M 'p4' 30)) } # a second host change
    # --- out of play (every player on continue from ~6,030)
    'g1'  = @{ all = (TimeOut $out6); m = @((M 'host' 0), (M 'p2' 4), (M 'p3' ((F $out6) + 2))) }        # a join while everyone is on continue
    'g5'  = @{ all = (TimeOut $out6); m = @((M 'host' 0), (M 'p2' 4 (& $leave ($out6 + 120))), (M 'p3' 20)) } # a leave on continue
    'g5v' = @{ all = (TimeOut $out6); m = @((M 'host' 0), (M 'p2' 4 (& $vanish ($out6 + 120))), (M 'p3' 20)) }
    'g10' = @{ all = (TimeOut $out6); m = @((M 'host' 0 (& $leave ($out6 + 120))), (M 'p2' 4), (M 'p3' 20)) } # the host leaves on continue
    'g14' = @{ all = (TimeOut $out6); m = @((M 'host' 0), (M 'p2' 4), (M 's1' ((F $out6) + 2) -Watch)) }   # a spectator comes on continue
    'g18' = @{ all = (TimeOut $out6); m = @((M 'host' 0), (M 'p2' 4 -Env (& $slow $out6 ($out6 + 1500)) -Aside), (M 'p3' 20)) } # a slow PC on continue
    # --- spectators with other events
    'g15' = @{ m = @((M 'host' 0), (M 'p2' 4), (M 'p3' 60), (M 's1' 61 -Watch)) }                        # a spectator comes during a join
    'g16' = @{ m = @((M 'host' 0), (M 'p2' 4 (& $leave 5000)), (M 's1' 30 @('--net-spectate-seat', '1') -Watch)) } # the watched player leaves
    # --- coins at the same moment as a join or a host change (the bots coin at frames 3,000, 6,000 ...)
    'g21' = @{ m = @((M 'host' 0 (& $leave 2995)), (M 'p2' 4), (M 'p3' 20), (M 'p4' (F 3000))) }
    # --- a slow PC and a far player at each moment
    'g22' = @{ m = @((M 'host' 0), (M 'p2' 4 -Env (& $slow 3000 4500) -Aside), (M 'p3' 20)) }             # slowed in a fight: steps aside, comes back
    'g22j'= @{ m = @((M 'host' 0), (M 'p2' 4 -Env (& $slow 3400 4500) -Aside), (M 'p3' (F 3500))) }       # slowed while another joins
    # (a slowed player on a slow uplink, no rollback (the internet case oneboard's room, 2026-12-05): its board's state
    # (5.4 MB packed) comes slowly at the step aside, the room stands for it on one board, and the slowed PC, at the
    # room's frame then, was "caught up" and asked for its seat at once, still slow (the ask even dropped for good).
    # norb: no rollback. A far player (75 ms each way) instead didn't stand the room long enough to show it)
    'g37' = @{ norb = $true; m = @((M 'host' 0), (M 'p2' 4 -Env @{ SPIKEOUT_TEST_PLAY_MS = '3000:25:6000'; SPIKEOUT_TEST_LINK = '1000' } -Aside), (M 'p3' 20)) }
    # (the same player back from stepping aside at frame 7104 each time, its board asked for at the game's ~7,715: it sent
    # every player its whole board on its return, 5 MB each, the one asked for behind them, the room standing 6-9 s, 2026-12-14)
    'g42o' = @{ norb = $true; m = @((M 'host' 0 -Env @{ SPIKEOUT_TEST_SEAT_FRAME = '2:7104:3000' }), (M 'p2' 4 -Env @{ SPIKEOUT_TEST_PLAY_MS = '3000:25:5200'; SPIKEOUT_TEST_LINK = '1000' } -Aside), (M 'p3' 20)) }
    # (a slowed player watching so long it falls over 10 s behind (CatchUp::kFreshBehind): every board's state asked for
    # again, run on from it, then its seat taken back. With rollback, every board and one board: g37 had it on every board
    # only (no rollback; its one board never fell that far); one board went out of step after such a state, every check
    # from there (g22jo, its catch-up held 6 s by packets waited for, 2026-12-05))
    'g38' = @{ m = @((M 'host' 0), (M 'p2' 4 -Env (& $slow 3000 6000) -Aside), (M 'p3' 20)) }
    # (a cabinet not taken after all just as its player runs with the room, guessing (a far one always is): g38e, 3 players,
    # 2026-12-13: rollback switched off with those guesses not settled, "guessed wrong, too far back to go", out of step for
    # good. Joined slowly (1.1x: so it asks for its cabinet well ahead), gets there early, given up once, taken again)
    'g39' = @{ want = @{ p3 = 'rollback off after frame \d+: every guess' };
               m = @((M 'host' 0), (M 'p2' 4), (M 'p3' 40 -Env ($far + @{ SPIKEOUT_TEST_CATCHUP_SPEED = '1.1'; SPIKEOUT_TEST_GIVE_UP_SEAT = '1' }) -Slowed)) }
    # (and a far player slowed: it steps aside with guesses of its own not settled)
    'g40' = @{ want = @{ p2 = 'rollback off after frame \d+: every guess' };
               m = @((M 'host' 0), (M 'p2' 4 -Env ($far + (& $slow 3000 4500)) -Aside), (M 'p3' 20)) }
    # (and slowed only long enough to step aside, its other cabinets on side runs by then: it catches up in seconds, never
    # put back from the host's state (every board whole then), and watches right behind the room on one board, its side runs
    # wanting buttons not in yet: guessed there with rollback off, g18o, 4 players, 2026-12-13. Its pause:
    # the late shadow's re-run, as g36's)
    'g41o' = @{ maxpause = 800; want = @{ p2 = 'rollback off after frame \d+: every guess' };
               m = @((M 'host' 0), (M 'p2' 4 -Env ($far + (& $slow 4500 4860)) -Aside), (M 'p3' 20)) }
    'g23' = @{ m = @((M 'host' 0), (M 'p2' 4), (M 'p3' 20 -Env $far), (M 'p4' 60)) }                     # a far player, a joiner comes
    'g23l'= @{ m = @((M 'host' 0), (M 'p2' 4), (M 'p3' 20 (& $leave 5000) -Env $far)) }                  # a far player leaves
    'g23h'= @{ m = @((M 'host' 0 (& $leave 5000)), (M 'p2' 4), (M 'p3' 20 -Env $far)) }                  # the host leaves with a far player in
    'g24' = @{ m = @((M 'host' 0), (M 'p2' 4), (M 'p3' 20 -Env $far)) }                                  # a far player, one board: no false node alarms
    # (mixed board modes, as the internet case mixed-host1, out of step 4/4 on 2026-12-01: the host on one board, the
    # joiners on every board; with a far joiner and without)
    'g33e' = @{ seats = 3; m = @((M 'host' 0 $oneHere), (M 'p2' 4 -Env $far), (M 'p3' 20)) }
    'g33ne' = @{ seats = 3; m = @((M 'host' 0 $oneHere), (M 'p2' 4), (M 'p3' 20)) }
    # (a joiner slower on its way to its cabinet than when it asked, still gaining: its cabinet's frame moved later, the
    # room never waiting (kPostpone, tools::net_frame::SeatPromise, 2026-12-02))
    # (moved when it still gains at the moment it's judged, cancelled (watching) when not: both keep the room going; g34e
    # moved it 3 times in its first run, g34o cancelled only. The slowed joiner's own speed not judged. Speed caps since
    # 2026-12-02 (catching up at 1.1x: not caught up after 5 s, so it asks; then 1.06x on its way: still gaining, slower
    # than promised: moved; at 1.5x it caught up in 2 s, never asking). Added ms a frame
    # gave a speed that depended on the PC: a busy one's joiner never gained, or ran at 0.85x on its way: cancels only)
    'g34' = @{ want = @{ host = 'cabinet moved from frame' }; # (a cancel: g22jo's)
               m = @((M 'host' 0), (M 'p2' 4), (M 'p3' 40 -Env @{ SPIKEOUT_TEST_CATCHUP_SPEED = '1.1'; SPIKEOUT_TEST_TOSEAT_SPEED = '1.06' } -Slowed)) }
    # (a bad line, not only a far one (2026-12-02): the room's timing plan with a player whose datagrams come unevenly.
    # g35: jittery Wi-Fi near by (each datagram 0-30 ms late, a 200 ms burst every 5 s, 2% lost); g36: a mobile hotspot far
    # off (60 ms each way, 0-40 ms more, 1% lost). Every player judged as usual: in step, the near ones' pace and pauses)
    'g35' = @{ m = @((M 'host' 0), (M 'p2' 4), (M 'p3' 20 -Env @{ SPIKEOUT_TEST_JITTER = '30,200@5'; SPIKEOUT_TEST_LINK = '0,2' })) }
    # (g36o: a far player's shadow state comes after its frame, every board run again: 0.2-0.6 s; asking it further
    # ahead by distance is for after 0.2.0 (docs/netplay.md, "The far hotspot's late shadow state"))
    'g36' = @{ maxpause = 800; m = @((M 'host' 0), (M 'p2' 4), (M 'p3' 20 -Env @{ SPIKEOUT_TEST_LATENCY = '60'; SPIKEOUT_TEST_LATENCY_IN = '60'; SPIKEOUT_TEST_JITTER = '40'; SPIKEOUT_TEST_LINK = '0,1' })) }
    # (g24 and g26-g31 were one board only until 2026-11-29; every board too since (the owner): want_one, a line wanted in
    # the one-board run alone, the spoken cabinet being one board's)
    # --- one player out of play while the others fight (step 5, option 3: its cabinet spoken for by its machine on the
    # one-board machines, its real packets put in; back to its real board at its coin or start and when the team takes it)
    'g26' = @{ all = (TimeOutSeat 0 4500); want_one = $true; want = @{ p2 = 'its packets its machine.s .*\(spoken\)'; p3 = 'its packets its machine.s .*\(spoken\)' };
               m = @((M 'host' 0), (M 'p2' 4), (M 'p3' 20)) }
    'g27' = @{ all = (TimeOutSeat 1 4500); want_one = $true; want = @{ host = 'its packets its machine.s .*\(spoken\)' };
               m = @((M 'host' 0), (M 'p2' 4), (M 'p3' 20)) }                                           # the out one a joiner's, seen by the host
    'g28' = @{ all = (TimeOutSeat 2 4500); want_one = $true; want = @{ host = 'its packets its machine.s .*\(spoken\)'; p2 = 'its packets its machine.s .*\(spoken\)'; p4 = 'its packets its machine.s .*\(spoken\)' };
               m = @((M 'host' 0), (M 'p2' 4), (M 'p3' 20), (M 'p4' 30)) }                              # four players, one out
    'g29' = @{ all = ((TimeOutSeat 1 4500) + (TimeOutSeat 3 4600)); want_one = $true; want = @{ host = 'its packets its machine.s .*\(spoken\)'; p3 = 'its packets its machine.s .*\(spoken\)' };
               m = @((M 'host' 0), (M 'p2' 4), (M 'p3' 20), (M 'p4' 30)) }                              # four players, two out
    # --- a machine's board failing (GAMERUN_TEST_FAIL): the game stops there with the reason, its machine leaves with a
    # goodbye, the others play on (2026-11-27: a board gone on an error had left the room standing still)
    'g30' = @{ want = @{ host = 'said goodbye: its cabinet let go'; p3 = 'said goodbye: its cabinet let go' };
               m = @((M 'host' 0), (M 'p2' 4 -Env @{ GAMERUN_TEST_FAIL = '1@4500' } -Leaves), (M 'p3' 20)) }
    # --- everyone out of play (attract, before the bots' first coin at 3,000): four machines on one board, nobody
    # speaking for anybody, the attract demo linking them now and then (2026-11-27's stalls were there; the many-room
    # stress of it: tools/net-attract-stress.ps1)
    'g31' = @{ m = @((M 'host' 0), (M 'p2' 3), (M 'p3' 6), (M 'p4' 9)) }
    # --- a joiner reaching its cabinet's frame ahead of the room (the others' inputs reach it 60 ms late, its own go out at
    # once): its first frames of play run on guesses (g10e/g21e's made packets at the seat's frame, 2026-11-29/30)
    'g32' = @{ m = @((M 'host' 0), (M 'p2' 4), (M 'p3' 20 -Env @{ SPIKEOUT_TEST_LATENCY_IN = '60' })) }
    # --- two players' straight way to each other dead for 40 s in play (issue 52), the host still hearing both: their
    # inputs go around through the host; the pieces waiting for each other held to a trickle, then sent as before
    # (a line's cut=: src/net/test_line.hpp, seconds from each machine's own start; about frames 4,000-6,300)
    # (every board only: on one board the two need each other's states too, which a dead way can't carry: a 3 s pause at a
    # coin there, with or without the pace's fix, until another way is tried)
    'g43e' = @{ want = @{ p2 = 'Reaching .+ again'; p3 = 'Reaching .+ again' };
               m = @((M 'host' 0), (M 'p2' 4 -Env @{ SPIKEOUT_TEST_LINE = 'cut=3@66-106' }), (M 'p3' 20 -Env @{ SPIKEOUT_TEST_LINE = 'cut=2@50-90' })) }
    # --- a route gone dead in play, another of the player's addresses still open (issue 52's second problem: the same
    # way kept for the rest of the game): its others tested and the game moved to one that answers (a line's route=:
    # only the way in use as the cut began). Both board modes: on one board the two need each other's states too. Each side
    # moved by its tests, or following the other's new way back (on one PC that comes from another address too).
    'g44' = @{ want = @{ p2 = $moved; p3 = $moved };  # two players' way to each other, both ways
               m = @((M 'host' 0), (M 'p2' 4 -Env @{ SPIKEOUT_TEST_LINE = 'route=3@66-106' }), (M 'p3' 20 -Env @{ SPIKEOUT_TEST_LINE = 'route=2@50-90' })) }
    'g45' = @{ want = @{ host = $moved; p2 = $moved };  # the host's way to a player: it stays in
               m = @((M 'host' 0 -Env @{ SPIKEOUT_TEST_LINE = 'route=2@70-110' }), (M 'p2' 4 -Env @{ SPIKEOUT_TEST_LINE = 'route=1@66-106' }), (M 'p3' 20)) }
    'g46' = @{ want = @{ p2 = 'its route moved' }; least = 3;  # dead one way only: p2 still hears p3, p3 hears nothing from p2
               m = @((M 'host' 0), (M 'p2' 4 -Env @{ SPIKEOUT_TEST_LINE = 'route=3@66-106' }), (M 'p3' 20)) }
    # --- before the start (no --net-start-alone: the host waits for its seats)
    'g4'  = @{ wait = $true; seats = 3; m = @((M 'host' 0), (M 'p2' 3), (M 'p3' 5 -Kill 8 -Leaves), (M 'p4' 12)) }  # a joiner gone from the lobby
    'g8'  = @{ wait = $true; seats = 3; ends = $true; m = @((M 'host' 0 -Kill 8 -Leaves), (M 'p2' 3), (M 'p3' 5)) } # the host gone before the start: the room closes, nobody hangs
}
if ($List) { # (-List: each case's machines, at -Players N if given, nothing run)
    foreach ($case in $cases.Keys) {
        $d = if ($Players) { Resize $cases[$case] $Players } else { $cases[$case] }
        if (-not $d) { "{0,-6} skipped at {1} players" -f $case, $Players; continue }
        "{0,-6} {1}" -f $case, (($d.m | Sort-Object { $_.at } | ForEach-Object { $_.name + '@' + $_.at + $(if ($_.watch) { '(watch)' } else { '' }) }) -join ' ')
    }
    exit 0
}
$failed = @(); $nodeOnly = @()
foreach ($case in $cases.Keys) {
    $def = $cases[$case]
    if ($Players) { $def = Resize $def $Players; if (-not $def) { continue } } # (-Players N: the case at N players)
    # (not $modes: PowerShell's names ignore case, so that was -Modes itself, and a case named for one mode (g33e) left
    # every case after it in that mode only, 2026-12-02)
    $caseModes = if ($case -match '(e|o)$' -and $case -notmatch '^g\d+$') { @($Matches[1]) } else { $Modes }
    foreach ($mode in $caseModes) {
        $tag = if ($case -match '(e|o)$' -and $case -notmatch '^g\d+$') { $case } else { "$case$mode" }
        $name = $tag # (-Only's: the case's own name)
        if ($Players) { $tag = "$tag-p$Players" }
        if ($Only -and $Only -notcontains $tag -and $Only -notcontains $name -and $Only -notcontains $case) { continue }
        Remove-Item "$out/$tag-*" -ErrorAction SilentlyContinue
        $game = "nc-$tag-$PID"
        $common = @($roms, '--no-sound', '--no-2d', '--pace', '--input-delay', 'auto', '--frames', "$Frames",
                    '--blocks', '999999999999')
        if ($mode -eq 'o') { $common += @('--net-one-board', '1') }
        if ($def.all) { $common += $def.all }
        $env:GAMERUN_FLUSH = '1'
        # (each stutter's frame, where a slowed player will step aside: its held stretch is judged apart, below)
        if ($StutterLog -or @($def.m | Where-Object { $_.aside }).Count) { $env:SPIKEOUT_STUTTER_LOG = '1' } else { Remove-Item Env:SPIKEOUT_STUTTER_LOG -ErrorAction SilentlyContinue }
        $procs = @{}
        # (this PC's CPU through the case, every 2 s: 3-4 games on one PC can run out of it, and a game held back by its
        # own PC says nothing about network play; the owner's point, 2026-11-27. Over $BusyCpu on average: its speed and
        # stepping aside are not judged, said so)
        $cpuStop = Join-Path $env:TEMP "net-cases-cpu-$PID.stop"
        Remove-Item $cpuStop -ErrorAction SilentlyContinue
        $cpuJob = Start-Job -ArgumentList $cpuStop -ScriptBlock {
            param($stop)
            $s = @()
            while (-not (Test-Path $stop)) {
                $s += (Get-CimInstance Win32_Processor | Measure-Object LoadPercentage -Average).Average
                Start-Sleep -Seconds 2
            }
            $s
        }
        $started = Get-Date
        $seed = 300
        foreach ($m in ($def.m | Sort-Object { $_.at })) {
            $wait = $m.at - ((Get-Date) - $started).TotalSeconds
            if ($wait -gt 0) { Start-Sleep -Milliseconds ([int]($wait * 1000)) }
            $seats = if ($def.seats) { $def.seats } else { 4 }
            $role = if ($m.name -eq 'host') { @('--net-host', $game, '--seats', "$seats") + $(if ($def.wait) { @() } else { @('--net-start-alone') }) }
                    elseif ($m.watch) { @('--net-join', $game, '--net-spectate') }
                    else { @('--net-join', $game, '--net-catch-up') }
            $seed++
            $saved = @{}
            foreach ($k in $m.env.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k); Set-Item "Env:$k" $m.env[$k] }
            $botopt = if ($m.watch) { @() } else { @('--bot', "$seed") }
            $rbopt = if ($m.watch -or $def.norb) { @() } else { @('--net-rollback', '12') } # (a spectator runs on inputs all in: no rollback)
            # (a crash: its report and dump in build/net-cases/crash-CASE-MACHINE, said by the checks)
            $env:GAMERUN_CRASH_DIR = Join-Path (Resolve-Path $out).Path "crash-$tag-$($m.name)"
            Remove-Item -Recurse -Force $env:GAMERUN_CRASH_DIR -ErrorAction SilentlyContinue
            $procs[$m.name] = Start-Process $exe -ArgumentList ($common + $rbopt + $role + $botopt + $m.opts) `
                -RedirectStandardOutput "$out/$tag-$($m.name).txt" -RedirectStandardError "$out/$tag-$($m.name).err" -NoNewWindow -PassThru
            foreach ($k in $m.env.Keys) { if ($null -eq $saved[$k]) { Remove-Item "Env:$k" -ErrorAction SilentlyContinue } else { Set-Item "Env:$k" $saved[$k] } }
        }
        # (the kills: a machine stopped without a word at its second)
        foreach ($m in ($def.m | Where-Object { $_.kill } | Sort-Object { $_.kill })) {
            $wait = $m.kill - ((Get-Date) - $started).TotalSeconds
            if ($wait -gt 0) { Start-Sleep -Milliseconds ([int]($wait * 1000)) }
            Stop-Process -Id $procs[$m.name].Id -Force -ErrorAction SilentlyContinue
        }
        # (every machine's end: the game's frames at its pace, a minute and a half more for joins and catching up; a
        # room that closes (g8) ends at once)
        $limit = $started.AddSeconds($(if ($def.ends) { 60 } else { $Frames / $fps + 90 }))
        $stuck = @()
        foreach ($k in @($procs.Keys)) {
            $left = [Math]::Max(1, ($limit - (Get-Date)).TotalMilliseconds)
            if (-not $procs[$k].WaitForExit([int]$left)) { Stop-Process -Id $procs[$k].Id -Force -ErrorAction SilentlyContinue; $stuck += $k }
        }
        New-Item -ItemType File $cpuStop -Force | Out-Null
        $cpu = @(Receive-Job $cpuJob -Wait -AutoRemoveJob)
        Remove-Item $cpuStop -ErrorAction SilentlyContinue
        $cpuAvg = if ($cpu.Count) { [Math]::Round(($cpu | Measure-Object -Average).Average) } else { 0 }
        $busy = $cpuAvg -ge $BusyCpu
        # (four games on this one PC: each its game, network and side-run threads (up to 3 workers a game), more than the
        # PC's 12 threads, which the sampled CPU averages away: the same build ran g29o at 52 and at 57. Speed not judged
        # there (the internet tests, a PC each, judge it); everything else is. The owner's point, 2026-11-27)
        $playerCount = @($def.m | Where-Object { -not $_.watch }).Count # (not $players: that is -Players, names ignore case)
        $busyWhy = "this PC busy ($cpuAvg% CPU)"
        if ($playerCount -ge 4) { $busy = $true; $busyWhy = "$playerCount games on this one PC" }
        # The checks
        $why = @()
        $notes = @()
        # (a slowed player stepping aside (-Aside): the room is held by it from its slowing (SPIKEOUT_TEST_PLAY_MS's first
        # frame) until it steps aside (~13 s: two 5 s measures, then told 35 frames ahead), in slow motion with rollback's
        # deep re-runs: the design as it stands, kept as it is for now to hear from players (the owner, 2026-12-05). The
        # others' pauses inside that stretch are noted, not judged; after it, judged as everywhere (each gap from
        # SPIKEOUT_STUTTER_LOG's lines). Was: g18o failed on 0.52-0.56 s re-runs at the continue screen's shadows, 30 frames
        # into the slowing)
        $held = $null
        foreach ($m in ($def.m | Where-Object { $_.aside })) {
            $spec = $m.env['SPIKEOUT_TEST_PLAY_MS']
            $stepped = Get-Content "$out/$tag-$($m.name).txt" -ErrorAction SilentlyContinue | Select-String 'stepping aside after frame (\d+)' | Select-Object -First 1
            if ($spec -and $stepped) { $held = @([uint64]($spec -split ':')[0], [uint64]$stepped.Matches[0].Groups[1].Value) }
        }
        foreach ($m in $def.m) {
            $file = "$out/$tag-$($m.name).txt"
            $text = Get-Content $file -ErrorAction SilentlyContinue
            $crash = Get-ChildItem (Join-Path $out "crash-$tag-$($m.name)") -Filter 'crash-*.txt' -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($crash) { $why += "$($m.name): CRASHED: $((Get-Content $crash.FullName -TotalCount 1)) ($($crash.FullName))" }
            # (what must never happen (tools/faults.hpp): a board failed, rollback refusing to go back. Said on stderr only
            # until 2026-12-04, never read: a machine stopped at frame 4103 of 9000 passed. Every machine, a leaver too)
            $fault = $text | Select-String '^Faults: [1-9]' | Select-Object -Last 1
            if ($fault) { $why += "$($m.name): $($fault.Line.Trim())" }
            if ($m.leaves) { continue } # (a machine that left on purpose: the others' view of it is what's checked)
            if ($def.ends) { # (the host gone before the start: the room closed (each left saying why), or, the host vanished,
                             # taken over by another (Session's host change): its lobby waits for seats, as the window's does)
                if (-not ($text | Select-String 'room is closed|closed the room|the game didn.t start|this machine hosts the room now|hosts the room now' -Quiet)) {
                    $why += "$($m.name): neither saw the room close nor a new host take it"
                }
                continue
            }
            if ($stuck -contains $m.name) { $why += "$($m.name): still running at its time (stood still or held)" }
            $d = $text | Select-String 'Network: (\d+) hash checks differed' | Select-Object -Last 1
            if (-not $d) { $why += "$($m.name): never finished (no hash count)"; continue }
            if (-not ($text | Select-String '^Faults: ' -Quiet)) { $why += "$($m.name): never finished (no fault count)" }
            if ([int]$d.Matches[0].Groups[1].Value -ne 0) { $why += "$($m.name): $($d.Line.Trim())" }
            $w = $text | Select-String 'the longest a frame waited for inputs: (\d+) ms' | Select-Object -Last 1
            if ($w -and [int]$w.Matches[0].Groups[1].Value -gt 1000) {
                # (a spectator's wait holds nobody: on a busy PC (four games and it) noted, as a pause is; -Players 4 g16o's
                # 1.19 s at its watched player's leave, 0.55 s with three, 2026-12-02)
                if ($m.watch -and $busy) { $notes += "$($m.name): waited $($w.Matches[0].Groups[1].Value) ms for inputs, $($busyWhy): not judged" }
                else { $why += "$($m.name): waited $($w.Matches[0].Groups[1].Value) ms for inputs" }
            }
            if (-not $m.slowed -and ($text | Select-String 'stepping aside after frame' -Quiet)) {
                if ($busy) { $notes += "$($m.name): stepped aside, $($busyWhy): not judged" } else { $why += "$($m.name): stepped aside (not wanted here)" }
            }
            if ($m.watch) {
                if (-not ($text | Select-String 'watching \d cabinets|the game in progress\): the host let us in|watching .* the host let us in' -Quiet)) { $why += "$($m.name): never watched" }
            } elseif ($m.name -ne 'host' -and -not ($text | Select-String 'seat \d taken from frame|playing seat' -Quiet)) { $why += "$($m.name): never took a seat" }
            # (a spectator's after the room it watched ended (the players' runs over, nobody to answer): not judged; it then
            # stops as the window's does. A slow spectator ~20 s behind asked at a coin as the players finished, -Players 4
            # g16o, 2026-12-02)
            $ended = $text | Select-String "the host isn't answering: watching ended" | Select-Object -First 1
            $waits = @($text | Select-String 'no state of it came|stood still' | Where-Object { -not ($m.watch -and $ended -and $_.LineNumber -gt $ended.LineNumber) })
            if ($waits.Count) { $why += "$($m.name): $(($waits[0].Line).Trim())" }
            if ($text | Select-String 'bytes differ \(real/made\)' -Quiet) { $why += "$($m.name): made packets differed from real ones (node check)" }
            if ($def.want -and $def.want[$m.name] -and -not ($def.want_one -and $mode -ne 'o') -and -not ($text | Select-String $def.want[$m.name] -Quiet)) { $why += "$($m.name): no '$($def.want[$m.name])'" }
            # Limits (the owner's: "not slowing the game down" measured, 2026-11-27). Its pace: a player not slowed on
            # purpose, not the far one, keeps the arcade's speed (57.52 a second) within $MinFps (one PC, 3-4 machines
            # with bots: 56.5-57.0 measured).
            # Judged as two things (2026-11-28): its steady speed, the median of each 300 frames' own (gamerun's "Pace
            # steady"), and its longest pause (a join, a shadow's load, a host change: short ones are the design, a long one
            # isn't). The whole run's average mixed the two: a case with many joins failed on a few pauses at 57.3 steady.
            $isFar = $m.env.ContainsKey('SPIKEOUT_TEST_LATENCY')
            $steady = $text | Select-String 'Pace steady: each 300 frames. speed: median ([\d.]+) a second' | Select-Object -Last 1
            $gapLine = $text | Select-String 'Pace: .* the longest gap (\d+) ms' | Select-Object -Last 1
            $minFps = if ($def.minfps) { $def.minfps } else { $MinFps }
            # (a case's own pause limit, maxpause: a known pause kept for after 0.2.0, the rest judged as ever)
            $maxPause = if ($def.maxpause) { $def.maxpause } else { $MaxPauseMs }
            if ($steady -and -not $m.slowed -and -not $isFar -and [double]$steady.Matches[0].Groups[1].Value -lt $minFps) {
                if ($busy) { $notes += "$($m.name): steady $($steady.Matches[0].Groups[1].Value) frames a second, $($busyWhy): not judged" }
                else { $why += "$($m.name): steady speed $($steady.Matches[0].Groups[1].Value) frames a second (under $minFps)" }
            }
            $longest = if ($gapLine) { [double]$gapLine.Matches[0].Groups[1].Value } else { $null }
            if ($held -and $null -ne $longest -and $longest -gt $maxPause) { # (the held stretch's pauses apart: above)
                $out_ = 0.0; $in_ = 0.0
                $stutters = @($text | Select-String '^stutter: frame (\d+), ([\d.]+) ms')
                foreach ($s in $stutters) {
                    $f = [uint64]$s.Matches[0].Groups[1].Value; $g = [double]$s.Matches[0].Groups[2].Value
                    if ($f -ge $held[0] -and $f -le $held[1]) { $in_ = [Math]::Max($in_, $g) } else { $out_ = [Math]::Max($out_, $g) }
                }
                if ($stutters.Count) { # (none: the run's longest as before)
                    if ($in_ -gt $maxPause) { $notes += "$($m.name): a pause of $([int]$in_) ms while the slowed player held the room (frames $($held[0])-$($held[1])): not judged" }
                    $longest = $out_
                }
            }
            if ($null -ne $longest -and -not $m.slowed -and -not $isFar -and $longest -gt $maxPause) {
                if ($busy) { $notes += "$($m.name): a pause of $([int]$longest) ms, $($busyWhy): not judged" }
                else { $why += "$($m.name): a pause of $([int]$longest) ms (over $maxPause)" }
            }
            # The slowed one (-Aside): it stepped aside, and took its seat back by itself afterwards.
            if ($m.aside) {
                $aside = $text | Select-String 'stepped aside at frame (\d+)' | Select-Object -First 1
                if (-not $aside) { $why += "$($m.name): slowed, but never stepped aside" }
                else {
                    $at = [uint64]$aside.Matches[0].Groups[1].Value
                    # (its own seat's, the first taken: another's taken meanwhile isn't it, g22jo's joiner, 2026-12-05)
                    $own = $text | Select-String 'seat (\d+) taken from frame' | Select-Object -First 1
                    $seat = if ($own) { $own.Matches[0].Groups[1].Value } else { '\d+' }
                    $back = $text | Select-String "seat $seat taken from frame (\d+)" | Where-Object { [uint64]$_.Matches[0].Groups[1].Value -gt $at } | Select-Object -First 1
                    if (-not $back) { $why += "$($m.name): stepped aside at $at, never took its seat back" }
                    else {
                        # (and only once fast again: not before its slowing's end (SPIKEOUT_TEST_PLAY_MS's UNTIL). A stepped-aside PC
                        # is near the room's frame while the room stands for its board's state, and "caught up" there took the seat
                        # back still slow (the internet case oneboard, 2026-12-05): CatchUp proves its pace first now)
                        $until = ($m.env['SPIKEOUT_TEST_PLAY_MS'] -split ':')[2]
                        $backAt = [uint64]$back.Matches[0].Groups[1].Value
                        if ($until -and $backAt -lt [uint64]$until) { $why += "$($m.name): took its seat back from frame $backAt, still slowed (to $until)" }
                    }
                }
            }
        }
        # The far player (SPIKEOUT_TEST_LATENCY): its delay and lead together above every near player's delay (it pays its
        # own lag, by running ahead first: docs/room-timing.md; delay alone was the wrong test), and theirs at most their base
        # (3 frames: the floor that keeps rollbacks rare), as the host's last timing plan has them (seats by joining order)
        $farIdx = @($def.m | Sort-Object { $_.at } | ForEach-Object { $_.env.ContainsKey('SPIKEOUT_TEST_LATENCY') }).IndexOf($true)
        $hostText = Get-Content "$out/$tag-host.txt" -ErrorAction SilentlyContinue
        $plan = $hostText | Select-String "room's timing plan" | Select-Object -Last 1
        $farLeaves = @($def.m | Sort-Object { $_.at } | Where-Object { $_.env.ContainsKey('SPIKEOUT_TEST_LATENCY') -and $_.leaves }).Count -gt 0
        if ($farLeaves) { # (the far one leaving on purpose (g23l): the last plan from before anyone left)
            $leftAt = ($hostText | Select-String ' left$' | Select-Object -First 1).LineNumber
            if ($leftAt) { $plan = $hostText | Select-String "room's timing plan \d" | Where-Object { $_.LineNumber -lt $leftAt } | Select-Object -Last 1 }
        }
        # (judged with two near players or more: two players alone are each other's far one, the plan rightly splitting the
        # trip between them, both delay 1, -Players 2's g33e, 2026-12-02)
        if ($farIdx -ge 0 -and $plan -and -not ($def.m | Where-Object { $_.name -eq 'host' -and $_.leaves }) -and
            @($def.m | Where-Object { -not $_.watch }).Count -ge 3) {
            $delays = @{}; $aheads = @{}
            foreach ($x in [regex]::Matches($plan.Line, 'seat (\d+) delay (\d+) ahead (\d+)')) {
                $delays[[int]$x.Groups[1].Value] = [int]$x.Groups[2].Value; $aheads[[int]$x.Groups[1].Value] = [int]$x.Groups[3].Value
            }
            $farSeat = $farIdx + 1
            $near = @($delays.Keys | Where-Object { $_ -ne $farSeat -and $_ -le @($def.m).Count })
            foreach ($s in $near) {
                if ($delays[$s] -gt 3) { $why += "seat ${s}: delay $($delays[$s]) beside a far player (over its base, 3)" }
                # (the far one pays its own lag: its delay plus how far its game runs ahead, docs/room-timing.md)
                if ($delays.ContainsKey($farSeat) -and $delays[$farSeat] + $aheads[$farSeat] -le $delays[$s]) { $why += "far seat ${farSeat}: delay $($delays[$farSeat]) + ahead $($aheads[$farSeat]), not above near seat $s's delay $($delays[$s])" }
            }
        }
        # (the made-packet check alone, set aside until after 0.2.0 (the owner, 2026-11-30): listed apart. In the one FAILED
        # list, a case failing for it hid any other reason it had: one board's "too far back to go" and a board stopped at
        # frame 4103 went unseen for rounds, 2026-12-04)
        $real = @($why | Where-Object { $_ -notmatch 'made packets differed from real ones \(node check\)' })
        if ($real.Count) { "$tag : FAILED (CPU $cpuAvg%)"; $why | ForEach-Object { "    $_" }; $failed += $tag }
        elseif ($why) { "$tag : node check only (CPU $cpuAvg%)"; $why | ForEach-Object { "    $_" }; $nodeOnly += $tag }
        else { "$tag : passed (CPU $cpuAvg%)" }
        $notes | ForEach-Object { "    note: $_" }
    }
}
Remove-Item Env:GAMERUN_FLUSH -ErrorAction SilentlyContinue
if ($nodeOnly) { "NODE CHECK ONLY (set aside until after 0.2.0): $($nodeOnly -join ', ')" }
if ($failed) { "FAILED: $($failed -join ', ')"; exit 1 }
'all passed'
exit 0 # (not the last process's exit code: a caller reading $LASTEXITCODE saw 1 after a pass, 2026-12-07)
