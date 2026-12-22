<#
.SYNOPSIS
Frame-capture run of an addon mission with a probe Lua in place of the mission's own.

.DESCRIPTION
Deploys -SourceRoot's plugins\openshim.dll and openshim\patches.json, puts
-ProbeLua over <MissionDir>\<Mission>.lua, applies -Ini overrides
("Section.Key=Value", comma-separated) to openshim\openshim.ini, launches
<Mission>.bzn windowed on DX11 with OPENSHIM_FRAME_CAPTURE=-Frames and
OPENSHIM_FRAME_CAPTURE_STEP_MS=50, and waits for -DonePattern in BZLogger.txt
or -RunSeconds. Every deployed file, the ini, the mission Lua and Save\ are
backed up and hash-restored. PNGs and logs are moved to the output folder.

.EXAMPLE
pwsh -File reverse_engineering/run_mission_capture.ps1 -Mission ianmsn01 `
  -MissionDir 'addon\The New Moon Missions' -ProbeLua C:\probe\ianmsn01.lua `
  -Frames '400-1400:20' -Ini 'Fixes.SkipNonEmissiveGlow=0' -Tag glow0
#>
param(
    [Parameter(Mandatory)][string]$Mission,
    [Parameter(Mandatory)][string]$MissionDir,
    [Parameter(Mandatory)][string]$ProbeLua,
    [string]$Frames = '400-1400:20',
    [string]$Ini = '',
    [string]$Tag = 'run',
    [string]$SourceRoot = '',
    [string]$GameRoot = "C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux",
    [string]$DonePattern = '\[PROBE\] SHOTS done',
    [string]$CaptureSize = '1920x1080',
    [int]$RunSeconds = 600,
    # Campaign Reimagined mission (e.g. bd01cr): copied into the mod's crsetup
    # slot with -ProbeLua as crsetup.lua; -Mission/-MissionDir are then ignored.
    [string]$CRMission = '',
    # Allow an existing campaignReimagined_debug.cfg (CR #802); default refuses.
    [switch]$AllowDebugCfg,
    # Extra runtime files to deploy and hash-restore, as 'source=relative\dest'
    # (comma-separated), e.g. an edited shader:
    # 'C:\wt\resources\renderer\enhanced\x.hlsl=openshim\renderer\enhanced\x.hlsl'.
    # A dll swap alone tests the old on-disk shaders.
    [string]$ExtraFiles = '',
    # Written to the live-test lock, so a waiting session can see who holds it.
    [string]$Purpose = 'a visual check',
    [string]$Session = 'run_mission_capture.ps1'
)
$ErrorActionPreference = 'Stop'
if (-not $AllowDebugCfg -and $env:BZR_ALLOW_DEBUG_CFG -ne '1') {
    $strayDebugCfg = Join-Path $GameRoot 'campaignReimagined_debug.cfg'
    if (Test-Path -LiteralPath $strayDebugCfg) {
        $preview = ''
        try { $preview = (Get-Content -LiteralPath $strayDebugCfg -Raw -ErrorAction SilentlyContinue).Trim() } catch { }
        throw "Refusing to start: stray debug-start config found at '$strayDebugCfg' ($preview). Delete it first, or pass -AllowDebugCfg."
    }
}
$repoRoot = Split-Path -Parent $PSScriptRoot
if (-not $SourceRoot) { $SourceRoot = $repoRoot }
$out = Join-Path $env:TEMP ("bzr-capture-{0}-{1}-{2}" -f $Mission, $Tag, (Get-Date -Format 'yyyyMMdd_HHmmss'))
New-Item -ItemType Directory -Force -Path $out | Out-Null

# 'a-b:s' expands to every s-th frame; plain lists pass through.
$frameList = ($Frames -split ',' | ForEach-Object {
    if ($_ -match '^(\d+)-(\d+):(\d+)$') { $a = [int]$Matches[1]; $b = [int]$Matches[2]; $s = [int]$Matches[3]; for ($i = $a; $i -le $b; $i += $s) { $i } }
    else { $_ }
}) -join ','

