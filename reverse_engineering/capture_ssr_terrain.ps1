<# Screen-space reflections on terrain (#1601): one GOG DX11 Enhanced run of an
   lcbworld map with test_missions\ssr_terrain\ssr_wall_cam.lua standing in for
   the map's Lua. The fixture parks a tank and an ammo pickup at the foot of the
   steepest wall near the player and holds a fixed camera on them.
   Deploys -Dll over plugins\openshim.dll, sets OPENSHIM_DX11_SSR=-Ssr, captures
   frames with OPENSHIM_FRAME_CAPTURE, and restores the DLL, the map Lua, ogre.cfg
   and Save\ by hash afterwards. Takes and releases <game>\bzr_livetest.lock.
   Usage: capture_ssr_terrain.ps1 -Dll <openshim.dll> -Label fix_venus [-Map lcbvenus] [-Ssr 1] #>
param(
    [Parameter(Mandatory)][string]$Dll,
    [Parameter(Mandatory)][string]$Label,
    [string]$Map = "lcbvenus",
    [string]$Ssr = "1",
    [string]$Frames = "1800,2400,3000",
    [string]$OutDir = "",
    [string]$GameRoot = "C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux",
    [int]$TimeoutSec = 180
)
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $OutDir) { $OutDir = Join-Path $env:TEMP "bzr-ssr-terrain" }
$runDir = Join-Path $OutDir $Label
New-Item -ItemType Directory -Force $runDir | Out-Null
$lock = Join-Path $GameRoot "bzr_livetest.lock"
$lockDeadline = (Get-Date).AddMinutes(15)
while (Test-Path $lock) {
    if ((Get-Date) -gt $lockDeadline) { throw "live-test lock held: $(Get-Content $lock -Raw)" }
    Start-Sleep -Seconds 5
}
Set-Content $lock ("SSR terrain mask A/B (#1601), run {0}. Started {1}. Session: ssr-steep-terrain." -f $Label, (Get-Date -Format o))

$exe = Join-Path $GameRoot "battlezone98redux.exe"
$gameDll = Join-Path $GameRoot "plugins\openshim.dll"
$lua = Join-Path $GameRoot "addon\lcbworld\$Map.lua"
$fixture = Join-Path $here "test_missions\ssr_terrain\ssr_wall_cam.lua"
$logDir = Join-Path $GameRoot "logs"
$saveDir = Join-Path $GameRoot "Save"
$bak = Join-Path $runDir "backup"
New-Item -ItemType Directory -Force $bak | Out-Null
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
$env:OPENSHIM_DX11_SSR = $Ssr
$env:OPENSHIM_FRAME_CAPTURE = $Frames
$env:OPENSHIM_FRAME_CAPTURE_SIZE = "1600x900"
. (Join-Path $here "BZRHarness.ps1")
$proc = $null
$start = Get-Date
try {
    Copy-Item -LiteralPath $Dll -Destination $gameDll -Force
    Copy-Item -LiteralPath $fixture -Destination $lua -Force
    if ((Get-FileHash $gameDll).Hash -ne (Get-FileHash $Dll).Hash) { throw "DLL deploy mismatch" }
    Assert-BZRSafeToLaunch
    $proc = Start-BZRGameProcess -FilePath $exe -ArgumentList "$Map.bzn" -WorkingDirectory $GameRoot -PassThru
    Write-Host "[ssr] $Label launched PID=$($proc.Id) ssr=$Ssr map=$Map"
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
    Write-Host "[ssr] artifacts: $runDir"
}
