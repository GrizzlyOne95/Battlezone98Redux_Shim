<#
.SYNOPSIS
Live A/B for the stock-log repeat limiter ([Fixes] StockLogThrottle).

.DESCRIPTION
Deploys this worktree's plugins\openshim.dll and openshim\patches.json (backed
up and hash-restored), puts the lcbench_logspam fixture over the lcbench world,
launches lcbench.bzn windowed and waits for the fixture's DONE line. -Arm Off
sets OPENSHIM_STOCK_LOG_UNTHROTTLED=1. Prints the fixture's frame count and how
many identical, distinct and summary lines reached BZLogger.txt.

.EXAMPLE
pwsh -File reverse_engineering/run_lclogspam.ps1 -Arm On
#>
param(
    [ValidateSet('On', 'Off')][string]$Arm = 'On',
    [string]$GameRoot = "C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux",
    [int]$RunSeconds = 240
)
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$out = Join-Path $env:TEMP ("bzr-lclogspam-{0}-{1}" -f $Arm, (Get-Date -Format 'yyyyMMdd_HHmmss'))
New-Item -ItemType Directory -Force -Path $out | Out-Null

$gameExe = Join-Path $GameRoot 'battlezone98redux.exe'
$missionRoot = Join-Path $GameRoot 'addon\lcbench'
$worldSource = Join-Path $repoRoot 'reverse_engineering\test_missions\live_combat_scaling'
$fixture = Join-Path $repoRoot 'reverse_engineering\test_missions\lcbench_logspam\logspam.lua'
$files = @(
    @{ Src = (Join-Path $repoRoot 'bin\Release\plugins\openshim.dll'); Dst = (Join-Path $GameRoot 'plugins\openshim.dll') },
    @{ Src = (Join-Path $repoRoot 'scripts\patches.json'); Dst = (Join-Path $GameRoot 'openshim\patches.json') }
)
foreach ($p in @($gameExe, $worldSource, $fixture) + ($files | ForEach-Object { $_.Src })) { if (-not (Test-Path -LiteralPath $p)) { throw "missing: $p" } }

$env:BZR_FORCE_WINDOWED = '1'
if ($Arm -eq 'Off') { $env:OPENSHIM_STOCK_LOG_UNTHROTTLED = '1' } else { Remove-Item Env:OPENSHIM_STOCK_LOG_UNTHROTTLED -ErrorAction SilentlyContinue }
. (Join-Path $repoRoot 'reverse_engineering\BZRHarness.ps1')

