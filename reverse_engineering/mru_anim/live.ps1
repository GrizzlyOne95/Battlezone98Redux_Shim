# MRU deploy-animation live test (background, windowed). Deploys this worktree's openshim.dll and
# patches.json, sets [SinglePlayer] MruGameplay=1, plays castst.lua on the lcbench map from the CR mod
# folder, cycles deploy/pack every -CycleSeconds, captures frames, then hash-restores everything.
# The BZN embeds terrain lcbench and msn_filename lcbench.bzn, so map files and the Lua keep that stem.
# -ModFiles: branch asset files (e.g. a CR worktree's models, materials, textures) copied flat into the
# mod folder for the run; a file already there is backed up and hash-restored, a new one is removed.
param([int]$CycleSeconds = 8, [int]$RunSeconds = 150, [string]$Frames = '1500,1800,2100,2400,2700,3000,3300,3600,3900,4200,4500,4800,5100,5400', [string[]]$ModFiles = @())
$ErrorActionPreference = 'Stop'
$wt = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$GameRoot = 'C:/Program Files (x86)/GOG Galaxy/Games/Battlezone 98 Redux'
$ModDir = "$GameRoot/mods/3686673790"
$stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
$Out = "$GameRoot/openshim_test_results/mru_anim_cycle_$stamp"
New-Item -ItemType Directory -Force $Out | Out-Null
$driver = "$Out/driver.txt"
function Log([string]$m) { try { "$(Get-Date -Format HH:mm:ss.fff) $m" | Add-Content $driver } catch { } }
function Hash([string]$p) { if (Test-Path $p) { (Get-FileHash $p -Algorithm SHA256).Hash.Substring(0, 12) } else { 'absent' } }

$env:BZR_FORCE_WINDOWED = '1'
$env:OPENSHIM_NO_EXPLAIN_MP_NOT_READY = '1'
$env:OPENSHIM_TEST_MRU_DEPLOY_CYCLE_S = "$CycleSeconds"
$env:OPENSHIM_FRAME_CAPTURE = $Frames
$lockPath = "$GameRoot/bzr_livetest.lock"
$deadline = [DateTime]::UtcNow.AddMinutes(20)
while ((Test-Path $lockPath) -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Seconds 10 }
if (Test-Path $lockPath) { Log "lock still held: $(Get-Content $lockPath -Raw)"; throw 'lock held' }
"mru-anim live.ps1 $(Get-Date -Format s) pid $PID" | Set-Content $lockPath
$ogrePath = "$GameRoot/ogre.cfg"; $ogreBak = "$GameRoot/ogre.cfg.bzrharness-backup"
$ogreBakPre = Test-Path $ogreBak

