# The iPads' reports on their own, from what tools/fetch-reports.ps1 fetched: each device's speed played alone
# (tools/solo_report.hpp) and in network games, worst first, and its problem bundles copied to DIR\ipad\problems.
#   tools/ipad-reports.ps1 -Reports DIR [-System iPadOS] [-Since 2026-12-12]
# DIR: fetch-reports.ps1's -Out. -System: another one's instead (Windows, macOS, SteamOS, tvOS ...; '' for every one).
# Written too: DIR\ipad\alone.csv and network.csv (DIR\SYSTEM for another). Crashes the app's testers had are Apple's too:
# App Store Connect > TestFlight > Crashes and Feedback (no speed there).
param([Parameter(Mandatory)][string]$Reports, [string]$System = 'iPadOS', [string]$Since = '')
$ErrorActionPreference = 'Stop'
$models = @{
    'iPad6,11' = 'iPad 5 (A9)'; 'iPad6,12' = 'iPad 5 (A9)'; 'iPad7,5' = 'iPad 6 (A10)'; 'iPad7,6' = 'iPad 6 (A10)'
    'iPad7,11' = 'iPad 7 (A10)'; 'iPad7,12' = 'iPad 7 (A10)'; 'iPad11,6' = 'iPad 8 (A12)'; 'iPad11,7' = 'iPad 8 (A12)'
    'iPad12,1' = 'iPad 9 (A13)'; 'iPad12,2' = 'iPad 9 (A13)'; 'iPad13,18' = 'iPad 10 (A14)'; 'iPad13,19' = 'iPad 10 (A14)'
    'iPad15,7' = 'iPad A16'; 'iPad15,8' = 'iPad A16'
    'iPad11,1' = 'iPad mini 5 (A12)'; 'iPad11,2' = 'iPad mini 5 (A12)'; 'iPad14,1' = 'iPad mini 6 (A15)'; 'iPad14,2' = 'iPad mini 6 (A15)'
    'iPad16,1' = 'iPad mini 7 (A17 Pro)'; 'iPad16,2' = 'iPad mini 7 (A17 Pro)'
    'iPad11,3' = 'iPad Air 3 (A12)'; 'iPad11,4' = 'iPad Air 3 (A12)'; 'iPad13,1' = 'iPad Air 4 (A14)'; 'iPad13,2' = 'iPad Air 4 (A14)'
    'iPad13,16' = 'iPad Air 5 (M1)'; 'iPad13,17' = 'iPad Air 5 (M1)'
    'iPad14,8' = 'iPad Air 11 (M2)'; 'iPad14,9' = 'iPad Air 11 (M2)'; 'iPad14,10' = 'iPad Air 13 (M2)'; 'iPad14,11' = 'iPad Air 13 (M2)'
    'iPad15,3' = 'iPad Air 11 (M3)'; 'iPad15,4' = 'iPad Air 11 (M3)'; 'iPad15,5' = 'iPad Air 13 (M3)'; 'iPad15,6' = 'iPad Air 13 (M3)'
    'iPad6,7' = 'iPad Pro 12.9 1st (A9X)'; 'iPad6,8' = 'iPad Pro 12.9 1st (A9X)'; 'iPad6,3' = 'iPad Pro 9.7 (A9X)'; 'iPad6,4' = 'iPad Pro 9.7 (A9X)'
    'iPad7,1' = 'iPad Pro 12.9 2nd (A10X)'; 'iPad7,2' = 'iPad Pro 12.9 2nd (A10X)'; 'iPad7,3' = 'iPad Pro 10.5 (A10X)'; 'iPad7,4' = 'iPad Pro 10.5 (A10X)'
    'iPad14,3' = 'iPad Pro 11 4th (M2)'; 'iPad14,4' = 'iPad Pro 11 4th (M2)'; 'iPad14,5' = 'iPad Pro 12.9 6th (M2)'; 'iPad14,6' = 'iPad Pro 12.9 6th (M2)'
    'iPad16,3' = 'iPad Pro 11 (M4)'; 'iPad16,4' = 'iPad Pro 11 (M4)'; 'iPad16,5' = 'iPad Pro 13 (M4)'; 'iPad16,6' = 'iPad Pro 13 (M4)'
}
1..4 | ForEach-Object { $models["iPad8,$_"] = 'iPad Pro 11 1st (A12X)' }
5..8 | ForEach-Object { $models["iPad8,$_"] = 'iPad Pro 12.9 3rd (A12X)' }
9, 10 | ForEach-Object { $models["iPad8,$_"] = 'iPad Pro 11 2nd (A12Z)' }
11, 12 | ForEach-Object { $models["iPad8,$_"] = 'iPad Pro 12.9 4th (A12Z)' }
4..7 | ForEach-Object { $models["iPad13,$_"] = 'iPad Pro 11 3rd (M1)' }
8..11 | ForEach-Object { $models["iPad13,$_"] = 'iPad Pro 12.9 5th (M1)' }
function Get-Device($game) {
    if ($game.os -match '(iPad\d+,\d+)') { if ($models[$Matches[1]]) { return $models[$Matches[1]] } else { return $Matches[1] } }
    return ($game.cpu -replace '\((R|TM)\)', '' -replace '\s*\(\d+ threads.*', '').Trim()
}