$bak = Join-Path $out 'bak'; New-Item -ItemType Directory -Force -Path $bak | Out-Null
$lock = Join-Path $GameRoot 'bzr_livetest.lock'
$lockTaken = $false; $deployed = @(); $missionNames = @(); $createdMissionRoot = $false; $gamePid = 0
$bzLogger = Join-Path $GameRoot 'logs\BZLogger.txt'
try {
    if (Get-Process battlezone98redux -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($GameRoot, [StringComparison]::OrdinalIgnoreCase) }) { throw 'a game from this install is already running' }
    try { $fs = [IO.File]::Open($lock, 'CreateNew', 'Write', 'None') } catch { throw "live-test lock held: $(Get-Content -LiteralPath $lock -Raw -ErrorAction SilentlyContinue)" }
    $lockTaken = $true
    try { $b = [Text.Encoding]::UTF8.GetBytes("task: stock-log repeat limiter A/B arm $Arm (lcbench logspam) | started: $(Get-Date -Format s) | session: stock log repeat throttle (run_lclogspam pid=$PID)"); $fs.Write($b, 0, $b.Length) } finally { $fs.Dispose() }

    foreach ($f in $files) {
        $name = Split-Path $f.Dst -Leaf
        $f.Bak = Join-Path $bak ($name + '.orig')
        $f.Had = Test-Path -LiteralPath $f.Dst
        if ($f.Had) { Copy-Item -LiteralPath $f.Dst -Destination $f.Bak -Force; $f.Hash = (Get-FileHash -LiteralPath $f.Dst).Hash }
        Copy-Item -LiteralPath $f.Src -Destination $f.Dst -Force
        $deployed += $f
    }
    Write-Host "[logspam] deployed $(($deployed | ForEach-Object { Split-Path $_.Dst -Leaf }) -join ', ') from $repoRoot"

    if (-not (Test-Path -LiteralPath $missionRoot)) { New-Item -ItemType Directory -Force -Path $missionRoot | Out-Null; $createdMissionRoot = $true }
    $items = @(Get-ChildItem -LiteralPath $worldSource -File | ForEach-Object { @{ Src = $_.FullName; Name = $_.Name } }) + @(@{ Src = $fixture; Name = 'lcbench.lua' })
    foreach ($i in $items) {
        $live = Join-Path $missionRoot $i.Name
        if ((Test-Path -LiteralPath $live) -and -not (Test-Path -LiteralPath (Join-Path $bak $i.Name))) { Copy-Item -LiteralPath $live -Destination (Join-Path $bak $i.Name) -Force }
        Copy-Item -LiteralPath $i.Src -Destination $live -Force
        $missionNames += $i.Name
    }

    $t0 = Get-Date
    $p = Start-BZRGameProcess -FilePath $gameExe -ArgumentList 'lcbench.bzn' -WorkingDirectory $GameRoot -PassThru
    $gamePid = $p.Id
    Write-Host "[logspam] arm=$Arm launched pid $gamePid"
    $deadline = $t0.AddSeconds($RunSeconds)
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Seconds 2
        if (-not (Get-Process -Id $gamePid -ErrorAction SilentlyContinue)) { Write-Warning '[logspam] game exited early'; break }
        if ((Test-Path -LiteralPath $bzLogger) -and (Get-Item -LiteralPath $bzLogger).LastWriteTime -gt $t0 -and
            (Select-String -LiteralPath $bzLogger -Pattern '\[LOGSPAM\] DONE' -Quiet)) { Write-Host '[logspam] fixture finished'; break }
    }
    if (Get-Process -Id $gamePid -ErrorAction SilentlyContinue) { try { Stop-BZRGame -Id $gamePid } catch { Write-Warning "Stop-BZRGame: $_" } }
}
finally {
    foreach ($log in 'BZLogger.txt', 'openshim.log') { $s = Join-Path $GameRoot "logs\$log"; if (Test-Path -LiteralPath $s) { try { Copy-Item -LiteralPath $s -Destination (Join-Path $out $log) -Force } catch { } } }
    foreach ($n in $missionNames) {
        $live = Join-Path $missionRoot $n; $saved = Join-Path $bak $n
        try { if (Test-Path -LiteralPath $saved) { Copy-Item -LiteralPath $saved -Destination $live -Force } elseif (Test-Path -LiteralPath $live) { Remove-Item -LiteralPath $live -Force } } catch { Write-Warning "restore $n : $_" }
    }
    if ($createdMissionRoot -and (Test-Path -LiteralPath $missionRoot) -and -not (Get-ChildItem -LiteralPath $missionRoot -Force)) { Remove-Item -LiteralPath $missionRoot -Force }
    foreach ($f in $deployed) {
        try {
            if ($f.Had) { Copy-Item -LiteralPath $f.Bak -Destination $f.Dst -Force; $ok = (Get-FileHash -LiteralPath $f.Dst).Hash -eq $f.Hash; Write-Host "[logspam] restored $(Split-Path $f.Dst -Leaf) hashOk=$ok" }
            else { Remove-Item -LiteralPath $f.Dst -Force; Write-Host "[logspam] removed $(Split-Path $f.Dst -Leaf) (was absent)" }
        } catch { Write-Warning "restore $($f.Dst): $_" }
    }
    if ($lockTaken) { Remove-Item -LiteralPath $lock -Force -ErrorAction SilentlyContinue }
}

$log = Join-Path $out 'BZLogger.txt'; $shim = Join-Path $out 'openshim.log'
if (-not (Test-Path -LiteralPath $log)) { Write-Warning 'no BZLogger.txt copied'; return }
# Lua print writes the text and its newline as two calls, so count occurrences
# in the raw text rather than whole lines.
$raw = [IO.File]::ReadAllText($log)
$t = Get-Content -LiteralPath $log
$summ = @([regex]::Matches($raw, '\[LOGSPAM\] identical spam line x\d+ in the last \d+s[^\r\n]*') | ForEach-Object { $_.Value })
$ident = ([regex]::Matches($raw, '\[LOGSPAM\] identical spam line')).Count - $summ.Count
$ticks = ([regex]::Matches($raw, '\[LOGSPAM\] tick \d+')).Count
$frames = ([regex]::Matches($raw, '\[LOGSPAM\] FRAMES \d+ in [\d.]+ s') | Select-Object -Last 1).Value
$installed = if (Test-Path -LiteralPath $shim) { (Select-String -LiteralPath $shim -Pattern '\[STOCKLOG\][^\r\n]*' | ForEach-Object { $_.Matches.Value }) -join ' | ' } else { '(no openshim.log)' }
Write-Host "[logspam] RESULT arm=$Arm frames='$frames' identical=$ident summaries=$($summ.Count) ticks=$ticks loglines=$($t.Count)"
Write-Host "[logspam] shim: $installed"
$summ | Select-Object -First 3 | ForEach-Object { Write-Host "  $_" }
Write-Host "[logspam] artifacts in $out"
