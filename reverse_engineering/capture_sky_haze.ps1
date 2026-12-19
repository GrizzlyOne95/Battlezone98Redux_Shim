<# SkyHorizonHaze A/B: one GOG DX11 Enhanced run of a star-sky map (default
   Legacy IA fgm0658, where fully fogged hills at the VisibilityRange edge show
   as flat grey cut-outs against the sky). No Lua fixture: the frames are the
   player's start view from the cockpit.
   Deploys -Dll over plugins\openshim.dll, sets OPENSHIM_DX11_SKY_HAZE=-Haze and
   OPENSHIM_DX11_VOLUMETRIC_FOG=-VolFog, captures frames with
   OPENSHIM_FRAME_CAPTURE, and restores the DLL, ogre.cfg and Save\ by hash
   afterwards. Takes and releases <game>\bzr_livetest.lock.
   Usage: capture_sky_haze.ps1 -Dll <openshim.dll> -Label haze_on [-Haze 1] [-VolFog 1] [-Map fgm0658] #>
param(
    [Parameter(Mandatory)][string]$Dll,
    [Parameter(Mandatory)][string]$Label,
    [string]$Map = "fgm0658",
    [string]$Haze = "1",
    [string]$VolFog = "1",
    [string]$CullFade = "0",
    [string]$Frames = "1500,2500,3500",
    [string]$OutDir = "",
    [string]$GameRoot = "C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux",
    [int]$TimeoutSec = 180
)
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $OutDir) { $OutDir = Join-Path $env:TEMP "bzr-sky-haze" }
$runDir = Join-Path $OutDir $Label
New-Item -ItemType Directory -Force $runDir | Out-Null
$lock = Join-Path $GameRoot "bzr_livetest.lock"
$lockDeadline = (Get-Date).AddMinutes(15)
while (Test-Path $lock) {
    if ((Get-Date) -gt $lockDeadline) { throw "live-test lock held: $(Get-Content $lock -Raw)" }
    Start-Sleep -Seconds 5
}
Set-Content $lock ("task: SkyHorizonHaze A/B on {0}, run {1} | started: {2} | session: sky horizon haze" -f $Map, $Label, (Get-Date -Format o))

$exe = Join-Path $GameRoot "battlezone98redux.exe"
$gameDll = Join-Path $GameRoot "plugins\openshim.dll"
$logDir = Join-Path $GameRoot "logs"
$saveDir = Join-Path $GameRoot "Save"
$bak = Join-Path $runDir "backup"
New-Item -ItemType Directory -Force $bak | Out-Null
$gamePatches = Join-Path $GameRoot "openshim\patches.json"
$branchPatches = Join-Path (Split-Path -Parent $here) "scripts\patches.json"
$restore = @([pscustomobject]@{ Live = $gameDll; Bak = Join-Path $bak "openshim.dll" },
             [pscustomobject]@{ Live = $gamePatches; Bak = Join-Path $bak "patches.json" })
if (Test-Path $saveDir) {
    foreach ($s in Get-ChildItem $saveDir -File) {
        $restore += [pscustomobject]@{ Live = $s.FullName; Bak = Join-Path $bak ("save_" + $s.Name) }
    }
}
foreach ($r in $restore) { Copy-Item -LiteralPath $r.Live -Destination $r.Bak -Force }

$env:BZR_FORCE_WINDOWED = "1"
$env:OPENSHIM_DX11_SKY_HAZE = $Haze
$env:OPENSHIM_DX11_VOLUMETRIC_FOG = $VolFog
$env:OPENSHIM_DX11_TERRAIN_CULL_FADE = $CullFade
$env:OPENSHIM_FRAME_CAPTURE = $Frames
$env:OPENSHIM_FRAME_CAPTURE_SIZE = "1600x900"
. (Join-Path $here "BZRHarness.ps1")
$proc = $null
$start = Get-Date
try {
    Copy-Item -LiteralPath $Dll -Destination $gameDll -Force
    Copy-Item -LiteralPath $branchPatches -Destination $gamePatches -Force
    if ((Get-FileHash $gameDll).Hash -ne (Get-FileHash $Dll).Hash) { throw "DLL deploy mismatch" }
    # Games from other installs (co-op instances with their own plugins\, the
    # Steam copy) may run alongside; a game from this install may not.
    $others = @(Get-CimInstance Win32_Process -Filter "Name='battlezone98redux.exe'" -ErrorAction SilentlyContinue)
    $mine = @($others | Where-Object { $_.ExecutablePath -and $_.ExecutablePath.StartsWith($GameRoot, [StringComparison]::OrdinalIgnoreCase) })
    if ($mine.Count -gt 0) { throw "a game from $GameRoot is already running (pid $(($mine | ForEach-Object ProcessId) -join ', '))" }
    $junctioned = @($others | Where-Object { $_.ExecutablePath -and
        (Get-Item (Join-Path (Split-Path $_.ExecutablePath) 'plugins') -ErrorAction SilentlyContinue).LinkType })
    if ($junctioned.Count -gt 0) { throw "a game whose plugins\ is a junction is running (pid $(($junctioned | ForEach-Object ProcessId) -join ', '))" }
    if ($others.Count -gt 0) { Assert-BZRSafeToLaunch -AllowRunning } else { Assert-BZRSafeToLaunch }
    $proc = Start-BZRGameProcess -FilePath $exe -ArgumentList "$Map.bzn" -WorkingDirectory $GameRoot -PassThru
    Write-Host "[skyhaze] $Label launched PID=$($proc.Id) haze=$Haze cullfade=$CullFade volfog=$VolFog map=$Map"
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
        $ob = Join-Path $GameRoot 'ogre.cfg.bzrharness-backup'
        if (Test-Path $ob) { Copy-Item $ob (Join-Path $GameRoot 'ogre.cfg') -Force; Remove-Item $ob -Force }
        Get-ChildItem $logDir -Filter "openshim_frame_*.png" -ErrorAction SilentlyContinue |
            Where-Object { $_.LastWriteTime -gt $start } | Move-Item -Destination $runDir -Force
        foreach ($l in "BZLogger.txt", "openshim.log", "BZOgreLogfile.log") {
            $s = Join-Path $logDir $l; if (Test-Path $s) { Copy-Item $s (Join-Path $runDir $l) -Force } }
    } catch { Write-Warning "artifact copy: $_" }
    Remove-Item $lock -Force -ErrorAction SilentlyContinue
    Write-Host "[skyhaze] artifacts: $runDir"
}
