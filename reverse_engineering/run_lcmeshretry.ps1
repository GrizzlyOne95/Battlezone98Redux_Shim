<#
.SYNOPSIS
Live A/B for the failed-mesh retry limiter ([Fixes] FailedMeshRetryLimit).

.DESCRIPTION
Deploys this worktree's plugins\openshim.dll and openshim\patches.json (backed
up and hash-restored), puts the lcbench_meshretry fixture over the lcbench
world, and copies the map pack's observer.* files (observer.mesh names a
material that does not exist) from the Steam Workshop folder into
addon\lcbench for the run only: they are removed (or the previous copies put
back) afterwards and are never committed. Launches lcbench.bzn windowed and
waits for the fixture's DONE line. -Arm Off sets
OPENSHIM_DISABLE_MESH_RETRY_LIMIT=1. Both arms set
OPENSHIM_STOCK_LOG_UNTHROTTLED=1, so the stock log repeat limiter does not
hide the "could not load" lines being counted.

Prints the fixture's frame count, how many "could not load observer.mesh"
lines reached BZLogger.txt, how many Ogre log lines name observer.mesh, and
the [MESHRETRY] lines from openshim.log.

.EXAMPLE
pwsh -File reverse_engineering/run_lcmeshretry.ps1 -Arm On
#>
param(
    [ValidateSet('On', 'Off')][string]$Arm = 'On',
    [string]$GameRoot = "C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux",
    [string]$WorkshopMod = "C:\Program Files (x86)\Steam\steamapps\workshop\content\301650\3781900699",
    [int]$RunSeconds = 240
)
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$out = Join-Path $env:TEMP ("bzr-lcmeshretry-{0}-{1}" -f $Arm, (Get-Date -Format 'yyyyMMdd_HHmmss'))
New-Item -ItemType Directory -Force -Path $out | Out-Null

$gameExe = Join-Path $GameRoot 'battlezone98redux.exe'
$missionRoot = Join-Path $GameRoot 'addon\lcbench'
$worldSource = Join-Path $repoRoot 'reverse_engineering\test_missions\live_combat_scaling'
$fixture = Join-Path $repoRoot 'reverse_engineering\test_missions\lcbench_meshretry\meshretry.lua'
$files = @(
    @{ Src = (Join-Path $repoRoot 'bin\Release\plugins\openshim.dll'); Dst = (Join-Path $GameRoot 'plugins\openshim.dll') },
    @{ Src = (Join-Path $repoRoot 'scripts\patches.json'); Dst = (Join-Path $GameRoot 'openshim\patches.json') }
)
foreach ($p in @($gameExe, $worldSource, $fixture, $WorkshopMod) + ($files | ForEach-Object { $_.Src })) { if (-not (Test-Path -LiteralPath $p)) { throw "missing: $p" } }
# observer.odf names no geometry, weapons or ordnance, so its mesh, material
# and skeleton (plus the .des/.vdf beside them) are all it needs.
$observerFiles = @(Get-ChildItem -LiteralPath $WorkshopMod -File -Filter 'observer.*')
foreach ($need in 'observer.odf', 'observer.mesh', 'observer.material') {
    if (-not ($observerFiles | Where-Object Name -eq $need)) { throw "missing in Workshop mod: $need" }
}

$env:BZR_FORCE_WINDOWED = '1'
$env:OPENSHIM_STOCK_LOG_UNTHROTTLED = '1'
if ($Arm -eq 'Off') { $env:OPENSHIM_DISABLE_MESH_RETRY_LIMIT = '1' } else { Remove-Item Env:OPENSHIM_DISABLE_MESH_RETRY_LIMIT -ErrorAction SilentlyContinue }
. (Join-Path $repoRoot 'reverse_engineering\BZRHarness.ps1')

