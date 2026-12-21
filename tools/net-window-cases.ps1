# The window's own network cases (docs/test-matrix.md W1-W6): a gamerun host on this network (a bot, starting at once)
# and the window joining it through its menu (SPIKEOUT_MENU_KEYS: no real keystrokes, the owner's rule), the window
# played by a bot too (SPIKEOUT_TEST_BOT). Each case passes when the host and the window end with 0 hash checks
# differed, the host never waited over 1 s for inputs, and the case's own lines are in the window's log.
#
#   tools/net-window-cases.ps1 [-Only w1,w4p,...] [-Frames 6000]
#
#   w1   the menu opened in the game for 5 s (the game goes on: the host isn't held)
#   w2   the window minimized for 10 s, then restored (Win32 ShowWindow, no keystrokes)
#   w3   F9 in a network game with --net-save-key: every cabinet saved; F10 refused
#   w4p  the window put out of step (SPIKEOUT_TEST_POKE): "GETTING BACK IN STEP" shown, then gone
#   w4v  a third player (gamerun) vanishes: no cover left on for good, the window plays on
#   w5   the window slowed in play (SPIKEOUT_TEST_PLAY_MS): it steps aside, the WATCHING notice and cover, back later
#   w6c  the window closed with its X (WM_CLOSE): the host sees it leave (a goodbye), plays on
#   w6k  the window ended as a crash: the host drops it after the drop's wait, plays on
# The windows open on the screen and run at the arcade's speed: leave them alone. Outputs in build/net-window-cases.
param([string[]]$Only, [int]$Frames = 6000)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
Set-Location $root
$out = (New-Item -ItemType Directory -Force 'build/net-window-cases').FullName
$roms = if (Test-Path 'build/roms/spikeofe') { (Resolve-Path 'build/roms/spikeofe').Path } else { 'Z:\Emu\spikeout-recomp\build\roms\spikeofe' }
$gamerun = (Resolve-Path 'build/gamerun.exe').Path
$window = (Resolve-Path 'build/spikeout.exe').Path
$fps = 57.52
Add-Type -Namespace W -Name U -MemberDefinition '[DllImport("user32.dll")] public static extern bool ShowWindow(System.IntPtr h, int c);' -ErrorAction SilentlyContinue
# (the window's keys: Network play, Join a game, a few seconds for the list, the first game, Join; then the case's own)
$join = 'esc,down,enter' + (',F13' * 8) + ',enter,enter,enter'
$wait = { param($s) ',F13' * [int]($s * 4) } # (F13: a quarter of a second each)
$cases = [ordered]@{
    'w1'  = @{ keys = $join + (& $wait 30) + ',esc' + (& $wait 5) + ',esc'; want = @('menu opened', 'menu closed') }
    'w2'  = @{ minimize = 40; want = @() }
    'w3'  = @{ keys = $join + (& $wait 30) + ',F9' + (& $wait 2) + ',F10,F10'; opts = @('--net-save-key'); want = @('spikeout-net-\d+\.state') }
    'w4p' = @{ env = @{ SPIKEOUT_TEST_POKE = '0:100100=12@2400' }; want = @('cover: GETTING BACK IN STEP', 'cover: \(none\)') }
    'w4v' = @{ third = @('--net-vanish-at', '3000'); want = @() }
    'w5'  = @{ env = @{ SPIKEOUT_TEST_PLAY_MS = '2400:25:3600' }; want = @('stepping aside after frame', 'cover: WATCHING', 'notice: WATCHING') }
    'w6c' = @{ close = 50; ends = $true; hostwants = @('left') }
    'w6k' = @{ kill = 50; ends = $true; hostwants = @('dropped') }
}
$failed = @()
foreach ($case in $cases.Keys) {
    if ($Only -and $Only -notcontains $case) { continue }
    $c = $cases[$case]
    $d = "$out\$case"
    New-Item -ItemType Directory -Force $d | Out-Null
    Remove-Item "$d\*" -Recurse -Force -ErrorAction SilentlyContinue
    # (the window copied beside its portable.txt: portable mode is the exe's folder's, so run from build\ it used the
    # owner's own settings and menu, and the menu keys went astray, 2026-11-29)
    Copy-Item $window "$d\spikeout.exe" -Force
    Set-Content "$d\portable.txt" ''
    "player_name = WINDOW`nshow_fps = 1`nshow_net = 1`ncheck_updates = 0" | Set-Content "$d\settings.ini"
    $game = "nwc-$case-$PID"
    $env:GAMERUN_FLUSH = '1'
    # (the gamerun players a little longer than the window: the window ends first, as one player leaving a room. The two
    # ending together, the host could go first, and the window, a little behind after watching (w5), stood waiting for
    # it with its cover on as it ended, 2026-11-29)
    $common = @($roms, '--no-sound', '--no-2d', '--pace', '--net-rollback', '12', '--input-delay', 'auto', '--frames', "$($Frames + 1200)", '--blocks', '999999999999')
    $hostp = Start-Process $gamerun -ArgumentList ($common + @('--net-host', $game, '--seats', '3', '--net-start-alone', '--bot', '401')) `
        -RedirectStandardOutput "$d\host.txt" -RedirectStandardError "$d\host.err" -NoNewWindow -PassThru
    Start-Sleep -Seconds 3
    $third = $null
    if ($c.third) { $third = Start-Process $gamerun -ArgumentList ($common + @('--net-join', $game, '--net-catch-up', '--bot', '403') + $c.third) `
        -RedirectStandardOutput "$d\third.txt" -RedirectStandardError "$d\third.err" -NoNewWindow -PassThru; Start-Sleep -Seconds 3 }
    # ($c['keys'], not $c.keys: on a hashtable without that entry .keys is its Keys, the list of its entries' names: the window
    # was sent "minimize want" and never joined, w2 w4p w4v w5, 2026-11-29)
    $env:SPIKEOUT_MENU_KEYS = if ($c['keys']) { $c['keys'] } else { $join }
    $env:SPIKEOUT_TEST_BOT = '402'
    $env:SPIKEOUT_NET_DEBUG = '1'
    $saved = @{}
    if ($c.env) { foreach ($k in $c.env.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k); Set-Item "Env:$k" $c.env[$k] } }
    $w = Start-Process "$d\spikeout.exe" -ArgumentList (@($roms, '--frames', "$Frames") + $(if ($c.opts) { $c.opts } else { @() })) -WorkingDirectory $d `
        -RedirectStandardOutput "$d\window.txt" -RedirectStandardError "$d\window.err" -PassThru
    $null = $w.Handle # (kept: without it ExitCode is empty once it has ended)
    Remove-Item Env:SPIKEOUT_MENU_KEYS, Env:SPIKEOUT_TEST_BOT, Env:SPIKEOUT_NET_DEBUG -ErrorAction SilentlyContinue
    if ($c.env) { foreach ($k in $c.env.Keys) { if ($null -eq $saved[$k]) { Remove-Item "Env:$k" -ErrorAction SilentlyContinue } else { Set-Item "Env:$k" $saved[$k] } } }
    $start = Get-Date
    if ($c.minimize) {
        Start-Sleep -Seconds $c.minimize
        $null = [W.U]::ShowWindow($w.MainWindowHandle, 6) # (SW_MINIMIZE)
        Start-Sleep -Seconds 10
        $null = [W.U]::ShowWindow($w.MainWindowHandle, 9) # (SW_RESTORE)
    }
    if ($c.close) { Start-Sleep -Seconds $c.close; $null = $w.CloseMainWindow() }
    if ($c.kill) { Start-Sleep -Seconds $c.kill; Stop-Process -Id $w.Id -Force -ErrorAction SilentlyContinue }
    $limit = $start.AddSeconds($Frames / $fps + 120)
    foreach ($p in @($hostp, $w, $third) | Where-Object { $_ }) {
        $left = [Math]::Max(1, ($limit - (Get-Date)).TotalMilliseconds)
        if (-not $p.WaitForExit([int]$left)) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
    }
    Remove-Item Env:GAMERUN_FLUSH -ErrorAction SilentlyContinue
    # The checks
    $why = @()
    $h = Get-Content "$d\host.txt" -ErrorAction SilentlyContinue
    $wl = Get-Content "$d\window.txt" -ErrorAction SilentlyContinue
    $hd = $h | Select-String 'Network: (\d+) hash checks differed' | Select-Object -Last 1
    # (w4p: the poked frame's own difference wanted, its one hash check; any other, or one at another frame, a failure)
    $poked = if ($case -eq 'w4p') { 1 } else { 0 }
    if (-not $hd) { $why += 'host: never finished' } elseif ([int]$hd.Matches[0].Groups[1].Value -ne $poked) { $why += "host: $($hd.Line.Trim())" }
    if ($poked -and ($h | Select-String 'differs from seat' | Where-Object { $_.Line -notmatch 'at frame 2400\b' })) { $why += 'host: a board differed past the poke' }
    $hw = $h | Select-String 'the longest a frame waited for inputs: (\d+) ms' | Select-Object -Last 1
    # (a crash: the drop's wait, ~3 s; w4v's vanish too: the window plays a LAN room without rollback (the owner's choice,
    # LAN rollback deferred), so every machine stands until the drop: docs/netplay.md, a vanish in a no-rollback game)
    $hold = if ($case -in 'w6k', 'w4v') { 3600 } else { 1000 }
    if ($hw -and [int]$hw.Matches[0].Groups[1].Value -gt $hold) { $why += "host: waited $($hw.Matches[0].Groups[1].Value) ms for inputs" }
    # (a crash as it closed, after "closed normally" in its log: seen only by its exit code, 2026-12-21)
    if ($case -ne 'w6k' -and $w.ExitCode -ne 0) { $why += "window: ended with $($w.ExitCode)" }
    if (-not $c.ends) {
        if (-not ($wl | Select-String 'network game, seat' -Quiet)) { $why += 'window: never played' }
        if ($wl | Select-String 'differs from seat' | Where-Object { -not $poked -or $_.Line -notmatch 'at frame 2400\b' }) { $why += 'window: out of step (a board differed)' }
        if ($case -ne 'w5' -and ($wl | Select-String 'stepping aside after frame' -Quiet)) { $why += 'window: stepped aside (not wanted here)' }
        $covers = @($wl | Select-String '^cover: (.*)$' | ForEach-Object { $_.Matches[0].Groups[1].Value })
        if ($covers.Count -and $covers[-1] -ne '(none)') { $why += "window: a cover left on at the end ($($covers[-1]))" }
    }
    foreach ($p in $c.want) { if (-not ($wl | Select-String $p -Quiet)) { $why += "window: no '$p'" } }
    # (what must never happen, on every machine, the window too: tools/faults.hpp)
    $why += @(& "$PSScriptRoot/faults-check.ps1" -Files (Get-ChildItem "$d\*.txt" | ForEach-Object FullName))
    foreach ($p in $c.hostwants) { if (-not ($h | Select-String $p -Quiet)) { $why += "host: no '$p'" } }
    if ($why) { "$case : FAILED"; $why | ForEach-Object { "    $_" }; $failed += $case } else { "$case : passed" }
}
if ($failed) { "FAILED: $($failed -join ', ')"; exit 1 }
'all passed'
exit 0 # (not the last process's exit code: a caller reading $LASTEXITCODE saw 1 after a pass, 2026-12-07)