$gameExe = Join-Path $GameRoot 'battlezone98redux.exe'
$files = @(
    @{ Src = (Join-Path $SourceRoot 'bin\Release\plugins\openshim.dll'); Dst = (Join-Path $GameRoot 'plugins\openshim.dll') },
    @{ Src = (Join-Path $SourceRoot 'scripts\patches.json'); Dst = (Join-Path $GameRoot 'openshim\patches.json') }
)
$launchStem = $Mission
$staged = Join-Path $out 'staged'
if ($CRMission) {
    # Slot files may be hard links into a repo checkout: they are moved aside
    # (Move = $true), never written through.
    $crMod = Join-Path $GameRoot 'mods\3686673790'
    $bzn = Join-Path $crMod "$CRMission.bzn"
    if (-not (Test-Path -LiteralPath $bzn)) { throw "missing: $bzn" }
    $terrain = ((Select-String -LiteralPath $bzn -Pattern '^\s*TerrainName\s*=\s*(\S+)' | Select-Object -First 1).Matches[0].Groups[1].Value)
    New-Item -ItemType Directory -Force -Path $staged | Out-Null
    $bznText = [IO.File]::ReadAllText($bzn) -replace '(?m)^(\s*msn_filename\s*=\s*)\S+', '${1}crsetup.bzn'
    [IO.File]::WriteAllText((Join-Path $staged 'crsetup.bzn'), $bznText)
    $probeText = "require(`"RequireFix`").Initialize({`"campaignReimagined`",`"3686673790`"})`r`n" + [IO.File]::ReadAllText($ProbeLua)
    [IO.File]::WriteAllText((Join-Path $staged 'crsetup.lua'), $probeText)
    $files += @{ Src = (Join-Path $staged 'crsetup.bzn'); Dst = (Join-Path $crMod 'crsetup.bzn'); Move = $true }
    $files += @{ Src = (Join-Path $staged 'crsetup.lua'); Dst = (Join-Path $crMod 'crsetup.lua'); Move = $true }
    foreach ($ext in 'trn', 'hg2', 'mat', 'lgt') {
        $files += @{ Src = (Join-Path $crMod "$terrain.$ext"); Dst = (Join-Path $crMod "crsetup.$ext"); Move = $true }
    }
    $launchStem = 'crsetup'
    $Mission = $CRMission
} else {
    $files += @{ Src = $ProbeLua; Dst = (Join-Path (Join-Path $GameRoot $MissionDir) "$Mission.lua") }
}
foreach ($e in ($ExtraFiles -split ',' | Where-Object { $_ })) {
    $src, $rel = $e -split '=', 2
    if (-not $rel) { throw "bad -ExtraFiles entry: $e" }
    $files += @{ Src = $src.Trim(); Dst = (Join-Path $GameRoot $rel.Trim()); Move = $true }
}
foreach ($p in @($gameExe) + ($files | ForEach-Object { $_.Src })) { if (-not (Test-Path -LiteralPath $p)) { throw "missing: $p" } }

