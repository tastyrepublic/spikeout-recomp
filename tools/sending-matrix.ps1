# The sending matrix (docs/sending.md, "How to test it"): netbench through every line condition, each judged by what
# players feel (buttons no more than a frame late at the 99th percentile, two at most; transfers at 70% of the line
# or more). Prints each case's lines and a table at the end; exit code 1 if any failed.
#
#   tools/sending-matrix.ps1 [-Exe build\netbench.exe] [-Seconds 15] [-Only name,name] [-Out FILE]
param(
    [string]$Exe = "$PSScriptRoot\..\build\netbench.exe",
    [double]$Seconds = 15,
    [string[]]$Only = @(),
    [string]$Out = ''
)

# name, then netbench's arguments (seat 2 the one with the weak line unless said). Two allowances (docs/sending.md):
# - mobile: a jittery line's late datagrams hold the next in order, which looks like a queue of ours: its transfers go
#   slower (backups up to 1.4 times their ideal) so that the buttons stay on time;
# - rate-drop: a line falling to a quarter is seen a round trip later at the soonest, its queue growing three times as
#   fast as it drains meanwhile: up to about 0.3 s once (before the pace in step with the line: 0.65 s and 0.58 s at the 99th);
# - three: its backups wait behind the 5.4 MB state, both bulk and in order (the game holds its next backup meanwhile and
#   sends the changes together): up to twice their ideal.
$cases = [ordered]@{
    'clean'        = @('--line', 'all:out=20')
    'slow-board'   = @('--line', 'all:out=20', '--line', '2:up=1000', '--board', '2:5400@4')
    'slow-backups' = @('--line', 'all:out=20', '--line', '2:up=1000', '--backups', '2:200')
    'far-backups'  = @('--line', 'all:out=75', '--line', '2:up=1000', '--backups', '2:200')
    'fast-board'   = @('--line', 'all:out=20', '--line', '2:up=8000', '--board', '2:5400@4')
    'mobile'       = @('--backup-slack', '1.4', '--line', 'all:out=40', '--line', '2:up=500,jitter=10', '--backups', '2:100')
    'rate-drop'    = @('--late', '200,300', '--line', 'all:out=30', '--line', '2:upsteps=2000@0;500@6', '--backups', '2:200')
    'cross'        = @('--line', 'all:out=30', '--line', '2:up=2000,cross=1000', '--backups', '2:200')
    # (the way 70 ms longer from one moment to the next, few buttons going: taken for a full line, the pace at its least for 10 s,
    # a window's room stood 6-8 s for a cabinet's state, 2026-12-13. SPIKEOUT_PACE_JUMP_OLD=1: as before)
    'delay-jump'   = @('--late', '90,110', '--line', 'all:out=40', '--line', '2:outsteps=40@0;110@5', '--board', '2:4400@8')
    'greedy'       = @('--line', 'all:out=30', '--line', '2:up=2000,greedy=50', '--backups', '2:200')
    'burst-loss'   = @('--line', 'all:out=40', '--line', '2:up=2000,burst=0.3@3', '--backups', '2:200')
    'wifi-bunch'   = @('--line', 'all:out=20', '--line', '2:up=2000,bunch=12', '--backups', '2:200')
    'shallow'      = @('--line', 'all:out=20', '--line', '2:up=1000,upqueue=40', '--backups', '2:200')
    'three'        = @('--backup-slack', '2', '--seconds', '25', '--seats', '3', '--line', 'all:out=20', '--line', '2:up=1000', '--backups', '2:200', '--board', '2:5400@5')
    'four'         = @('--seats', '4', '--line', 'all:out=30,up=2000', '--backups', 'all:100')
    'slow-down'    = @('--line', 'all:out=20', '--line', '1:up=4000', '--line', '2:down=800', '--board', '1:5400@4')
    # (the game's bad-line cases (net-cases g35, g36), missed here at first: a jittery Wi-Fi with a 200 ms hold every 5 s, and a
    # far mobile hotspot, each on a fast line: the pace took their delays for a queue and sent a 1.6 MB state at 55 KB/s, the
    # room stood 30 s, 2026-12-05. Their 30-40 ms of jitter, in order, reads as a queue three times the threshold: neither pace
    # meets the plain limits there (the old: boards 1.4-2.2 s, backups 3-4 times; the new: 1.8-4.6 s, 3-7 times, buttons
    # half as late), so these two only check that nothing stands still)
    'wifi-burst'   = @('--backup-slack', '10', '--board-slack', '8', '--line', 'all:out=20', '--line', '2:up=8000,jitter=30,spike=200@5,loss=2', '--backups', '2:100', '--board', '2:1600@4')
    # (a way gone dead in a game, the room going on through another seat (issue 52: 2-7 MB/s sent at it for minutes): both
    # ways, one way, its acknowledgements alone lost, and big datagrams alone lost. What's sent must fall (the rest is the
    # buttons, sent again and again), and the transfers be back within a second of the way; and cuts too short to be one)
    'dead-pair'    = @('--only-sent', '--seconds', '20', '--seats', '3', '--line', 'all:out=20', '--line', '2:cut=3@6-14', '--line', '3:cut=2@6-14', '--backups', '2:200', '--sent-most', '600@8-13', '--back', '2@14:1000')
    'dead-out'     = @('--only-sent', '--seconds', '20', '--seats', '3', '--line', 'all:out=20', '--line', '2:cut=3@6-14', '--backups', '2:200', '--sent-most', '600@8-13', '--back', '2@14:1000')
    'dead-acks'    = @('--only-sent', '--seconds', '20', '--seats', '3', '--line', 'all:out=20', '--line', '3:cut=2@6-14', '--backups', '2:200', '--sent-most', '600@8-13', '--back', '2@14:1000')
    'dead-big'     = @('--only-sent', '--seconds', '14', '--line', 'all:out=20', '--line', '2:mtu=700@6', '--backups', '2:200', '--sent-most', '300@8-13')
    'cut-short'    = @('--only-sent', '--seconds', '14', '--line', 'all:out=20', '--line', '2:cut=1@5-5.4;1@9-9.9', '--backups', '2:200', '--back', '2@5.4:500', '--back', '2@9.9:500')
    'far-mobile'   = @('--backup-slack', '10', '--board-slack', '8', '--line', 'all:out=20', '--line', '2:out=60,in=60,up=4000,jitter=40,loss=1', '--backups', '2:200', '--board', '2:1600@4')
}

