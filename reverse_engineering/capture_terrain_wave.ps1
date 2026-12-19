<# BZ 1.5 terrain waves ([NormalView] Wave=N): one GOG DX11 run of Legacy
   Instant Action alyard (wave=0, lava) with test_missions\terrain_wave\wave_cam.lua
   standing in for the map's Lua. The fixture holds a low camera across the
   south shore of the lava river, where the old per-tile wave split the terrain.
   Deploys -Dll over plugins\openshim.dll and, with -RendererDir, that whole
   renderer folder over openshim\renderer\enhanced (so a co-op instance with an
   older asset set runs the build's shaders); copies the Legacy Instant Action
   addon from the main GOG install when -GameRoot lacks it (removed afterwards); captures
   frames with OPENSHIM_FRAME_CAPTURE (one step every -StepMs of game time) and
   restores everything, ogre.cfg and Save\ by hash afterwards. Takes and
   releases <game>\bzr_livetest.lock.
   Usage: capture_terrain_wave.ps1 -Dll <openshim.dll> -Label fix [-RendererDir <repo>\resources\renderer\enhanced] [-GameRoot <install>] #>
param(
    [Parameter(Mandatory)][string]$Dll,
    [Parameter(Mandatory)][string]$Label,
    [string]$RendererDir = "",
    [string]$Frames = "1500,1530,1560,1590",
    [string]$StepMs = "100",
    [string]$OutDir = "",
    [string]$GameRoot = "C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux",
    [int]$TimeoutSec = 240,
    [int]$LockWaitMinutes = 45
)
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $OutDir) { $OutDir = Join-Path $env:TEMP "bzr-terrain-wave" }
$runDir = Join-Path $OutDir $Label
New-Item -ItemType Directory -Force $runDir | Out-Null
$lock = Join-Path $GameRoot "bzr_livetest.lock"
$lockDeadline = (Get-Date).AddMinutes($LockWaitMinutes)
while (Test-Path $lock) {
    if ((Get-Date) -gt $lockDeadline) { throw "live-test lock held: $(Get-Content $lock -Raw)" }
    Start-Sleep -Seconds 5
}
Set-Content $lock ("task: terrain wave seam capture, run {0} | started: {1} | session: terrain wave seams (agent/terrain-wave-seams)" -f $Label, (Get-Date -Format o))

$exe = Join-Path $GameRoot "battlezone98redux.exe"
$gameDll = Join-Path $GameRoot "plugins\openshim.dll"
$Map = "alyard"
$lua = Join-Path $GameRoot "addon\Legacy Instant Action\$Map.lua"
$fixture = Join-Path $here "test_missions\terrain_wave\wave_cam.lua"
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
foreach ($r in $restore) { Copy-Item -LiteralPath $r.Live -Destination $r.Bak -Force }

$env:BZR_FORCE_WINDOWED = "1"
$env:OPENSHIM_FRAME_CAPTURE_STEP_MS = $StepMs
$env:OPENSHIM_FRAME_CAPTURE = $Frames
$env:OPENSHIM_FRAME_CAPTURE_SIZE = "1600x900"
. (Join-Path $here "BZRHarness.ps1")
$proc = $null
$start = Get-Date
try {
    # Each install has its own lock; other installs' games may run.
    Assert-BZRSafeToLaunch -AllowRunning
    Copy-Item -LiteralPath $Dll -Destination $gameDll -Force
    Copy-Item -LiteralPath $fixture -Destination $lua -Force
    if ($RendererDir) {
        robocopy $RendererDir $rendererLive /E /NFL /NDL /NJH /NJS /NP | Out-Null
        if ($LASTEXITCODE -ge 8) { throw "renderer deploy failed ($LASTEXITCODE)" }
    }
    if ((Get-FileHash $gameDll).Hash -ne (Get-FileHash $Dll).Hash) { throw "DLL deploy mismatch" }
    $proc = Start-BZRGameProcess -FilePath $exe -ArgumentList "$Map.bzn" -WorkingDirectory $GameRoot -PassThru
    Write-Host "[wave] $Label launched PID=$($proc.Id) renderer=$(if ($RendererDir) { $RendererDir } else { "installed" }) root=$GameRoot"
    $want = ($Frames -split ',').Count
    $deadline = (Get-Date).AddSeconds($TimeoutSec)
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Seconds 2
        $proc.Refresh(); if ($proc.HasExited) { Write-Warning "game exited early"; break }
        $pngs = @(Get-ChildItem $logDir -Filter "openshim_frame_*.png" -ErrorAction SilentlyContinue |
            Where-Object { $_.LastWriteTime -gt $start })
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
    Write-Host "[wave] artifacts: $runDir"
}
