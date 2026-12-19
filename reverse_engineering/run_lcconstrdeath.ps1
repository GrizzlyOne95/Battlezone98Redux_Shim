<#
.SYNOPSIS
Live A/B for #1594: AI constructor death cleanup team-record pointer.

.DESCRIPTION
Deploys the selected arm's plugins\openshim.dll and openshim\patches.json
(backed up and hash-restored), puts the lcbench_constrdeath fixture over the
lcbench world, launches lcbench.bzn windowed, and waits for the fixture's
DONE line: an AI team-2 constructor ordered to build is destroyed mid-build
with Damage(). Prints every [AICONSTRUCT] trace line from openshim.log --
the snapshot reason and teamPtr are the evidence. -Arm Control deploys
-SourceRoot (an origin/main build) instead of this worktree's build.

.EXAMPLE
pwsh -File reverse_engineering/run_lcconstrdeath.ps1 -Arm Fix
pwsh -File reverse_engineering/run_lcconstrdeath.ps1 -Arm Control -SourceRoot C:\path\to\main-build-worktree
#>
param(
    [ValidateSet('Fix', 'Control')][string]$Arm = 'Fix',
    [string]$SourceRoot = '',
    [string]$GameRoot = "C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux",
    [int]$RunSeconds = 240,
    [switch]$AiPlan
)
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
if (-not $SourceRoot) { $SourceRoot = $repoRoot }
$out = Join-Path $env:TEMP ("bzr-lcconstrdeath-{0}-{1}" -f $Arm, (Get-Date -Format 'yyyyMMdd_HHmmss'))
New-Item -ItemType Directory -Force -Path $out | Out-Null

$gameExe = Join-Path $GameRoot 'battlezone98redux.exe'
$missionRoot = Join-Path $GameRoot 'addon\lcbench'
$worldSource = Join-Path $repoRoot 'reverse_engineering\test_missions\live_combat_scaling'
$fixtureDir = Join-Path $repoRoot 'reverse_engineering\test_missions\lcbench_constrdeath'
$fixture = Join-Path $fixtureDir $(if ($AiPlan) { 'constrdeath_ai.lua' } else { 'constrdeath.lua' })
$donePattern = if ($AiPlan) { '\[CONSTRDEATHAI\] DONE' } else { '\[CONSTRDEATH\] DONE' }
$files = @(
    @{ Src = (Join-Path $SourceRoot 'bin\Release\plugins\openshim.dll'); Dst = (Join-Path $GameRoot 'plugins\openshim.dll') },
    @{ Src = (Join-Path $SourceRoot 'scripts\patches.json'); Dst = (Join-Path $GameRoot 'openshim\patches.json') }
)
foreach ($p in @($gameExe, $worldSource, $fixture) + ($files | ForEach-Object { $_.Src })) { if (-not (Test-Path -LiteralPath $p)) { throw "missing: $p" } }

