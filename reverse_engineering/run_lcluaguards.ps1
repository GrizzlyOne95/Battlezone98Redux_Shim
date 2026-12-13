<#
.SYNOPSIS
Live check for the stock Lua argument guards ([Fixes] LuaApiGuards).

.DESCRIPTION
Deploys this worktree's plugins\openshim.dll and openshim\patches.json (backed
up and hash-restored), puts the lcbench_luaguards fixture over the lcbench world
with one path added, and launches lcbench.bzn windowed. -Arm On runs every case
in one launch. -Arm Off sets OPENSHIM_DISABLE_LUA_API_GUARDS=1 and launches once
per entry of -Cases, because a stock failure usually ends the game; an entry may
be a comma-separated list. -Fixture luaevents checks LuaDeleteObjectInfo and
ArmoryPowerupTargeting instead, with their own switches and all cases at once
(give it -RunSeconds 260). Prints each case's verdict, whether the game died and
the number of objectives left.

.EXAMPLE
pwsh -File reverse_engineering/run_lcluaguards.ps1 -Arm On
.EXAMPLE
pwsh -Command "& reverse_engineering/run_lcluaguards.ps1 -Arm Off -Cases isin_nil, odf_long"
#>
param(
    [ValidateSet('On', 'Off')][string]$Arm = 'On',
    [string[]]$Cases = @('all'),
    [string]$GameRoot = "C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux",
    [ValidateSet('luaguards', 'luaevents')][string]$Fixture = 'luaguards',
    [int]$RunSeconds = 120
)
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$out = Join-Path $env:TEMP ("bzr-lcluaguards-{0}-{1}" -f $Arm, (Get-Date -Format 'yyyyMMdd_HHmmss'))
New-Item -ItemType Directory -Force -Path $out | Out-Null

$gameExe = Join-Path $GameRoot 'battlezone98redux.exe'
$missionRoot = Join-Path $GameRoot 'addon\lcbench'
$worldSource = Join-Path $repoRoot 'reverse_engineering\test_missions\live_combat_scaling'
$fixturePath = Join-Path $repoRoot "reverse_engineering\test_missions\lcbench_luaguards\$Fixture.lua"
$plan = Join-Path $repoRoot 'reverse_engineering\test_missions\lcbench_roadmap\allc.aip'
$files = @(
    @{ Src = (Join-Path $repoRoot 'bin\Release\plugins\openshim.dll'); Dst = (Join-Path $GameRoot 'plugins\openshim.dll') },
    @{ Src = (Join-Path $repoRoot 'scripts\patches.json'); Dst = (Join-Path $GameRoot 'openshim\patches.json') }
)
foreach ($p in @($gameExe, $worldSource, $fixturePath, $plan) + ($files | ForEach-Object { $_.Src })) { if (-not (Test-Path -LiteralPath $p)) { throw "missing: $p" } }

$env:BZR_FORCE_WINDOWED = '1'
$switches = if ($Fixture -eq 'luaevents') { 'OPENSHIM_DISABLE_LUA_DELETE_OBJECT_INFO', 'OPENSHIM_DISABLE_ARMORY_POWERUP_TARGETING' } else { 'OPENSHIM_DISABLE_LUA_API_GUARDS' }
foreach ($s in $switches) { [Environment]::SetEnvironmentVariable($s, $(if ($Arm -eq 'Off') { '1' } else { $null })) }