$failed = @()
$table = @()
$text = @()
foreach ($name in $cases.Keys) {
    if ($Only.Count -and $Only -notcontains $name) { continue }
    $args = @('--seconds', $Seconds, '--quiet', '--name', $name) + $cases[$name]
    $lines = & $Exe @args 2>&1 | ForEach-Object { "$_" }
    $code = $LASTEXITCODE
    $lines | ForEach-Object { Write-Host $_ }
    $text += $lines
    # (the worst button lateness, and the transfers)
    $worst = 0.0; $p99 = 0.0
    foreach ($l in $lines) {
        if ($l -match 'p99 ([\d.]+) max ([\d.]+)') { $p99 = [math]::Max($p99, [double]$matches[1]); $worst = [math]::Max($worst, [double]$matches[2]) }
    }
    $bulk = ($lines | Where-Object { $_ -match "backups:|board of" } | ForEach-Object { ($_ -replace '^\s+', '') -replace '\s+FAIL$', '' }) -join '; '
    $table += [pscustomobject]@{ case = $name; result = $(if ($code -eq 0) { 'pass' } else { 'FAIL' }); p99 = $p99; max = $worst; transfers = $bulk }
    if ($code -ne 0) { $failed += $name }
}
$table | Format-Table -AutoSize -Wrap | Out-String -Width 220 | Write-Host
if ($Out) { ($text + ($table | Format-Table -AutoSize -Wrap | Out-String -Width 220)) | Set-Content -Encoding utf8 $Out }
if ($failed.Count) { Write-Host "failed: $($failed -join ', ')"; exit 1 }
Write-Host 'all passed'
exit 0 # (not the last process's exit code: a caller reading $LASTEXITCODE saw 1 after a pass, 2026-12-07)
