# Team voice between two windows (docs/voice.md): each talks with a recording in place of its microphone
# (SPIKEOUT_TEST_VOICE_IN, push-to-talk held) and writes what it heard (SPIKEOUT_TEST_VOICE_OUT); no keystrokes.
#
#   tools/voice-window-test.ps1 -Voice VOICE.wav [-Only net,direct]
#
#   net     network play: one window hosts an internet room of two (SPIKEOUT_TEST_HOST), the other joins it by its
#           code (SPIKEOUT_TEST_JOIN) once the host has said it
#   direct  arcade link: a LAN room of two (SPIKEOUT_TEST_DIRECT host:2 and join)
#
# Each passes when both windows heard the other: speech for at least half as much of the time as the recording has
# it (voice_quality heard), both in the room, no faults. VOICE.wav: 16-bit mono 48 kHz, a few seconds of talking.
# The windows open on the screen and run at the arcade's speed: leave them alone. Outputs in build/voice-window
# (heard-host.wav, heard-join.wav: listen to them).
param([Parameter(Mandatory)][string]$Voice, [string[]]$Only)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
Set-Location $root
$Voice = (Resolve-Path $Voice).Path
$out = (New-Item -ItemType Directory -Force 'build/voice-window').FullName
$roms = if (Test-Path 'build/roms/spikeofe') { (Resolve-Path 'build/roms/spikeofe').Path } else { 'Z:\Emu\spikeout-recomp\build\roms\spikeofe' }
$window = (Resolve-Path 'build/spikeout.exe').Path
$quality = (Resolve-Path 'build/voice_quality.exe').Path
$frames = 2400
$failed = @()

function Start-Window($d, $name, $envs) {
    New-Item -ItemType Directory -Force $d | Out-Null
    Remove-Item "$d\*" -Recurse -Force -ErrorAction SilentlyContinue
    Copy-Item $window "$d\spikeout.exe" # (portable: its settings and log beside it)
    Set-Content "$d\portable.txt" ''
    "player_name = $name`nshow_fps = 1`ncheck_updates = 0`nsend_reports = 0" | Set-Content "$d\settings.ini"
    foreach ($k in $envs.Keys) { Set-Item "Env:$k" $envs[$k] }
    $p = Start-Process "$d\spikeout.exe" -ArgumentList @($roms, '--frames', "$frames") -WorkingDirectory $d `
        -RedirectStandardOutput "$d\out.txt" -RedirectStandardError "$d\err.txt" -PassThru
    foreach ($k in $envs.Keys) { Remove-Item "Env:$k" }
    $null = $p.Handle # (kept: without it ExitCode is empty once it has ended)
    return $p
}

foreach ($case in 'net', 'direct') {
    if ($Only -and $Only -notcontains $case) { continue }
    $hd = "$out\$case-host"; $jd = "$out\$case-join"
    $voiceEnv = @{ SPIKEOUT_TEST_VOICE_IN = $Voice }
    if ($case -eq 'net') {
        $h = Start-Window $hd 'HOST' ($voiceEnv + @{ SPIKEOUT_TEST_HOST = '2'; SPIKEOUT_TEST_VOICE_OUT = "$out\$case-heard-host.wav" })
        $code = $null
        for ($t = 0; $t -lt 90 -and -not $code; $t++) { # (its room's code, from its log)
            Start-Sleep -Seconds 1
            $m = Select-String -Path "$hd\out.txt" -Pattern 'test room ([A-Z0-9]+)' -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($m) { $code = $m.Matches[0].Groups[1].Value }
        }
        if (-not $code) { $h.Kill(); $failed += "$case (no room code)"; continue }
        $j = Start-Window $jd 'JOIN' ($voiceEnv + @{ SPIKEOUT_TEST_JOIN = $code; SPIKEOUT_TEST_VOICE_OUT = "$out\$case-heard-join.wav" })
    } else {
        $h = Start-Window $hd 'HOST' ($voiceEnv + @{ SPIKEOUT_TEST_DIRECT = 'host:2'; SPIKEOUT_TEST_VOICE_OUT = "$out\$case-heard-host.wav" })
        Start-Sleep -Seconds 3
        $j = Start-Window $jd 'JOIN' ($voiceEnv + @{ SPIKEOUT_TEST_DIRECT = 'join'; SPIKEOUT_TEST_VOICE_OUT = "$out\$case-heard-join.wav" })
    }
    $ended = $h.WaitForExit(300000) -and $j.WaitForExit(300000)
    if (-not $ended) {
        foreach ($p in $h, $j) { if (-not $p.HasExited) { $p.Kill() } }
        $failed += "$case (didn't end)"; continue
    }
    $why = @()
    # (a crash as it closed, after "closed normally" in its log: seen only by its exit code, 2026-12-21)
    foreach ($p in $h, $j) { if ($p.ExitCode -ne 0) { $why += "a window ended with $($p.ExitCode)" } }
    $why += @(& "$PSScriptRoot/faults-check.ps1" -Files (Get-ChildItem "$hd\*.txt", "$jd\*.txt" | ForEach-Object FullName))
    foreach ($side in 'host', 'join') {
        $wav = "$out\$case-heard-$side.wav"
        if (-not (Test-Path $wav)) { $why += "$side wrote nothing heard"; continue }
        $line = & $quality heard $Voice $wav
        "$case ${side}: $line"
        if ($line -match 'ratio ([\d.]+)') { if ([double]$Matches[1] -lt 0.5) { $why += "$side heard too little ($($Matches[1]))" } }
        else { $why += "$side heard nothing" }
    }
    if ($why) { $failed += "$case ($($why -join '; '))"; "$case FAILED: $($why -join '; ')" } else { "$case passed" }
}
if ($failed) { "FAILED: $($failed -join ', ')"; exit 1 }
'all passed'