$bak = Join-Path $out 'bak'; New-Item -ItemType Directory -Force -Path $bak | Out-Null
$lock = Join-Path $GameRoot 'bzr_livetest.lock'
$lockTaken = $false; $deployed = @(); $missionNames = @(); $createdMissionRoot = $false; $gamePid = 0
$bzLogger = Join-Path $GameRoot 'logs\BZLogger.txt'
try {
    if (Get-Process battlezone98redux -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($GameRoot, [StringComparison]::OrdinalIgnoreCase) }) { throw 'a game from this install is already running' }
    try { $fs = [IO.File]::Open($lock, 'CreateNew', 'Write', 'None') } catch { throw "live-test lock held: $(Get-Content -LiteralPath $lock -Raw -ErrorAction SilentlyContinue)" }
    $lockTaken = $true
    try { $b = [Text.Encoding]::UTF8.GetBytes("task: stock Lua argument guards, arm $Arm (lcbench luaguards) | started: $(Get-Date -Format s) | session: Lua API guards issue 1288 (run_lcluaguards pid=$PID)"); $fs.Write($b, 0, $b.Length) } finally { $fs.Dispose() }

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
    Write-Host "[luaguards] deployed $(($deployed | ForEach-Object { Split-Path $_.Dst -Leaf }) -join ', ') from $repoRoot"

    if (-not (Test-Path -LiteralPath $missionRoot)) { New-Item -ItemType Directory -Force -Path $missionRoot | Out-Null; $createdMissionRoot = $true }
    $items = @(Get-ChildItem -LiteralPath $worldSource -File | ForEach-Object { @{ Src = $_.FullName; Name = $_.Name } }) + @(@{ Src = $fixturePath; Name = 'lcbench.lua' }, @{ Src = $plan; Name = 'allc.aip' }, @{ Src = $plan; Name = 'luaguard_15.aip' }, @{ Src = $plan; Name = 'luaguard_long_plan.aip' })
    foreach ($i in $items) {
        $live = Join-Path $missionRoot $i.Name
        if ((Test-Path -LiteralPath $live) -and -not (Test-Path -LiteralPath (Join-Path $bak $i.Name))) { Copy-Item -LiteralPath $live -Destination (Join-Path $bak $i.Name) -Force }
        Copy-Item -LiteralPath $i.Src -Destination $live -Force
        $missionNames += $i.Name
    }

    # The stock fixture has no paths; null names only matter when there is one.
    $bzn = Join-Path $missionRoot 'lcbench.bzn'
    $path = "[AiPaths]`r`ncount [1] =`r`n1`r`n[AiPath]`r`nold_ptr = 00000029`r`nsize [1] =`r`n6`r`nlabel = path_1`r`npointCount [1] =`r`n4`r`npoints [4] =`r`n"
    foreach ($pt in @(2400, 2400), @(2700, 2400), @(2700, 2700), @(2400, 2700)) { $path += "  x [1] =`r`n$($pt[0])`r`n  z [1] =`r`n$($pt[1])`r`n" }
    $path += "pathType = 00000000`r`n"
    $world = [IO.File]::ReadAllText($bzn)
    $empty = "[AiPaths]`r`ncount [1] =`r`n0`r`n"
    if (-not $world.Contains($empty)) { throw 'lcbench.bzn no longer has an empty path list' }
    [IO.File]::WriteAllText($bzn, $world.Replace($empty, $path))
    $lua = [IO.File]::ReadAllText($fixturePath)

    if (-not ('LuaGuardMem' -as [type])) {
        Add-Type 'using System;using System.Runtime.InteropServices;public static class LuaGuardMem{[DllImport("kernel32.dll")]public static extern bool ReadProcessMemory(IntPtr h,IntPtr a,byte[] b,int n,out IntPtr r);}'
    }
    foreach ($case in $Cases) {
        [IO.File]::WriteAllText((Join-Path $missionRoot 'lcbench.lua'), "LUAGUARD_CASES = `"$case`"`r`n$lua")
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
                (Select-String -LiteralPath $bzLogger -Pattern '\[LUAG\] DONE' -Quiet)) { $state = 'DONE'; break }
        }
        $left = '?'
        if ($state -eq 'DONE') {
            $buf = New-Object byte[] 4; $n = [IntPtr]::Zero
            if ([LuaGuardMem]::ReadProcessMemory($p.Handle, [IntPtr]0x9B79A0, $buf, 4, [ref]$n)) { $left = [BitConverter]::ToInt32($buf, 0) }
        }
        if (Get-Process -Id $gamePid -ErrorAction SilentlyContinue) {
            try { Stop-BZRGame -Id $gamePid } catch { Write-Warning "Stop-BZRGame: $_" }
            if (Get-Process -Id $gamePid -ErrorAction SilentlyContinue) { Stop-BZRGame -Id $gamePid -Force }
        }
        $tag = ($case -replace '[^\w]', '_'); if ($tag.Length -gt 40) { $tag = $tag.Substring(0, 40) }
        foreach ($log in 'BZLogger.txt', 'openshim.log') { $s = Join-Path $GameRoot "logs\$log"; if ((Test-Path -LiteralPath $s) -and (Get-Item -LiteralPath $s).LastWriteTime -gt $t0) { Copy-Item -LiteralPath $s -Destination (Join-Path $out "$tag-$log") -Force } }
        Write-Host "[luaguards] RESULT arm=$Arm case=$case state=$state objectives=$left"
        $saved = Join-Path $out "$tag-BZLogger.txt"
        if (Test-Path -LiteralPath $saved) { [regex]::Matches([IO.File]::ReadAllText($saved), '(\[LUAG\] (START|END|player)|AudioMessage |Could not load)[^\r\n]*') | ForEach-Object { Write-Host "  $($_.Value)" } }
        $saved = Join-Path $out "$tag-openshim.log"
        if (Test-Path -LiteralPath $saved) { Select-String -LiteralPath $saved -Pattern 'LUAGUARD|PUPAI|EXCEPTION_ACCESS|crash.*0x|fault' | Select-Object -First 70 | ForEach-Object { Write-Host "  shim: $($_.Line.Substring(0, [Math]::Min(190, $_.Line.Length)))" } }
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
                $ok = (Get-FileHash -LiteralPath $f.Dst).Hash -eq $f.Hash; Write-Host "[luaguards] restored $(Split-Path $f.Dst -Leaf) hashOk=$ok" }
            else { Remove-Item -LiteralPath $f.Dst -Force; Write-Host "[luaguards] removed $(Split-Path $f.Dst -Leaf) (was absent)" }
        } catch { Write-Warning "restore $($f.Dst): $_" }
    }
    if ($lockTaken) { Remove-Item -LiteralPath $lock -Force -ErrorAction SilentlyContinue }
}

Write-Host "[luaguards] artifacts in $out"
