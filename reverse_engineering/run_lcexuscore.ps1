<#
.SYNOPSIS
Live A/B for EXU AiTargetScore and ObjectiveObjects() (ExtraUtilities #231, #232).

.DESCRIPTION
Deploys this worktree's OpenShim, the exu.dll given with -Exu and the
lcbench_exuscore fixture over the lcbench world (all backed up and
hash-restored) and launches lcbench.bzn windowed. -StockIterator turns off
OpenShim's own ObjectiveObjects() repair, so EXU's list copy is used.

.EXAMPLE
pwsh -File reverse_engineering/run_lcexuscore.ps1 -Exu C:\path\Release\exu.dll -Arm New
#>
param(
    [Parameter(Mandatory)][string]$Exu,
    [string]$Arm = 'New',
    [switch]$StockIterator,
    [string]$GameRoot = "C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux",
    [int]$RunSeconds = 90
)
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$out = Join-Path $env:TEMP ("bzr-lcexuscore-{0}-{1}" -f $Arm, (Get-Date -Format 'yyyyMMdd_HHmmss'))
New-Item -ItemType Directory -Force -Path $out | Out-Null

$gameExe = Join-Path $GameRoot 'battlezone98redux.exe'
$missionRoot = Join-Path $GameRoot 'addon\lcbench'
$worldSource = Join-Path $repoRoot 'reverse_engineering\test_missions\live_combat_scaling'
$fixturePath = Join-Path $repoRoot 'reverse_engineering\test_missions\lcbench_exuscore\exuscore.lua'
$files = @(
    @{ Src = (Join-Path $repoRoot 'bin\Release\plugins\openshim.dll'); Dst = (Join-Path $GameRoot 'plugins\openshim.dll') },
    @{ Src = (Join-Path $repoRoot 'scripts\patches.json'); Dst = (Join-Path $GameRoot 'openshim\patches.json') }
)
foreach ($p in @($gameExe, $worldSource, $fixturePath, $Exu) + ($files | ForEach-Object { $_.Src })) { if (-not (Test-Path -LiteralPath $p)) { throw "missing: $p" } }

$env:BZR_FORCE_WINDOWED = '1'
$switches = @('OPENSHIM_DISABLE_OBJECTIVE_OBJECTS_FIX')
foreach ($s in $switches) { [Environment]::SetEnvironmentVariable($s, $(if ($StockIterator) { '1' } else { $null })) }

$bak = Join-Path $out 'bak'; New-Item -ItemType Directory -Force -Path $bak | Out-Null
$lock = Join-Path $GameRoot 'bzr_livetest.lock'
$lockTaken = $false; $deployed = @(); $missionNames = @(); $createdMissionRoot = $false; $gamePid = 0
$bzLogger = Join-Path $GameRoot 'logs\BZLogger.txt'
try {
    if (Get-Process battlezone98redux -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($GameRoot, [StringComparison]::OrdinalIgnoreCase) }) { throw 'a game from this install is already running' }
    try { $fs = [IO.File]::Open($lock, 'CreateNew', 'Write', 'None') } catch { throw "live-test lock held: $(Get-Content -LiteralPath $lock -Raw -ErrorAction SilentlyContinue)" }
    $lockTaken = $true
    try { $b = [Text.Encoding]::UTF8.GetBytes("task: EXU AiTargetScore and ObjectiveObjects A/B, arm $Arm | started: $(Get-Date -Format s) | session: audit priority fixes (run_lcexuscore pid=$PID)"); $fs.Write($b, 0, $b.Length) } finally { $fs.Dispose() }

    # After the lock: loading the harness touches the shared ogre.cfg.
    . (Join-Path $repoRoot 'reverse_engineering\BZRHarness.ps1')

    foreach ($f in $files) {
        $name = Split-Path $f.Dst -Leaf
        $f.Bak = Join-Path $bak ($name + '.orig')
        $f.Had = Test-Path -LiteralPath $f.Dst
        if ($f.Had) { Copy-Item -LiteralPath $f.Dst -Destination $f.Bak -Force; $f.Hash = (Get-FileHash -LiteralPath $f.Dst).Hash }
        Copy-Item -LiteralPath $f.Src -Destination $f.Dst -Force
        $deployed += $f
    }
    Write-Host "[exuscore] deployed $(($deployed | ForEach-Object { Split-Path $_.Dst -Leaf }) -join ', ') from $repoRoot"

    if (-not (Test-Path -LiteralPath $missionRoot)) { New-Item -ItemType Directory -Force -Path $missionRoot | Out-Null; $createdMissionRoot = $true }
    $items = @(Get-ChildItem -LiteralPath $worldSource -File | ForEach-Object { @{ Src = $_.FullName; Name = $_.Name } }) + @(@{ Src = $fixturePath; Name = 'lcbench.lua' }, @{ Src = (Resolve-Path -LiteralPath $Exu).Path; Name = 'exu.dll' })
    foreach ($i in $items) {
        $live = Join-Path $missionRoot $i.Name
        if ((Test-Path -LiteralPath $live) -and -not (Test-Path -LiteralPath (Join-Path $bak $i.Name))) { Copy-Item -LiteralPath $live -Destination (Join-Path $bak $i.Name) -Force }
        Copy-Item -LiteralPath $i.Src -Destination $live -Force
        $missionNames += $i.Name
    }

    $lua = [IO.File]::ReadAllText($fixturePath)

    foreach ($case in @('run')) {
        $dll = $files[0]
        if ((Get-FileHash -LiteralPath $dll.Src).Hash -ne (Get-FileHash -LiteralPath $dll.Dst).Hash) { throw 'plugins\openshim.dll is not this worktree''s build' }
        $t0 = Get-Date
        $p = Start-BZRGameProcess -FilePath $gameExe -ArgumentList 'lcbench.bzn' -WorkingDirectory $GameRoot -PassThru
        $gamePid = $p.Id
        $state = 'TIMEOUT'
        $deadline = $t0.AddSeconds($RunSeconds)
        while ((Get-Date) -lt $deadline) {
            Start-Sleep -Seconds 1
            if (-not (Get-Process -Id $gamePid -ErrorAction SilentlyContinue)) { $state = 'GAME DIED'; break }
            if ((Test-Path -LiteralPath $bzLogger) -and (Get-Item -LiteralPath $bzLogger).LastWriteTime -gt $t0 -and
                (Select-String -LiteralPath $bzLogger -Pattern '\[XSCORE\] DONE' -Quiet)) { $state = 'DONE'; break }
        }
        if (Get-Process -Id $gamePid -ErrorAction SilentlyContinue) {
            try { Stop-BZRGame -Id $gamePid } catch { Write-Warning "Stop-BZRGame: $_" }
            if (Get-Process -Id $gamePid -ErrorAction SilentlyContinue) { Stop-BZRGame -Id $gamePid -Force }
        }
        $tag = ($case -replace '[^\w]', '_'); if ($tag.Length -gt 40) { $tag = $tag.Substring(0, 40) }
        foreach ($log in 'BZLogger.txt', 'openshim.log') { $s = Join-Path $GameRoot "logs\$log"; if ((Test-Path -LiteralPath $s) -and (Get-Item -LiteralPath $s).LastWriteTime -gt $t0) { Copy-Item -LiteralPath $s -Destination (Join-Path $out "$tag-$log") -Force } }
        Write-Host "[exuscore] RESULT arm=$Arm case=$case state=$state"
        $saved = Join-Path $out "$tag-BZLogger.txt"
        if (Test-Path -LiteralPath $saved) { [regex]::Matches([IO.File]::ReadAllText($saved), '\[XSCORE\][^\r\n]*') | ForEach-Object { Write-Host "  $($_.Value)" } }
        $saved = Join-Path $out "$tag-openshim.log"
        if (Test-Path -LiteralPath $saved) { Select-String -LiteralPath $saved -Pattern 'OBJOBJS|EXCEPTION|crash|fault' | Select-Object -First 12 | ForEach-Object { Write-Host "  shim: $($_.Line.Substring(0, [Math]::Min(190, $_.Line.Length)))" } }
    }
}
finally {
    # Stop-BZRGame can return while the game is still shutting down, and the
    # DLL stays locked until it exits (and briefly after), so wait first.
    if ($gamePid -and (Get-Process -Id $gamePid -ErrorAction SilentlyContinue)) {
        try { Wait-Process -Id $gamePid -Timeout 30 -ErrorAction Stop }
        catch { Write-Warning "game $gamePid still running after 30 s; forcing it"; Stop-BZRGame -Id $gamePid -Force }
    }
    foreach ($log in 'BZLogger.txt', 'openshim.log') { $s = Join-Path $GameRoot "logs\$log"; if (Test-Path -LiteralPath $s) { try { Copy-Item -LiteralPath $s -Destination (Join-Path $out $log) -Force } catch { } } }
    foreach ($n in $missionNames) {
        $live = Join-Path $missionRoot $n; $saved = Join-Path $bak $n
        try { if (Test-Path -LiteralPath $saved) { Copy-Item -LiteralPath $saved -Destination $live -Force } elseif (Test-Path -LiteralPath $live) { Remove-Item -LiteralPath $live -Force } } catch { Write-Warning "restore $n : $_" }
    }
    if ($createdMissionRoot -and (Test-Path -LiteralPath $missionRoot) -and -not (Get-ChildItem -LiteralPath $missionRoot -Force)) { Remove-Item -LiteralPath $missionRoot -Force }
    foreach ($f in $deployed) {
        try {
            if ($f.Had) {
                for ($try = 1; ; $try++) {
                    try { Copy-Item -LiteralPath $f.Bak -Destination $f.Dst -Force -ErrorAction Stop; break }
                    catch { if ($try -ge 20) { throw }; Start-Sleep -Milliseconds 500 }
                }
                $ok = (Get-FileHash -LiteralPath $f.Dst).Hash -eq $f.Hash; Write-Host "[exuscore] restored $(Split-Path $f.Dst -Leaf) hashOk=$ok" }
            else { Remove-Item -LiteralPath $f.Dst -Force; Write-Host "[exuscore] removed $(Split-Path $f.Dst -Leaf) (was absent)" }
        } catch { Write-Warning "restore $($f.Dst): $_" }
    }
    if ($lockTaken) { Remove-Item -LiteralPath $lock -Force -ErrorAction SilentlyContinue }
}

Write-Host "[exuscore] artifacts in $out"