$bak = Join-Path $out 'bak'; New-Item -ItemType Directory -Force -Path $bak | Out-Null
$lock = Join-Path $GameRoot 'bzr_livetest.lock'
$lockTaken = $false; $restoreFailed = @(); $iniHash = $null; $deployed = @(); $gamePid = 0; $t0 = Get-Date
$iniPath = Join-Path $GameRoot 'openshim\openshim.ini'
$bzLogger = Join-Path $GameRoot 'logs\BZLogger.txt'
try {
    if (Get-Process battlezone98redux -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($GameRoot, [StringComparison]::OrdinalIgnoreCase) }) { throw 'a game from this install is already running' }
    try { $fs = [IO.File]::Open($lock, 'CreateNew', 'Write', 'None') } catch { throw "live-test lock held: $(Get-Content -LiteralPath $lock -Raw -ErrorAction SilentlyContinue)" }
    $lockTaken = $true
    try { $b = [Text.Encoding]::UTF8.GetBytes("task: frame capture $Mission ($Tag) for $Purpose | started: $(Get-Date -Format s) | session: $Session pid=$PID"); $fs.Write($b, 0, $b.Length) } finally { $fs.Dispose() }

    $env:BZR_FORCE_WINDOWED = '1'
    . (Join-Path $repoRoot 'reverse_engineering\BZRHarness.ps1')
    # Games from other installs may run alongside; this install was checked above.
    Assert-BZRSafeToLaunch -AllowRunning

    $saveDir = Join-Path $GameRoot 'Save'; $saveBak = Join-Path $bak 'Save'
    if (Test-Path -LiteralPath $saveDir) { New-Item -ItemType Directory -Force -Path $saveBak | Out-Null; Get-ChildItem -LiteralPath $saveDir -File | ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $saveBak $_.Name) -Force } }

    $n = 0
    foreach ($f in $files) {
        $f.Bak = Join-Path $bak ("{0}_{1}.orig" -f $n++, (Split-Path $f.Dst -Leaf))
        $f.Had = Test-Path -LiteralPath $f.Dst
        if ($f.Had) {
            $f.Hash = (Get-FileHash -LiteralPath $f.Dst).Hash
            if ($f.Move) { Move-Item -LiteralPath $f.Dst -Destination $f.Bak -Force } else { Copy-Item -LiteralPath $f.Dst -Destination $f.Bak -Force }
        }
        Copy-Item -LiteralPath $f.Src -Destination $f.Dst -Force
        $deployed += $f
        if ((Get-FileHash -LiteralPath $f.Dst).Hash -ne (Get-FileHash -LiteralPath $f.Src).Hash) { throw "deploy hash mismatch $($f.Dst)" }
    }

    Copy-Item -LiteralPath $iniPath -Destination (Join-Path $bak 'openshim.ini.orig') -Force
    $iniHash = (Get-FileHash -LiteralPath $iniPath).Hash
    if ($Ini) {
        $text = [IO.File]::ReadAllText($iniPath)
        foreach ($kv in ($Ini -split ',')) {
            if ($kv -notmatch '^\s*([^.]+)\.([^=]+)=(.*)$') { throw "bad -Ini entry: $kv" }
            $sec = $Matches[1].Trim(); $key = [regex]::Escape($Matches[2].Trim()); $val = $Matches[3].Trim(); $k = $Matches[2].Trim()
            # Replace the key inside its section, else add it under the section header, else append the section.
            $secRx = "(?ms)^\[$([regex]::Escape($sec))\]\r?\n.*?(?=^\[|\z)"
            $m = [regex]::Match($text, $secRx)
            if ($val -eq '~') {
                # '~' removes the key (tests what an absent key means).
                $text = [regex]::Replace($text, "(?m)^\s*$key\s*=[^\r\n]*\r?\n", '')
                continue
            }
            if ($m.Success) {
                $body = $m.Value
                if ($body -match "(?m)^\s*$key\s*=") { $body = [regex]::Replace($body, "(?m)^(\s*$key\s*=\s*)[^\r\n]*", "`${1}$val") }
                else { $body = [regex]::Replace($body, '^(\[[^\]]+\]\r?\n)', "`${1}$k = $val`r`n") }
                $text = $text.Substring(0, $m.Index) + $body + $text.Substring($m.Index + $m.Length)
            } else { $text += "`r`n[$sec]`r`n$k = $val`r`n" }
        }
        [IO.File]::WriteAllText($iniPath, $text)
    }
    Write-Host "[capture] $Tag deployed dll sha256=$((Get-FileHash -LiteralPath $files[0].Dst).Hash.Substring(0,12)) ini=$Ini"

    $env:OPENSHIM_FRAME_CAPTURE = $frameList
    $env:OPENSHIM_FRAME_CAPTURE_STEP_MS = '50'
    $env:OPENSHIM_FRAME_CAPTURE_SIZE = $CaptureSize
    Get-ChildItem -LiteralPath (Join-Path $GameRoot 'logs') -Filter 'openshim_frame_*.png' -ErrorAction SilentlyContinue | ForEach-Object { Move-Item -LiteralPath $_.FullName -Destination (Join-Path $bak $_.Name) -Force }
    $t0 = Get-Date
    $p = Start-BZRGameProcess -FilePath $gameExe -ArgumentList "$launchStem.bzn /nointro /renderer:dx11" -WorkingDirectory $GameRoot -PassThru -AllowDebugCfg:$AllowDebugCfg
    $gamePid = $p.Id
    Write-Host "[capture] launched pid $gamePid"
    $deadline = $t0.AddSeconds($RunSeconds)
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Seconds 3
        if (-not (Get-Process -Id $gamePid -ErrorAction SilentlyContinue)) { Write-Warning '[capture] game exited early'; break }
        # Every requested frame written: nothing left to wait for (the probe may
        # still be running, or the player dead on the end screen).
        $want = ($frameList -split ',').Count
        if (@(Get-ChildItem -LiteralPath (Join-Path $GameRoot 'logs') -Filter 'openshim_frame_*.png' -ErrorAction SilentlyContinue | Where-Object { $_.LastWriteTime -gt $t0 }).Count -ge $want) { Write-Host "[capture] all $want frames written"; Start-Sleep -Seconds 3; break }
        if ((Test-Path -LiteralPath $bzLogger) -and (Get-Item -LiteralPath $bzLogger).LastWriteTime -gt $t0 -and
            (Select-String -LiteralPath $bzLogger -Pattern $DonePattern -Quiet)) { Write-Host '[capture] probe finished'; Start-Sleep -Seconds 5; break }
    }
    if (Get-Process -Id $gamePid -ErrorAction SilentlyContinue) { try { Stop-BZRGame -Id $gamePid } catch { Write-Warning "Stop-BZRGame: $_" } }
}
finally {
    foreach ($v in 'OPENSHIM_FRAME_CAPTURE', 'OPENSHIM_FRAME_CAPTURE_STEP_MS', 'OPENSHIM_FRAME_CAPTURE_SIZE') { Remove-Item "Env:$v" -ErrorAction SilentlyContinue }
    foreach ($log in 'BZLogger.txt', 'openshim.log', 'BZOgreLogfile.log') { $s = Join-Path $GameRoot "logs\$log"; if (Test-Path -LiteralPath $s) { try { Copy-Item -LiteralPath $s -Destination (Join-Path $out $log) -Force } catch { } } }
    try { Get-ChildItem -LiteralPath (Join-Path $GameRoot 'logs') -Filter 'openshim_frame_*.png' -ErrorAction SilentlyContinue | Where-Object { $_.LastWriteTime -gt $t0 } | ForEach-Object { Move-Item -LiteralPath $_.FullName -Destination (Join-Path $out $_.Name) -Force } } catch { Write-Warning "png move: $_" }
    # A game that is still closing keeps its DLLs locked, and the restore would fail.
    if ($gamePid) { Wait-Process -Id $gamePid -Timeout 30 -ErrorAction SilentlyContinue }
    foreach ($f in $deployed) {
        try {
            if ($f.Had -and $f.Move) { Remove-Item -LiteralPath $f.Dst -Force; Move-Item -LiteralPath $f.Bak -Destination $f.Dst -Force; Write-Host "[capture] restored $(Split-Path $f.Dst -Leaf) hashOk=$((Get-FileHash -LiteralPath $f.Dst).Hash -eq $f.Hash)" }
            elseif ($f.Had) { Copy-Item -LiteralPath $f.Bak -Destination $f.Dst -Force; Write-Host "[capture] restored $(Split-Path $f.Dst -Leaf) hashOk=$((Get-FileHash -LiteralPath $f.Dst).Hash -eq $f.Hash)" }
            else { Remove-Item -LiteralPath $f.Dst -Force }
        } catch { $restoreFailed += $f.Dst; Write-Warning "restore $($f.Dst): $_" }
    }
    if ($iniHash) { try { Copy-Item -LiteralPath (Join-Path $bak 'openshim.ini.orig') -Destination $iniPath -Force; Write-Host "[capture] restored openshim.ini hashOk=$((Get-FileHash -LiteralPath $iniPath).Hash -eq $iniHash)" } catch { Write-Warning "ini restore: $_" } }
    try {
        $saveDir2 = Join-Path $GameRoot 'Save'; $saveBak2 = Join-Path $bak 'Save'
        if ((Test-Path -LiteralPath $saveDir2) -and (Test-Path -LiteralPath $saveBak2)) {
            Get-ChildItem -LiteralPath $saveDir2 -File | Where-Object { -not (Test-Path -LiteralPath (Join-Path $saveBak2 $_.Name)) } | ForEach-Object { Remove-Item -LiteralPath $_.FullName -Force }
            Get-ChildItem -LiteralPath $saveBak2 -File | ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $saveDir2 $_.Name) -Force }
            Write-Host '[capture] Save restored'
        }
    } catch { Write-Warning "save restore: $_" }
    try { $null = Restore-BZROgreConfig -GameRoot $GameRoot } catch { Write-Warning "ogre restore: $_" }
    if ($lockTaken) { try { Remove-Item -LiteralPath $lock -Force -ErrorAction SilentlyContinue } catch { } }
}
if ($restoreFailed) { Write-Error "NOT RESTORED (originals in $bak): $($restoreFailed -join ', ')" -ErrorAction Continue }
$log = Join-Path $out 'BZLogger.txt'
if (Test-Path -LiteralPath $log) {
    Write-Host '[capture] probe lines:'
    (Get-Content -LiteralPath $log -Raw) -replace '\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d{6} ?', "`n" -split "`n" | Where-Object { $_ -match '\[PROBE\]|Could not load|No Lua script' } | Select-Object -First 20 | ForEach-Object { Write-Host "  $($_.Trim())" }
}
Write-Host "[capture] pngs=$((Get-ChildItem -LiteralPath $out -Filter '*.png').Count) RESULT in $out"
