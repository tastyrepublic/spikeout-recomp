# A player who loses every other player at once, with no goodbye (issue 52; docs/netplay.md, "Losing everyone at once"):
# the game held, the room looked for on the lobby, back into it or on here. A private room on the real lobby, every
# machine on this PC (a bot each); the way between them and to the lobby cut by the tests' switches
# (SPIKEOUT_TEST_LINE cut=, SPIKEOUT_TEST_LOBBY_DOWN), nothing done to this PC's own network. One case at a time, and
# never beside another network test.
#
#   tools/room-return-tests.ps1 [-Only r1,w2,...] [-Modes e,o]
#
#   r1/w1   our own internet gone 12 s (the way to everyone and to the lobby): held, "no internet", back in the room
#   r2/w2   only the way between the two dead, 8 s: the lobby answers at once, back in as soon as the host does
#   r3/w3   the host really gone (killed): the room gone from the lobby, the game goes on here, hosted under its code
#   w4      the host listed but silent for good: given up after ~10 s, the game goes on here (gamerun only looks whether
#           the room is there)
#   r5/w5   our internet gone for good, the player goes on alone (gamerun --net-go-on; the window's button held 2 s)
#   w6      as w5, our internet back later: told that nobody can join yet, then listed, the code told
#   r6      three players, one cut off 12 s: the other two play on, never held; the third comes back
#   w7      the room full meanwhile (another player in our seat): ours goes on here (a gamerun host tells the lobby of no
#           seat taken, so its own refusal says it)
#   r8      the host leaves with a goodbye: never held, hosted here at once
# The room's own host (docs/netplay.md, "The host losing everyone"):
#   r1's    the player's internet gone: the host asks the lobby and plays on, never held
#   h2/v2   the host's own internet gone 12 s (the lobby's connection dead with it), one player: held, on as the host,
#           listed again under its code, the player back in
#   h3/v3   the same 40 s, two players: they play on, one of them the host; the old host back in as a player
#   h4      for good: the host plays on alone (gamerun --net-go-on)
#   h5/v5   only the way to the two others dead, the lobby answering: told that they play on, back in with them
#   h6      the player killed: the host plays on, never held, still listed
# v: the window hosts. -LocalLobby: the lobby of lobby/ run on this PC (needs its node_modules), not the live one.
# r: gamerun; w: the window (opens on the screen: leave it alone). Outputs in build/room-return.
param([string[]]$Only, [string[]]$Modes = @('e'), [int]$Frames = 5400, [switch]$LocalLobby)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
Set-Location $root
$out = (New-Item -ItemType Directory -Force 'build/room-return').FullName
$roms = if (Test-Path 'build/roms/spikeofe') { (Resolve-Path 'build/roms/spikeofe').Path } else { 'Z:\Emu\spikeout-recomp\build\roms\spikeofe' }
$gamerun = (Resolve-Path 'build/gamerun.exe').Path
$window = (Resolve-Path 'build/spikeout.exe').Path
$lobby = 'wss://spikeout-lobby.spikeout-lobby.workers.dev/v1/lobby'
# (times in seconds from the player's own start; hostcut: from the host's, 8 s before)
$cases = [ordered]@{
    'h2' = @{ hostcut = @(40, 52); hostdown = @(40, 52); hostwant = @('the game stands still', 'the game goes on from frame|heard from the room again', 'on the lobby as \w+ \(taken over\)'); hostheld = $true; want = @('every other player lost'); back = $true }
    'h3' = @{ hostcut = @(44, 84); hostdown = @(44, 84); third = 10; frames = 8000; hostwant = @('the game stands still', 'the room is still there', 'in progress'); hostheld = $true; want = @('hosts the room now', 'joined, seat 1') }
    'h4' = @{ hostcut = @(40, 9999); hostdown = @(40, 9999); hostopts = @('--net-go-on', '6'); killplayer = 32; hostwant = @('the game stands still', 'going on without them', 'the game goes on from frame'); hostheld = $true }
    'h5' = @{ hostcut = @(44, 9999); third = 10; frames = 8000; hostwant = @('the room is still there', 'in progress'); hostheld = $true; want = @('hosts the room now', 'joined, seat 1') }
    'h6' = @{ killplayer = 30; hostwant = @('the lobby asked whether', 'the room is still ours', 'still on the lobby as'); hostnever = @('the game stands still') }
    'h7' = @{ hostlobby = @(30, 40); hostdead = $true; third = 85; frames = 8000; hostwant = @('the game goes on: the room listed again', 'listed again as \w+ \(its code\)', 'joined, seat 3'); hostnever = @('the game stands still', 'the lobby asked whether') }
    'h8' = @{ hostlobby = @(30, 75); hostdead = $true; third = 115; frames = 10000; hostwant = @('not listed again \(no answer\)', 'listed again as \w+ \(its code\)', 'joined, seat 3'); hostnever = @('the game stands still', 'the lobby asked whether') }
    'v7' = @{ wh = $true; hostlobby = @(34, 44); hostdead = $true; third = 85; frames = 8000; hostwant = @('the game goes on: the room listed again', 'listed again as \w+ \(its code\)', 'joined, seat 3'); hostnever = @('the game stands still', 'lost screen', 'the lobby asked whether') }
    'v2' = @{ wh = $true; hostcut = @(40, 52); hostdown = @(40, 52); hostwant = @('lost screen: .*internet connection seems to be down', 'the game goes on from frame|heard from the room again', 'net: the room on the lobby: \w{6}$'); hostheld = $true; want = @('every other player lost'); back = $true }
    'v3' = @{ wh = $true; hostcut = @(48, 88); hostdown = @(48, 88); third = 10; frames = 8000; hostwant = @('lost screen: .*internet connection seems to be down', 'net: back in the room', 'notice: BACK IN THE ROOM'); hostheld = $true; want = @('hosts the room now', 'joined, seat 1') }
    'v5' = @{ wh = $true; hostcut = @(48, 58); third = 10; frames = 8000; hostwant = @('net: back in the room', 'notice: BACK IN THE ROOM'); hostheld = $true; want = @('hosts the room now', 'joined, seat 1') }
    'v6' = @{ wh = $true; killplayer = 30; hostwant = @('the lobby asked whether', 'the room is still ours'); hostnever = @('the game stands still', 'lost screen') }
    'r1' = @{ cut = @(30, 42); lobbydown = @(30, 42); hostwant = @('the room is still ours', 'still on the lobby as'); want = @('every other player lost', 'the room is still there', 'joined in progress|in progress'); back = $true }
    'r2' = @{ cut = @(30, 38); want = @('every other player lost', 'the room is still there'); back = $true }
    'r3' = @{ killhost = 30; want = @('every other player lost', 'the room is gone', 'the game goes on from frame', 'taken over') }
    'r5' = @{ cut = @(30, 9999); lobbydown = @(30, 9999); opts = @('--net-go-on', '6'); want = @('every other player lost', 'going on without them', 'the game goes on from frame') }
    'r6' = @{ cut = @(30, 42); lobbydown = @(30, 42); third = 12; want = @('every other player lost', 'the room is still there'); back = $true }
    'r8' = @{ hostopts = @('--net-leave-at', '2400'); want = @('this machine hosts the room now'); never = @('every other player lost') }
    'w1' = @{ w = $true; cut = @(40, 52); lobbydown = @(40, 52); want = @('every other player lost', 'lost screen: .*internet connection seems to be down', 'net: back in the room', 'notice: BACK IN THE ROOM'); back = $true }
    'w2' = @{ w = $true; cut = @(40, 48); want = @('every other player lost', 'lost screen: .*The room is still there', 'net: back in the room', 'notice: BACK IN THE ROOM'); back = $true }
    'w3' = @{ w = $true; killhost = 40; want = @('every other player lost', 'the room is gone', 'the game goes on from frame', 'notice: THE ROOM IS GONE: YOU HOST IT NOW, CODE') }
    'w4' = @{ w = $true; hostcut = @(48, 9999); want = @('every other player lost', "the room's host doesn't answer", 'the game goes on from frame') }
    'w5' = @{ w = $true; cut = @(40, 9999); lobbydown = @(40, 9999); env = @{ SPIKEOUT_TEST_LOST_HOLD = '4' }; want = @('every other player lost', "the player's choice", 'the game goes on from frame', "lost screen: held: You're offline", "notice: PLAYING WITHOUT .*: YOU'RE OFFLINE") }
    'w6' = @{ w = $true; cut = @(40, 75); lobbydown = @(40, 75); frames = 9000; env = @{ SPIKEOUT_TEST_LOST_HOLD = '4' }; want = @("the player's choice", 'the game goes on from frame', "notice: PLAYING WITHOUT .*: YOU'RE OFFLINE", 'listed again as \w+', 'notice: YOU ARE BACK ONLINE: OTHERS CAN JOIN YOU WITH CODE') }
    'w7' = @{ w = $true; cut = @(40, 64); lobbydown = @(40, 64); seats = 2; late = 56; want = @('every other player lost', 'lost screen: .*The room is full', 'the room is full after', 'the game goes on from frame', 'notice: PLAYING WITHOUT') }
}
$failed = @()
$dev = $null
if ($LocalLobby) {
    $lobby = 'ws://127.0.0.1:8791/v1/lobby'
    $dev = Start-Process node -ArgumentList @('node_modules/wrangler/bin/wrangler.js', 'dev', '--port', '8791', '--ip', '127.0.0.1', '--persist-to', "$out\lobby") -WorkingDirectory "$root\lobby" -RedirectStandardOutput "$out\lobby.txt" -RedirectStandardError "$out\lobby.err" -NoNewWindow -PassThru
    for ($i = 0; $i -lt 300 -and -not (Select-String "$out\lobby.txt" -Pattern 'Ready on' -Quiet -ErrorAction SilentlyContinue); $i++) { Start-Sleep -Milliseconds 200 }
    if (-not (Select-String "$out\lobby.txt" -Pattern 'Ready on' -Quiet)) { taskkill /pid $dev.Id /T /F | Out-Null; throw "the lobby didn't start: $out\lobby.txt" }
    $env:SPIKEOUT_TEST_LOBBY = $lobby
}
try {
foreach ($case in $cases.Keys) {
    $c = $cases[$case]
    foreach ($mode in $Modes) {
        $tag = "$case$mode"
        if ($Only -and $Only -notcontains $case -and $Only -notcontains $tag) { continue }
        if ($c.w -and $mode -eq 'o' -and $Modes -contains 'e') { continue } # (the window's board mode is its own, Auto)
        $n = if ($c.frames) { $c.frames } else { $Frames }
        Remove-Item "$out\$tag-*" -Recurse -Force -ErrorAction SilentlyContinue
        $env:GAMERUN_FLUSH = '1'
        $seats = if ($c.seats) { $c.seats } else { 3 }
        $common = @($roms, '--no-sound', '--no-2d', '--pace', '--net-rollback', '12', '--input-delay', 'auto', '--blocks', '999999999999', '--lobby', $lobby)
        if ($mode -eq 'o') { $common += @('--net-one-board', '1', '--one-board-auto', '--one-board-held') }
        function Run($who, $opts, [hashtable]$e = @{}) {
            $saved = @{}
            foreach ($k in $e.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k); Set-Item "Env:$k" $e[$k] }
            $p = Start-Process $gamerun -ArgumentList ($common + $opts) -RedirectStandardOutput "$out\$tag-$who.txt" -RedirectStandardError "$out\$tag-$who.err" -NoNewWindow -PassThru
            foreach ($k in $e.Keys) { if ($null -eq $saved[$k]) { Remove-Item "Env:$k" -ErrorAction SilentlyContinue } else { Set-Item "Env:$k" $saved[$k] } }
            $p
        }
        # (one machine's line cut, never both: their clocks start at different moments, so two cuts came one after the
        # other, and the player was lost twice)
        $gap = 8
        $hostenv = @{}
        if ($c.hostcut) { $hostenv.SPIKEOUT_TEST_LINE = "cut=0@$($c.hostcut[0])-$($c.hostcut[1])" }
        if ($c.hostdown) { $hostenv.SPIKEOUT_TEST_LINE += ",deaf=$($c.hostdown[0])-$($c.hostdown[1])"; $hostenv.SPIKEOUT_TEST_LOBBY_DOWN = "$($c.hostdown[0])-$($c.hostdown[1])"; $hostenv.SPIKEOUT_TEST_LOBBY_DEAD = '1' }
        if ($c.hostlobby) { $hostenv.SPIKEOUT_TEST_LOBBY_DOWN = "$($c.hostlobby[0])-$($c.hostlobby[1])"; $hostenv.SPIKEOUT_TEST_LOBBY_DEAD = '1' }
        $t0 = Get-Date
        if ($c.wh) {
            $d = "$out\$tag-window"
            New-Item -ItemType Directory -Force $d | Out-Null
            Copy-Item $window "$d\spikeout.exe" -Force
            Set-Content "$d\portable.txt" ''
            "player_name = WINDOW`nshow_fps = 1`nshow_net = 1`ncheck_updates = 0" | Set-Content "$d\settings.ini"
            $hostenv.SPIKEOUT_TEST_HOST = "$seats"
            $hostenv.SPIKEOUT_TEST_BOT = '501'
            foreach ($k in $hostenv.Keys) { Set-Item "Env:$k" $hostenv[$k] }
            $hostp = Start-Process "$d\spikeout.exe" -ArgumentList @($roms, '--frames', "$n") -WorkingDirectory $d -RedirectStandardOutput "$out\$tag-host.txt" -RedirectStandardError "$out\$tag-host.err" -PassThru
            foreach ($k in $hostenv.Keys) { Remove-Item "Env:$k" -ErrorAction SilentlyContinue }
        } else {
        $hostp = Run 'host' (@('--net-host', "rr-$tag", '--private', '--seats', "$seats", '--net-start-alone', '--bot', '501', '--frames', "$($n + 900)") + $(if ($c.hostopts) { $c.hostopts } else { @() })) $hostenv
        }
        $code = $null
        for ($i = 0; $i -lt 400 -and -not $code -and -not $hostp.HasExited; $i++) {
            Start-Sleep -Milliseconds 100
            $m = Select-String -Path "$out\$tag-host.txt" -Pattern '(?:on the lobby as|test room) (\w+)' -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($m) { $code = $m.Matches[0].Groups[1].Value }
        }
        if (-not $code) { "$tag : FAILED"; '    the host got no room code'; $failed += $tag; Stop-Process -Id $hostp.Id -Force -ErrorAction SilentlyContinue; continue }
        $rest = $gap - ((Get-Date) - $t0).TotalSeconds
        if ($rest -gt 0) { Start-Sleep -Milliseconds ([int]($rest * 1000)) }
        $env1 = @{}
        if ($c.cut) { $env1.SPIKEOUT_TEST_LINE = "cut=0@$($c.cut[0])-$($c.cut[1])" }
        if ($c.lobbydown) { $env1.SPIKEOUT_TEST_LOBBY_DOWN = "$($c.lobbydown[0])-$($c.lobbydown[1])" }
        if ($c.env) { foreach ($k in $c.env.Keys) { $env1[$k] = $c.env[$k] } }
        $t1 = Get-Date
        if ($c.w) {
            $d = "$out\$tag-window"
            New-Item -ItemType Directory -Force $d | Out-Null
            Copy-Item $window "$d\spikeout.exe" -Force
            Set-Content "$d\portable.txt" ''
            "player_name = WINDOW
show_fps = 1
show_net = 1
check_updates = 0" | Set-Content "$d\settings.ini"
            $env1.SPIKEOUT_TEST_JOIN = $code
            $env1.SPIKEOUT_TEST_BOT = '502'
            foreach ($k in $env1.Keys) { Set-Item "Env:$k" $env1[$k] }
            $player = Start-Process "$d\spikeout.exe" -ArgumentList @($roms, '--frames', "$n") -WorkingDirectory $d `
                -RedirectStandardOutput "$out\$tag-player.txt" -RedirectStandardError "$out\$tag-player.err" -PassThru
            foreach ($k in $env1.Keys) { Remove-Item "Env:$k" -ErrorAction SilentlyContinue }
        } else {
            $player = Run 'player' (@('--net-join', $code, '--net-catch-up', '--bot', '502', '--frames', "$n") + $(if ($c.opts) { $c.opts } else { @() })) $env1
        }
        $others = @()
        foreach ($k in 'third', 'late') {
            if (-not $c[$k]) { continue }
            $rest = $c[$k] - ((Get-Date) - $t1).TotalSeconds
            if ($rest -gt 0) { Start-Sleep -Milliseconds ([int]($rest * 1000)) }
            $others += @{ name = $k; p = (Run $k @('--net-join', $code, '--net-catch-up', '--bot', '503', '--frames', "$($n + 300)")) }
        }
        if ($c.killhost) {
            $rest = $c.killhost - ((Get-Date) - $t1).TotalSeconds
            if ($rest -gt 0) { Start-Sleep -Milliseconds ([int]($rest * 1000)) }
            Stop-Process -Id $hostp.Id -Force
        }
        if ($c.killplayer) {
            $rest = $c.killplayer - ((Get-Date) - $t1).TotalSeconds
            if ($rest -gt 0) { Start-Sleep -Milliseconds ([int]($rest * 1000)) }
            Stop-Process -Id $player.Id -Force
        }
        $limit = $t0.AddSeconds(($n + 900) / 57.52 + 100 + $(if ($c.hostheld) { 60 } else { 0 }))
        $why = @()
        foreach ($p in @(@{ name = 'player'; p = $player }) + $others + @(@{ name = 'host'; p = $hostp })) {
            $left = [Math]::Max(1, ($limit - (Get-Date)).TotalMilliseconds)
            if (-not $p.p.WaitForExit([int]$left)) { Stop-Process -Id $p.p.Id -Force -ErrorAction SilentlyContinue; $why += "$($p.name): still running at the end: stood still" }
        }
        # The checks
        $text = Get-Content "$out\$tag-player.txt" -ErrorAction SilentlyContinue
        foreach ($w in $c.want) { if (-not ($text | Select-String $w -Quiet)) { $why += "player: no '$w'" } }
        $hostsaid = Get-Content "$out\$tag-host.txt" -ErrorAction SilentlyContinue
        foreach ($w in $c.hostwant) { if (-not ($hostsaid | Select-String $w -Quiet)) { $why += "host: no '$w'" } }
        foreach ($w in $c.hostnever) { if ($hostsaid | Select-String $w -Quiet) { $why += "host: '$w' (not wanted here)" } }
        if ($hostsaid | Select-String 'differs from seat' -Quiet) { $why += 'host: out of step' }
        foreach ($w in $c.never) { if ($text | Select-String $w -Quiet) { $why += "player: '$w' (not wanted here)" } }
        if ($text | Select-String 'differs from seat' -Quiet) { $why += 'player: out of step' }
        # (hostcut: only what the host sends is lost; it hears the player still, whose sending is held to a trickle: up to
        # ~2 s for its inputs, until it goes silent)
        $most = if ($c.hostcut) { 2500 } else { 1000 }
        $names = @($others | ForEach-Object { $_.name })
        if (-not $c.killhost -and -not ($c.hostopts -and -not $c.hostheld) -and -not $c.wh) { $names += 'host' }
        if (-not $c.w -and -not $c.killplayer) { $names += 'player' }
        foreach ($n in $names) {
            $lines = Get-Content "$out\$tag-$n.txt" -ErrorAction SilentlyContinue
            $h = $lines | Select-String 'Network: (\d+) hash checks differed' | Select-Object -Last 1
            if (-not $h) { $why += "${n}: never finished" } elseif ([int]$h.Matches[0].Groups[1].Value -ne 0) { $why += "${n}: $($h.Line.Trim())" }
            if ($n -ne 'player' -and -not ($n -eq 'host' -and $c.hostheld) -and ($lines | Select-String 'every other player lost' -Quiet)) { $why += "${n}: held (only the player cut off is)" }
            $wait = $lines | Select-String 'the longest a frame waited for inputs: (\d+) ms' | Select-Object -Last 1
            if ($wait -and $n -ne 'player' -and -not ($n -eq 'host' -and $c.hostheld) -and [int]$wait.Matches[0].Groups[1].Value -gt $most) { $why += "${n}: waited $($wait.Matches[0].Groups[1].Value) ms for inputs" }
        }
        # (gone on alone: never back at the old host's door; the tries of its 10 s of looking are a few joins)
        if (-not $c.back -and $c.w -and @(Get-Content "$out\$tag-host.txt" | Select-String 'WINDOW joined').Count -gt 4) { $why += 'host: the player gone on alone kept coming back' }
        # (back: the host let the player in a second time)
        if ($c.back -and @($hostsaid | Select-String 'joined, seat 2').Count -lt 2) { $why += 'host: the player never came back to its seat' }
        $why += @(& "$PSScriptRoot/faults-check.ps1" -Files (Get-ChildItem "$out\$tag-*.txt" | ForEach-Object FullName))
        $why = @($why | Where-Object { $_ })
        if ($why) { "$tag : FAILED"; $why | ForEach-Object { "    $_" }; $failed += $tag } else { "$tag : passed" }
    }
}
} finally {
    if ($dev) { taskkill /pid $dev.Id /T /F | Out-Null; Remove-Item Env:SPIKEOUT_TEST_LOBBY -ErrorAction SilentlyContinue }
}
Remove-Item Env:GAMERUN_FLUSH -ErrorAction SilentlyContinue
if ($failed) { "FAILED: $($failed -join ', ')"; exit 1 }
'all passed'
exit 0