$alone = @{}; $network = @()
if (Test-Path "$Reports\stats.jsonl") {
    # (a line a row, its system looked for in the text first: thousands of lines)
    foreach ($line in [IO.File]::ReadLines((Resolve-Path "$Reports\stats.jsonl").ProviderPath)) {
        if (-not $line.Contains('"os":"' + $System)) { continue }
        $r = $line | ConvertFrom-Json
        if ($Since -and $r.at -lt $Since) { continue }
        $g = $r.game
        if ($g.kind -eq 'solo') {
            # (sent more than once, longer each time: the longest of each run)
            $was = $alone[$g.session]
            if (-not $was -or $g.seconds -ge $was.game.seconds) { $alone[$g.session] = $r }
        } elseif ($g.frames -and $g.seconds -gt 0 -and -not $g.kind) {
            $network += [pscustomobject]@{ Device = Get-Device $g; OS = ($g.os -split ',')[0]; Version = $r.version; At = $r.at; Country = $r.country
                Minutes = [math]::Round($g.seconds / 60, 1); Seats = $g.seats; FPS = [math]::Round($g.frames / $g.seconds, 1); WorkMs = $g.work_ms
                OneBoard = $g.one_board; LongestGapMs = $g.smooth.longest_gap_ms; Problems = @($g.problems.PSObject.Properties | ForEach-Object { "$($_.Name) $($_.Value)" }) -join ', ' }
        }
    }
}
$solo = @(foreach ($r in $alone.Values) {
    $g = $r.game; $c = @($g.columns); $scale = $c.IndexOf('scale'); $pictures = $c.IndexOf('pictures')
    [pscustomobject]@{ Device = Get-Device $g; OS = ($g.os -split ',')[0]; Version = $r.version; At = $r.at; Country = $r.country
        Minutes = [math]::Round($g.seconds / 60, 1); Speed = $g.speed; SlowPart = if ($g.tens) { [math]::Round($g.slow_tens / $g.tens, 2) } else { 0 }
        WorkMs = $g.work_ms; WorstMs = $g.work_most_ms; Shown = $g.shown; Heat = $g.heat_most
        Smooth = if ($pictures -ge 0) { (@($g.rows | ForEach-Object { $_[$pictures] }) | Sort-Object -Unique) -join ' ' } else { '' }
        Scales = (@($g.rows | ForEach-Object { $_[$scale] }) | Sort-Object -Unique | ForEach-Object { "${_}x" }) -join ' ' }
})
$folder = Join-Path $Reports $(if ($System -eq 'iPadOS') { 'ipad' } elseif ($System) { $System -replace '[^\w.-]', '_' } else { 'every' })
New-Item -ItemType Directory -Force "$folder\problems" | Out-Null

"Played alone: $($solo.Count) runs (Speed 1 = the arcade's; SlowPart: the part of it under 95%; WorkMs of a frame's 17.4; Shown: the game's frames a second seen, of 57.5; Smooth: smooth motion's pictures a second, each minute's)"
if ($solo.Count) {
    $solo | Sort-Object Speed | Export-Csv "$folder\alone.csv" -NoTypeInformation -Encoding utf8
    $solo | Sort-Object Speed | Format-Table Device, Minutes, Speed, SlowPart, WorkMs, WorstMs, Shown, Smooth, Scales, Heat, Version, Country -AutoSize | Out-String -Width 220
}
"Network games: $($network.Count)"
if ($network.Count) {
    $network | Sort-Object FPS | Export-Csv "$folder\network.csv" -NoTypeInformation -Encoding utf8
    $network | Sort-Object FPS | Format-Table Device, Minutes, Seats, FPS, WorkMs, OneBoard, LongestGapMs, Version, Country, Problems -AutoSize | Out-String -Width 220
}

# The problem bundles: their system is said in problem.txt, inside the unlocked zip.
Add-Type -AssemblyName System.IO.Compression.FileSystem
$n = 0
foreach ($zip in @(Get-ChildItem "$Reports\problems\*.zip" -ErrorAction SilentlyContinue)) {
    if ($Since -and $zip.LastWriteTime -lt [datetime]$Since) { continue }
    try {
        $z = [IO.Compression.ZipFile]::OpenRead($zip.FullName)
        try {
            $e = $z.Entries | Where-Object { $_.FullName -eq 'problem.txt' } | Select-Object -First 1
            if (-not $e) { continue }
            $reader = New-Object IO.StreamReader($e.Open())
            $text = $reader.ReadToEnd(); $reader.Dispose()
        } finally { $z.Dispose() }
    } catch { "can't read $($zip.Name): $($_.Exception.Message)"; continue }
    if ($text -match "(?m)^system: $([regex]::Escape($System))") { Copy-Item $zip.FullName "$folder\problems"; $n++ }
}
"Problem bundles: $n (in $folder\problems)"
