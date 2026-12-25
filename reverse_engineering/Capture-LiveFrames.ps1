<# Capture-LiveFrames.ps1: one headless GOG run with OPENSHIM_FRAME_CAPTURE PNGs.
   Deploys -Dll (and with -RepoDir the repo's patches.json, osh_l15_*.png and osh_film_* UI files),
   optionally replaces the map's Lua with -Fixture, sets openshim.ini keys
   (-IniSet "Key=v;Section/Key=v"; bare keys go under [Display]) and env vars
   (-EnvSet "A=1;B=2"), runs -Map from -MapDir, then restores every file.
   Frames, BZLogger.txt and openshim.log land in $env:TEMP\bzr-hudplate\<Label>.
   Use -EnvSet "OPENSHIM_RUN_IN_BACKGROUND=1" so an unfocused window keeps simulating.
   Note: PowerShell names are case-insensitive; never reuse a parameter name
   ($Fixture, $Map...) for a local variable.
   Example: .\Capture-LiveFrames.ps1 -Dll bin\Release\plugins\openshim.dll -Label t1 -RepoDir . `
     -Map lcbench -MapDir addon\lcbench -Fixture my.lua -IniSet "LegacyHud=1" -Frames 2500 #>
param(
    [Parameter(Mandatory)][string]$Dll,
    [Parameter(Mandatory)][string]$Label,
    [string]$RendererDir = "",
    [string]$Frames = "1500,1530,1560,1590",
    [string]$StepMs = "100",
    [string]$OutDir = "",
    [string]$GameRoot = "C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux",
    [int]$TimeoutSec = 240,
    [int]$LockWaitMinutes = 45,
    [string]$RepoDir = "",
    [string]$IniSet = "",
    [string]$Map = "alyard",
    [string]$MapDir = "addon\Legacy Instant Action",
    [string]$Fixture = "",
    [string]$EnvSet = "",
    # "1600:220c;1800:27": once frame N is captured, press virtual key K (c = with Ctrl, s = with Shift).
    # "700:1422x32": click there in the game window instead.
    [string]$KeysAfter = "",
    # More game arguments, e.g. "/renderer:dx9".
    [string]$GameArgs = ""
)
$ErrorActionPreference = "Stop"
$here = $PSScriptRoot
if (-not $OutDir) { $OutDir = Join-Path $env:TEMP "bzr-hudplate" }
$runDir = Join-Path $OutDir $Label
New-Item -ItemType Directory -Force $runDir | Out-Null
$lock = Join-Path $GameRoot "bzr_livetest.lock"
$lockDeadline = (Get-Date).AddMinutes($LockWaitMinutes)
while (Test-Path $lock) {
    if ((Get-Date) -gt $lockDeadline) { throw "live-test lock held: $(Get-Content $lock -Raw)" }
    Start-Sleep -Seconds 5
}
Set-Content $lock ("task: Capture-LiveFrames run {0} | started: {1}" -f $Label, (Get-Date -Format o))

$exe = Join-Path $GameRoot "battlezone98redux.exe"
$gameDll = Join-Path $GameRoot "plugins\openshim.dll"
$lua = Join-Path $GameRoot "$MapDir\$Map.lua"
$rendererLive = Join-Path $GameRoot "openshim\renderer\enhanced"
$mapSource = "C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux\addon\Legacy Instant Action"
$logDir = Join-Path $GameRoot "logs"
$saveDir = Join-Path $GameRoot "Save"
$bak = Join-Path $runDir "backup"
New-Item -ItemType Directory -Force $bak | Out-Null
# Under the lock from here on: stage the map if this install lacks it.
$mapDir = Split-Path -Parent $lua
$createdMapDir = $false
# The game writes a lighting cache addon\<map>.lgt on load; drop a new one.
$lgtCache = Join-Path $GameRoot "addon\$Map.lgt"
$lgtExisted = Test-Path $lgtCache
$rendererBak = Join-Path $bak "renderer_enhanced"
try {
    if (-not (Test-Path (Join-Path $mapDir "$Map.bzn"))) {
        # The map needs the addon's own ODFs too, so stage the whole folder.
        if (Test-Path $mapDir) { throw "$mapDir exists without $Map.bzn; not staging over it" }
        $createdMapDir = $true
        robocopy $mapSource $mapDir /E /NFL /NDL /NJH /NJS /NP | Out-Null
        if ($LASTEXITCODE -ge 8) { throw "map staging failed ($LASTEXITCODE)" }
    }
    if ($RendererDir) {
        robocopy $rendererLive $rendererBak /MIR /NFL /NDL /NJH /NJS /NP | Out-Null
        if ($LASTEXITCODE -ge 8) { throw "renderer backup failed ($LASTEXITCODE)" }
    }
} catch {
    if ($createdMapDir) { Remove-Item -LiteralPath $mapDir -Recurse -Force -ErrorAction SilentlyContinue }
    Remove-Item $lock -Force -ErrorAction SilentlyContinue
    throw
}
$restore = @(
    [pscustomobject]@{ Live = $gameDll; Bak = Join-Path $bak "openshim.dll" },
    [pscustomobject]@{ Live = $lua; Bak = Join-Path $bak "$Map.lua" }
)
if (Test-Path $saveDir) {
    foreach ($s in Get-ChildItem $saveDir -File) {
        $restore += [pscustomobject]@{ Live = $s.FullName; Bak = Join-Path $bak ("save_" + $s.Name) }
    }
}
$osDir = Join-Path $GameRoot "openshim"
if ($RepoDir) {
    $restore += [pscustomobject]@{ Live = Join-Path $osDir "patches.json"; Bak = Join-Path $bak "patches.json" }
    $restore += [pscustomobject]@{ Live = Join-Path $osDir "openshim.ini"; Bak = Join-Path $bak "openshim.ini" }
}
foreach ($r in $restore) { Copy-Item -LiteralPath $r.Live -Destination $r.Bak -Force }
$stagedPngs = @()

$env:BZR_FORCE_WINDOWED = "1"
$env:OPENSHIM_FRAME_CAPTURE_STEP_MS = $StepMs
$env:OPENSHIM_FRAME_CAPTURE = $Frames
$env:OPENSHIM_FRAME_CAPTURE_SIZE = "1600x900"
. (Join-Path $here "BZRHarness.ps1")
. (Join-Path $here "BZRWindowInput.ps1")
$proc = $null
$start = Get-Date
try {
    # Each install has its own lock; other installs' games may run.
    Assert-BZRSafeToLaunch -AllowRunning
    Copy-Item -LiteralPath $Dll -Destination $gameDll -Force
    if ($Fixture) { Copy-Item -LiteralPath $Fixture -Destination $lua -Force }
    foreach ($kv in ($EnvSet -split ';' | Where-Object { $_ })) { $k, $v = $kv -split '=', 2; Set-Item "env:$k" $v }
    if ($RendererDir) {
        robocopy $RendererDir $rendererLive /E /NFL /NDL /NJH /NJS /NP | Out-Null
        if ($LASTEXITCODE -ge 8) { throw "renderer deploy failed ($LASTEXITCODE)" }
    }
    if ((Get-FileHash $gameDll).Hash -ne (Get-FileHash $Dll).Hash) { throw "DLL deploy mismatch" }
    if ($RepoDir) {
        Copy-Item (Join-Path $RepoDir "scripts\patches.json") (Join-Path $osDir "patches.json") -Force
        foreach ($png in Get-ChildItem (Join-Path $RepoDir "resources\ui\custom_widgets") |
            Where-Object { $_.Name -like "osh_l15_*.png" -or $_.Name -like "osh_film_*" }) {
            $dst = Join-Path $osDir "ui\$($png.Name)"
            if (-not (Test-Path $dst)) { $stagedPngs += $dst }
            Copy-Item $png.FullName $dst -Force
        }
    }
    if ($IniSet) {
        $iniPath = Join-Path $osDir "openshim.ini"
        $lines = [System.Collections.Generic.List[string]](Get-Content $iniPath)
        foreach ($kv in $IniSet -split ';') {
            $k, $v = $kv -split '=', 2
            $sec = "Display"; if ($k -match '/') { $sec, $k = $k -split '/', 2 }
            $idx = -1; for ($i = 0; $i -lt $lines.Count; $i++) { if ($lines[$i] -match "^\s*$k\s*=") { $idx = $i } }
            if ($idx -ge 0) { $lines[$idx] = "$k = $v" } else {
                $d = $lines.IndexOf("[$sec]"); $lines.Insert($d + 1, "$k = $v") }
        }
        Set-Content $iniPath $lines
    }
    $proc = Start-BZRGameProcess -FilePath $exe -ArgumentList ("$Map.bzn $GameArgs".Trim()) -WorkingDirectory $GameRoot -PassThru
    Write-Host "[capture] $Label launched PID=$($proc.Id) renderer=$(if ($RendererDir) { $RendererDir } else { "installed" }) root=$GameRoot"
    $want = ($Frames -split ',').Count
    $keys = [System.Collections.Generic.List[string]]@($KeysAfter -split ';' | Where-Object { $_ })
    $deadline = (Get-Date).AddSeconds($TimeoutSec)
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 500
        $proc.Refresh(); if ($proc.HasExited) { Write-Warning "game exited early"; break }
        $pngs = @(Get-ChildItem $logDir -Filter "openshim_frame_*.png" -ErrorAction SilentlyContinue |
            Where-Object { $_.LastWriteTime -gt $start })
        if ($keys.Count -and $keys[0] -match '^(\d+):(\d+)([cs]?)$') {
            $after = [int]$Matches[1]; $vk = [int]$Matches[2]; $withCtrl = $Matches[3] -eq 'c'; $withShift = $Matches[3] -eq 's'
            if ($pngs | Where-Object { $_.BaseName -match '(\d+)$' -and [int]$Matches[1] -ge $after }) {
                $keys.RemoveAt(0)
                Send-BZRMissionKey -ProcessId $proc.Id -VirtualKey $vk -HoldMs 500 -Ctrl:$withCtrl -Shift:$withShift
                Write-Host "[capture] key $vk ctrl=$withCtrl shift=$withShift sent after frame $after"
            }
        }
        if ($keys.Count -and $keys[0] -match '^(\d+):(\d+)x(\d+)$') {
            $after = [int]$Matches[1]; $x = [int]$Matches[2]; $y = [int]$Matches[3]
            if ($pngs | Where-Object { $_.BaseName -match '(\d+)$' -and [int]$Matches[1] -ge $after }) {
                $keys.RemoveAt(0)
                Send-BZRClientClick $proc.Id $x $y
                Write-Host "[capture] click $x,$y sent after frame $after"
            }
        }
        if ($pngs.Count -ge $want) { Start-Sleep -Seconds 3; break }
    }
}
finally {
    try { if ($proc -and -not $proc.HasExited) { Stop-BZRGame -Id $proc.Id } } catch { Write-Warning "Stop: $_" }
    Start-Sleep -Seconds 2
    foreach ($r in $restore) {
        try {
            Copy-Item -LiteralPath $r.Bak -Destination $r.Live -Force
            if ((Get-FileHash -LiteralPath $r.Bak).Hash -ne (Get-FileHash -LiteralPath $r.Live).Hash) { Write-Warning "restore mismatch: $($r.Live)" }
        } catch { Write-Warning "restore failed: $($r.Live): $_" }
    }
    foreach ($p in $stagedPngs) { Remove-Item -LiteralPath $p -Force -ErrorAction SilentlyContinue }
    try {
        if ($RendererDir) {
            robocopy $rendererBak $rendererLive /MIR /NFL /NDL /NJH /NJS /NP | Out-Null
            if ($LASTEXITCODE -ge 8) { Write-Warning "renderer restore failed ($LASTEXITCODE)" }
        }
        if ($createdMapDir) { Remove-Item -LiteralPath $mapDir -Recurse -Force }
        if (-not $lgtExisted -and (Test-Path $lgtCache)) { Remove-Item -LiteralPath $lgtCache -Force }
    } catch { Write-Warning "renderer/map restore: $_" }
    try {
        $ob = Join-Path $GameRoot 'ogre.cfg.bzrharness-backup'
        if (Test-Path $ob) { Copy-Item $ob (Join-Path $GameRoot 'ogre.cfg') -Force; Remove-Item $ob -Force }
        Get-ChildItem $logDir -Filter "openshim_frame_*.png" -ErrorAction SilentlyContinue |
            Where-Object { $_.LastWriteTime -gt $start } | Move-Item -Destination $runDir -Force
        foreach ($l in "BZLogger.txt", "openshim.log", "BZOgreLogfile.log") {
            $s = Join-Path $logDir $l; if (Test-Path $s) { Copy-Item $s (Join-Path $runDir $l) -Force } }
    } catch { Write-Warning "artifact copy: $_" }
    Remove-Item $lock -Force -ErrorAction SilentlyContinue
    Write-Host "[capture] artifacts: $runDir"
}