$backup = @{
    "$GameRoot/plugins/openshim.dll"      = "$wt/bin/Release/plugins/openshim.dll"
    "$GameRoot/openshim/patches.json"     = "$wt/scripts/patches.json"
    "$GameRoot/openshim/openshim.ini"     = $null
    "$GameRoot/openshim_community.key"    = $null
    "$GameRoot/ogre.cfg"                  = $null
}
$overlay = @{}
foreach ($f in $ModFiles) {
    $src = (Resolve-Path $f).Path; $dst = "$ModDir/$(Split-Path $src -Leaf)"
    if (Test-Path $dst) { $backup[$dst] = $src } else { $overlay[$dst] = $src }
}
$saved = @{}
$added = @()
$proc = $null
$mutex = $null
$ok = $true
try {
    Log "lock taken; harness backup pre-existed=$ogreBakPre"
    # The harness rewrites ogre.cfg when dot-sourced: snapshot everything first.
    foreach ($k in $backup.Keys) { $saved[$k] = [IO.File]::ReadAllBytes($k); Log "backup $k $(Hash $k)" }
    . "$wt/reverse_engineering/BZRHarness.ps1"
    foreach ($k in $backup.Keys) { if ($backup[$k]) { Copy-Item $backup[$k] $k -Force } }
    Log "deployed dll match=$((Hash "$GameRoot/plugins/openshim.dll") -eq (Hash "$wt/bin/Release/plugins/openshim.dll")) patches match=$((Hash "$GameRoot/openshim/patches.json") -eq (Hash "$wt/scripts/patches.json"))"

    $ini = "$GameRoot/openshim/openshim.ini"
    $text = [IO.File]::ReadAllText($ini)
    # Set MruGameplay only inside [SinglePlayer]: drop any copy there, then add one under the header.
    $sp = [regex]::Match($text, '(?ms)^\[SinglePlayer\][^\r\n]*\r?\n(.*?)(?=^\[|\z)')
    if ($sp.Success) {
        $body = [regex]::Replace($sp.Groups[1].Value, '(?m)^\s*MruGameplay\s*=.*(\r?\n|$)', '')
        $text = $text.Substring(0, $sp.Groups[1].Index) + "MruGameplay = 1`r`n" + $body + $text.Substring($sp.Index + $sp.Length)
    } else { $text += "`r`n[SinglePlayer]`r`nMruGameplay = 1`r`n" }
    [IO.File]::WriteAllText($ini, $text, [Text.UTF8Encoding]::new($false))

    # The BZN names its terrain lcbench, so map files keep that stem.
    foreach ($ext in 'bzn', 'ini') {
        $dst = "$ModDir/castst.$ext"; if (Test-Path $dst) { throw "$dst already exists" }
        Copy-Item "$GameRoot/addon/lcbench/lcbench.$ext" $dst; $added += $dst
    }
    foreach ($ext in 'hg2', 'lgt', 'mat', 'trn') {
        $dst = "$ModDir/lcbench.$ext"; if (Test-Path $dst) { throw "$dst already exists" }
        Copy-Item "$GameRoot/addon/lcbench/lcbench.$ext" $dst; $added += $dst
    }
    foreach ($f in 'earthgood.dds', 'earthgood.material') {
        $dst = "$ModDir/$f"; if (-not (Test-Path $dst)) { Copy-Item "$GameRoot/addon/lcbench/$f" $dst; $added += $dst }
    }
    $dst = "$ModDir/lcbench.lua"
    if (Test-Path $dst) { throw "$dst already exists" }
    Copy-Item "$wt/reverse_engineering/mru_anim/castst.lua" $dst; $added += $dst
    foreach ($k in $overlay.Keys) { Copy-Item $overlay[$k] $k; $added += $k }
    Log "mission files added: $($added.Count); mod files overlaid: $($ModFiles.Count)"

    $mutex = Enter-BZRLaunchLock -TimeoutSeconds 600
    if (-not ((Get-Content $lockPath -Raw) -match "mru-anim live.ps1 .* pid $PID\b")) { throw 'lock changed hands' }
    Assert-BZRSafeToLaunch
    $proc = Start-BZRGameProcess -FilePath "$GameRoot/battlezone98redux.exe" -ArgumentList 'castst.bzn' -WorkingDirectory $GameRoot -PassThru
    Log "launched pid $($proc.Id)"
    $end = [DateTime]::UtcNow.AddSeconds($RunSeconds)
    while ([DateTime]::UtcNow -lt $end) { $proc.Refresh(); if ($proc.HasExited) { Log 'game exited early'; break }; Start-Sleep -Seconds 2 }
} catch {
    $ok = $false; Log "ERROR $($_.Exception.Message)"
} finally {
    # Never -Force (the harness forbids it in scripts): a game that ignores WM_CLOSE is left running.
    if ($proc -and -not $proc.HasExited) { try { Stop-BZRGame -Id $proc.Id -TimeoutSeconds 30 } catch { Log "stop failed: $($_.Exception.Message)" } }
    Log 'stopped game'
    if ($mutex) { try { Exit-BZRLaunchLock -Mutex $mutex } catch { Log "mutex release failed: $($_.Exception.Message)" } }
    foreach ($f in 'openshim.log', 'openshim_crash.log', 'BZLogger.txt') { try { Copy-Item "$GameRoot/logs/$f" $Out -ErrorAction Stop } catch { } }
    try { New-Item -ItemType Directory -Force "$Out/png" | Out-Null; Get-ChildItem "$GameRoot/logs" -Filter 'openshim_frame_*.png' | Move-Item -Destination "$Out/png" -Force } catch { Log "png move failed" }
    foreach ($a in $added) { try { Remove-Item $a -Force; Log "removed $a" } catch { Log "remove failed $a" } }
    $restoreOk = $true
    foreach ($k in $saved.Keys) {
        try { [IO.File]::WriteAllBytes($k, $saved[$k]) } catch { }
        $m = ((Get-FileHash -InputStream ([IO.MemoryStream]::new($saved[$k])) -Algorithm SHA256).Hash.Substring(0, 12)) -eq (Hash $k)
        if (-not $m) { $restoreOk = $false }
        Log "restore $k match=$m"
    }
    if (-not $ogreBakPre -and (Test-Path $ogreBak)) { try { Remove-Item $ogreBak -Force; Log 'removed own harness ogre backup' } catch { } }
    if ($restoreOk) { try { Remove-Item $lockPath -Force; Log 'lock removed' } catch { } } else { Log 'RESTORE MISMATCH - lock kept' }
    Log "restoreOk=$restoreOk ok=$ok out=$Out"
}