$bak = Join-Path $out 'bak'; New-Item -ItemType Directory -Force -Path $bak | Out-Null
$lock = Join-Path $GameRoot 'bzr_livetest.lock'
$lockTaken = $false; $deployed = @(); $missionNames = @(); $createdMissionRoot = $false; $gamePid = 0
$bzLogger = Join-Path $GameRoot 'logs\BZLogger.txt'
try {
    if (Get-Process battlezone98redux -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($GameRoot, [StringComparison]::OrdinalIgnoreCase) }) { throw 'a game from this install is already running' }
    try { $fs = [IO.File]::Open($lock, 'CreateNew', 'Write', 'None') } catch { throw "live-test lock held: $(Get-Content -LiteralPath $lock -Raw -ErrorAction SilentlyContinue)" }
    $lockTaken = $true
    try { $b = [Text.Encoding]::UTF8.GetBytes("task: failed-mesh retry limiter A/B arm $Arm (lcbench meshretry) | started: $(Get-Date -Format s) | session: failed mesh retry limit (run_lcmeshretry pid=$PID)"); $fs.Write($b, 0, $b.Length) } finally { $fs.Dispose() }

    foreach ($f in $files) {
        $name = Split-Path $f.Dst -Leaf
        $f.Bak = Join-Path $bak ($name + '.orig')
        $f.Had = Test-Path -LiteralPath $f.Dst
        if ($f.Had) { Copy-Item -LiteralPath $f.Dst -Destination $f.Bak -Force; $f.Hash = (Get-FileHash -LiteralPath $f.Dst).Hash }
        Copy-Item -LiteralPath $f.Src -Destination $f.Dst -Force
        $deployed += $f
    }
    Write-Host "[meshretry] deployed $(($deployed | ForEach-Object { Split-Path $_.Dst -Leaf }) -join ', ') from $repoRoot"

    if (-not (Test-Path -LiteralPath $missionRoot)) { New-Item -ItemType Directory -Force -Path $missionRoot | Out-Null; $createdMissionRoot = $true }
    $items = @(Get-ChildItem -LiteralPath $worldSource -File | ForEach-Object { @{ Src = $_.FullName; Name = $_.Name } }) +
        @(@{ Src = $fixture; Name = 'lcbench.lua' }) +
        @($observerFiles | ForEach-Object { @{ Src = $_.FullName; Name = $_.Name } })
    foreach ($i in $items) {
        $live = Join-Path $missionRoot $i.Name
        if ((Test-Path -LiteralPath $live) -and -not (Test-Path -LiteralPath (Join-Path $bak $i.Name))) { Copy-Item -LiteralPath $live -Destination (Join-Path $bak $i.Name) -Force }
        Copy-Item -LiteralPath $i.Src -Destination $live -Force
        $missionNames += $i.Name
    }
    Write-Host "[meshretry] copied $(($observerFiles | ForEach-Object Name) -join ', ') into $missionRoot (removed after the run)"
    # The flood needs the engine's mesh preload to fail first (it leaves a
    # placeholder material that every later build throws on). The preload only
    # covers classes loaded with the mission, so the deployed copy of the map
    # makes the player craft an "observer", as when an MP player runs out of
    # lives. A Lua BuildObject at Start() runs after the preload and is too late.
    $bznLive = Join-Path $missionRoot 'lcbench.bzn'
    $bznText = [IO.File]::ReadAllText($bznLive)
    $bznNew = [regex]::Replace($bznText, '(PrjID \[1\] =\r?\n)player(\r?\n)', '${1}observer${2}', 1)
    if ($bznNew -eq $bznText) { throw 'could not make the lcbench.bzn player an observer' }
    [IO.File]::WriteAllText($bznLive, $bznNew)

    $t0 = Get-Date
    $p = Start-BZRGameProcess -FilePath $gameExe -ArgumentList 'lcbench.bzn' -WorkingDirectory $GameRoot -PassThru
    $gamePid = $p.Id
    Write-Host "[meshretry] arm=$Arm launched pid $gamePid"
    $deadline = $t0.AddSeconds($RunSeconds)
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Seconds 2
        if (-not (Get-Process -Id $gamePid -ErrorAction SilentlyContinue)) { Write-Warning '[meshretry] game exited early'; break }
        if ((Test-Path -LiteralPath $bzLogger) -and (Get-Item -LiteralPath $bzLogger).LastWriteTime -gt $t0 -and
            (Select-String -LiteralPath $bzLogger -Pattern '\[LCMESH\] DONE' -Quiet)) { Write-Host '[meshretry] fixture finished'; break }
    }
    if (Get-Process -Id $gamePid -ErrorAction SilentlyContinue) { try { Stop-BZRGame -Id $gamePid } catch { Write-Warning "Stop-BZRGame: $_" } }
}
finally {
    foreach ($log in 'BZLogger.txt', 'openshim.log', 'BZOgreLogfile.log') { $s = Join-Path $GameRoot "logs\$log"; if (Test-Path -LiteralPath $s) { try { Copy-Item -LiteralPath $s -Destination (Join-Path $out $log) -Force } catch { } } }
    foreach ($n in $missionNames) {
        $live = Join-Path $missionRoot $n; $saved = Join-Path $bak $n
        try { if (Test-Path -LiteralPath $saved) { Copy-Item -LiteralPath $saved -Destination $live -Force } elseif (Test-Path -LiteralPath $live) { Remove-Item -LiteralPath $live -Force } } catch { Write-Warning "restore $n : $_" }
    }
    if ($createdMissionRoot -and (Test-Path -LiteralPath $missionRoot) -and -not (Get-ChildItem -LiteralPath $missionRoot -Force)) { Remove-Item -LiteralPath $missionRoot -Force }
    foreach ($f in $deployed) {
        try {
            if ($f.Had) { Copy-Item -LiteralPath $f.Bak -Destination $f.Dst -Force; $ok = (Get-FileHash -LiteralPath $f.Dst).Hash -eq $f.Hash; Write-Host "[meshretry] restored $(Split-Path $f.Dst -Leaf) hashOk=$ok" }
            else { Remove-Item -LiteralPath $f.Dst -Force; Write-Host "[meshretry] removed $(Split-Path $f.Dst -Leaf) (was absent)" }
        } catch { Write-Warning "restore $($f.Dst): $_" }
    }
    if ($lockTaken) { Remove-Item -LiteralPath $lock -Force -ErrorAction SilentlyContinue }
    Remove-Item Env:OPENSHIM_STOCK_LOG_UNTHROTTLED, Env:OPENSHIM_DISABLE_MESH_RETRY_LIMIT -ErrorAction SilentlyContinue
}