$bak = Join-Path $out 'bak'; New-Item -ItemType Directory -Force -Path $bak | Out-Null
$lock = Join-Path $GameRoot 'bzr_livetest.lock'
$lockTaken = $false; $deployed = @(); $missionNames = @(); $createdMissionRoot = $false; $gamePid = 0
$bzLogger = Join-Path $GameRoot 'logs\BZLogger.txt'
$shimLog = Join-Path $GameRoot 'logs\openshim.log'
try {
    if (Get-Process battlezone98redux -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($GameRoot, [StringComparison]::OrdinalIgnoreCase) }) { throw 'a game from this install is already running' }
    try { $fs = [IO.File]::Open($lock, 'CreateNew', 'Write', 'None') } catch { throw "live-test lock held: $(Get-Content -LiteralPath $lock -Raw -ErrorAction SilentlyContinue)" }
    $lockTaken = $true
    try { $b = [Text.Encoding]::UTF8.GetBytes("task: #1594 constructor death cleanup A/B arm $Arm (lcbench_constrdeath) | started: $(Get-Date -Format s) | session: 1594 constructor fix pid=$PID"); $fs.Write($b, 0, $b.Length) } finally { $fs.Dispose() }

    $env:BZR_FORCE_WINDOWED = '1'
    . (Join-Path $repoRoot 'reverse_engineering\BZRHarness.ps1')
    Assert-BZRSafeToLaunch

    # Back up Save\ (user data; a mission run overwrites auto.sav).
    $saveDir = Join-Path $GameRoot 'Save'
    $saveBak = Join-Path $bak 'Save'
    $saveNames = @()
    if (Test-Path -LiteralPath $saveDir) {
        New-Item -ItemType Directory -Force -Path $saveBak | Out-Null
        foreach ($s in (Get-ChildItem -LiteralPath $saveDir -File)) {
            Copy-Item -LiteralPath $s.FullName -Destination (Join-Path $saveBak $s.Name) -Force
            $saveNames += $s.Name
        }
    }

    foreach ($f in $files) {
        $name = Split-Path $f.Dst -Leaf
        $f.Bak = Join-Path $bak ($name + '.orig')
        $f.Had = Test-Path -LiteralPath $f.Dst
        if ($f.Had) { Copy-Item -LiteralPath $f.Dst -Destination $f.Bak -Force; $f.Hash = (Get-FileHash -LiteralPath $f.Dst).Hash }
        Copy-Item -LiteralPath $f.Src -Destination $f.Dst -Force
        $deployed += $f
    }
    $dllHash = (Get-FileHash -LiteralPath $files[0].Dst).Hash
    $srcHash = (Get-FileHash -LiteralPath $files[0].Src).Hash
    if ($dllHash -ne $srcHash) { throw "deploy hash mismatch" }
    Write-Host "[constrdeath] arm=$Arm deployed dll sha256=$dllHash from $SourceRoot"

    if (-not (Test-Path -LiteralPath $missionRoot)) { New-Item -ItemType Directory -Force -Path $missionRoot | Out-Null; $createdMissionRoot = $true }
    $items = @(Get-ChildItem -LiteralPath $worldSource -File | ForEach-Object { @{ Src = $_.FullName; Name = $_.Name } }) + @(@{ Src = $fixture; Name = 'lcbench.lua' })
    if ($AiPlan) { $items += @(@{ Src = (Join-Path $fixtureDir 'ccak.aip'); Name = 'ccak.aip' }) }
    foreach ($i in $items) {
        $live = Join-Path $missionRoot $i.Name
        if ((Test-Path -LiteralPath $live) -and -not (Test-Path -LiteralPath (Join-Path $bak $i.Name))) { Copy-Item -LiteralPath $live -Destination (Join-Path $bak $i.Name) -Force }
        Copy-Item -LiteralPath $i.Src -Destination $live -Force
        $missionNames += $i.Name
    }

    $t0 = Get-Date
    # Snapshot reasons/teamPtr only reach the log with the trace env on.
    $env:OPENSHIM_TRACE_CONSTRUCTOR_REMOTE_BUILD = '1'
    $p = Start-BZRGameProcess -FilePath $gameExe -ArgumentList 'lcbench.bzn' -WorkingDirectory $GameRoot -PassThru
    $gamePid = $p.Id
    Write-Host "[constrdeath] arm=$Arm launched pid $gamePid"
    $deadline = $t0.AddSeconds($RunSeconds)
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Seconds 2
        if (-not (Get-Process -Id $gamePid -ErrorAction SilentlyContinue)) { Write-Warning '[constrdeath] game exited early'; break }
        if ((Test-Path -LiteralPath $bzLogger) -and (Get-Item -LiteralPath $bzLogger).LastWriteTime -gt $t0 -and
            (Select-String -LiteralPath $bzLogger -Pattern $donePattern -Quiet)) { Write-Host '[constrdeath] fixture finished'; break }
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
            if ($f.Had) { Copy-Item -LiteralPath $f.Bak -Destination $f.Dst -Force; $ok = (Get-FileHash -LiteralPath $f.Dst).Hash -eq $f.Hash; Write-Host "[constrdeath] restored $(Split-Path $f.Dst -Leaf) hashOk=$ok" }
            else { Remove-Item -LiteralPath $f.Dst -Force; Write-Host "[constrdeath] removed $(Split-Path $f.Dst -Leaf) (was absent)" }
        } catch { Write-Warning "restore $($f.Dst): $_" }
    }
    try {
        $saveDir2 = Join-Path $GameRoot 'Save'
        $saveBak2 = Join-Path $bak 'Save'
        if ((Test-Path -LiteralPath $saveDir2) -and (Test-Path -LiteralPath $saveBak2)) {
            foreach ($s in (Get-ChildItem -LiteralPath $saveDir2 -File)) {
                $saved = Join-Path $saveBak2 $s.Name
                try {
                    if (Test-Path -LiteralPath $saved) { Copy-Item -LiteralPath $saved -Destination $s.FullName -Force }
                    else { Remove-Item -LiteralPath $s.FullName -Force }
                } catch { Write-Warning "restore save $($s.Name): $_" }
            }
            foreach ($s in (Get-ChildItem -LiteralPath $saveBak2 -File)) {
                try { Copy-Item -LiteralPath $s.FullName -Destination (Join-Path $saveDir2 $s.Name) -Force } catch { Write-Warning "restore save $($s.Name): $_" }
            }
            Write-Host "[constrdeath] Save restored from backup"
        }
    } catch { Write-Warning "save restore: $_" }
    try { $null = Restore-BZROgreConfig -GameRoot $GameRoot } catch { Write-Warning "ogre restore: $_" }
    if ($lockTaken) { try { Remove-Item -LiteralPath $lock -Force -ErrorAction SilentlyContinue } catch { } }
}

$log = Join-Path $out 'BZLogger.txt'; $shim = Join-Path $out 'openshim.log'
if (Test-Path -LiteralPath $log) {
    $fixtureLines = Select-String -LiteralPath $log -Pattern '\[CONSTRDEATH' | ForEach-Object { $_.Line.Trim() }
    Write-Host "[constrdeath] fixture lines:"
    $fixtureLines | Select-Object -Last 12 | ForEach-Object { Write-Host "  $_" }
} else { Write-Warning 'no BZLogger.txt copied' }
if (Test-Path -LiteralPath $shim) {
    $hits = Select-String -LiteralPath $shim -Pattern '\[AICONSTRUCT\]' | ForEach-Object { $_.Line.Trim() }
    Write-Host "[constrdeath] AICONSTRUCT lines ($($hits.Count)):"
    $hits | ForEach-Object { Write-Host "  $_" }
} else { Write-Warning 'no openshim.log copied' }
Write-Host "[constrdeath] RESULT arm=$Arm artifacts in $out"