$log = Join-Path $out 'BZLogger.txt'; $shim = Join-Path $out 'openshim.log'; $ogre = Join-Path $out 'BZOgreLogfile.log'
if (-not (Test-Path -LiteralPath $log)) { Write-Warning 'no BZLogger.txt copied'; return }
# Lua print writes the text and its newline as two calls, so count occurrences
# in the raw text rather than whole lines.
$raw = [IO.File]::ReadAllText($log)
$couldNot = ([regex]::Matches($raw, 'could not load observer\.mesh')).Count
$frames = ([regex]::Matches($raw, '\[LCMESH\] FRAMES \d+ in [\d.]+ s') | Select-Object -Last 1).Value
$builtLine = ([regex]::Matches($raw, '\[LCMESH\] built observer:[^\r\n]*') | Select-Object -First 1).Value
$ogreHits = if (Test-Path -LiteralPath $ogre) { ([regex]::Matches([IO.File]::ReadAllText($ogre), 'observer\.mesh')).Count } else { -1 }
$shimLines = if (Test-Path -LiteralPath $shim) { @(Select-String -LiteralPath $shim -Pattern '\[MESHRETRY\][^\r\n]*' | ForEach-Object { $_.Matches.Value }) } else { @('(no openshim.log)') }
Write-Host "[meshretry] RESULT arm=$Arm frames='$frames' couldNotLoad=$couldNot ogreObserverLines=$ogreHits built='$builtLine' meshretryShimLines=$($shimLines.Count)"
$shimLines | Select-Object -First 6 | ForEach-Object { Write-Host "  shim: $_" }
Write-Host "[meshretry] artifacts in $out"
