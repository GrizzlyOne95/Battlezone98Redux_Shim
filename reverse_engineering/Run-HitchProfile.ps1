<#
.SYNOPSIS
Background (never-activate) frame-hitch profile of the installed OpenShim build.

.DESCRIPTION
Launches one mission from the command line with frame recording
(OPENSHIM_PERF_TELEMETRY) and, unless -NoSampler, the native CPU sampler, waits
SettleSeconds + MeasureSeconds after the mission starts, stops the game, copies
that run's logs into OutputDir and runs analyze_frame_hitches.py on them. The
report lands in OutputDir\hitch-report-<label>.txt.

Deploys nothing: it profiles whatever DLL is installed in GameRoot. It holds
bzr_livetest.lock, backs up Ogre.cfg, the CR mission ini (when -CrIni is given),
openshim\openshim.ini, openshim_community.key and Save\auto.sav before it
changes or runs anything, and hash-restores them (and removes the lock) in a
finally block. It never sets OPENSHIM_NEVER_ACTIVATE=0, BZR_ALLOW_FOREGROUND_LAUNCH
or BZR_ALLOW_LAUNCH_WHILE_BUSY (the last two are cleared for this process).

.PARAMETER Mission
The .bzn passed on the game's command line. Default is Campaign Reimagined's
Mars 2, which is the documented example.

.PARAMETER CrIni
Name of the Campaign Reimagined mission ini under mods\3686673790 whose mapType
is set to "instant_action" for the run so the mission loads from the command
line (hash-restored afterwards). Default misn05cr.ini pairs with Mars 2. Pass an
empty string for a stock or non-CR mission.

.PARAMETER OutputDir
Where logs, backups and the report go. Default: <temp>\openshim-hitch-profile.

.EXAMPLE
.\Run-HitchProfile.ps1
Mars 2 (misn05cr.bzn), 60 s settle + 120 s measured, with the CPU sampler.

.EXAMPLE
.\Run-HitchProfile.ps1 -Mission myskirmish.bzn -CrIni '' -NoSampler -Tag skirmish
Frame times only (accurate hitch rates; the sampler inflates them).
#>
[CmdletBinding()]
param(
    [string]$Mission = 'misn05cr.bzn',
    [string]$CrIni = 'misn05cr.ini',
    [string]$GameRoot = 'C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux',
    [string]$OutputDir = '',
    [string]$Tag = 'run1',
    [int]$SettleSeconds = 60,
    [int]$MeasureSeconds = 120,
    [int]$LoadTimeoutSeconds = 240,
    [switch]$NoSampler,
    [string]$FunctionsCsv = '',
    [string]$Python = 'python'
)
$ErrorActionPreference = 'Stop'

# Paths are computed here, not in parameter defaults ($PSScriptRoot is unreliable there).
$Repo = Split-Path -Parent $PSScriptRoot
if (-not $OutputDir) { $OutputDir = Join-Path ([IO.Path]::GetTempPath()) 'openshim-hitch-profile' }
$Out = Join-Path $OutputDir $Tag
$Bak = Join-Path $Out 'backup'
$LogFile = Join-Path $Out "driver-$Tag.log"
$Lock = Join-Path $GameRoot 'bzr_livetest.lock'
$LockToken = "hitch profile $Mission $(Get-Date -Format o) pid=$PID"
$OgreCfg = Join-Path $GameRoot 'Ogre.cfg'
New-Item -ItemType Directory -Force -Path $Bak | Out-Null

function Write-Log([string]$m) {
    try { $line = "[{0}] {1}" -f (Get-Date -Format 'HH:mm:ss'), $m; Add-Content -LiteralPath $LogFile -Value $line; Write-Host $line } catch { }
}
function Get-H([string]$p) { if (Test-Path -LiteralPath $p) { (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash } else { $null } }

$guarded = @($OgreCfg,
    (Join-Path $GameRoot 'openshim\openshim.ini'),
    (Join-Path $GameRoot 'openshim_community.key'),
    (Join-Path $GameRoot 'Save\auto.sav'))
# BZR_FORCE_WINDOWED leaves this snapshot behind; once Ogre.cfg is hash-restored
# below it is stale, and the next harness run would copy it over Ogre.cfg.
$HarnessOgreBackup = Join-Path $GameRoot 'ogre.cfg.bzrharness-backup'
$CrIniPath = $null
if ($CrIni) {
    $CrIniPath = Join-Path $GameRoot "mods\3686673790\$CrIni"
    $guarded += $CrIniPath
}
$manifest = @{}
$lockTaken = $false
$failed = $false
# Process environment this script changes; restored in the finally block.
$envNames = @('OPENSHIM_PERF_TELEMETRY', 'OPENSHIM_PROFILE_NATIVE_CPU', 'OPENSHIM_PROFILE_NATIVE_CPU_LABEL',
    'OPENSHIM_PROFILE_NATIVE_CPU_DELAY', 'OPENSHIM_PROFILE_NATIVE_CPU_DURATION', 'OPENSHIM_NEVER_ACTIVATE',
    'OPENSHIM_NEVER_CAPTURE_MOUSE', 'BZR_ALLOW_FOREGROUND_LAUNCH', 'BZR_ALLOW_LAUNCH_WHILE_BUSY', 'BZR_FORCE_WINDOWED')
$savedEnv = @{}
foreach ($k in $envNames) { $savedEnv[$k] = [Environment]::GetEnvironmentVariable($k, 'Process') }
try {
    # Atomic: CreateNew fails if another session holds the lock.
    if (-not (Test-Path -LiteralPath $GameRoot -PathType Container)) { throw "GameRoot not found: $GameRoot" }
    try {
        $fs = [IO.File]::Open($Lock, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::Read)
    } catch [IO.IOException] {
        throw "Lock exists or cannot be created: $Lock"
    }
    try { $bytes = [Text.Encoding]::UTF8.GetBytes($LockToken); $fs.Write($bytes, 0, $bytes.Length) } finally { $fs.Dispose() }
    $lockTaken = $true
    Write-Log 'lock taken'
    if (Get-Process -Name battlezone98redux -ErrorAction SilentlyContinue) { throw 'game already running' }
    $i = 0
    foreach ($t in $guarded) {
        $i++; $b = Join-Path $Bak ("{0:D3}_{1}" -f $i, (Split-Path -Leaf $t))
        $ex = Test-Path -LiteralPath $t
        if ($ex) { Copy-Item -LiteralPath $t -Destination $b -Force }
        $manifest[$t] = @{ existed = $ex; hash = (Get-H $t); backup = $b }
    }
    Write-Log "backed up $($manifest.Count) files; plugin $((Get-Item (Join-Path $GameRoot 'plugins\openshim.dll')).VersionInfo.FileVersion)"

    if ($CrIniPath) {
        $t = [IO.File]::ReadAllText($CrIniPath)
        $re = [regex]'(?im)^(\s*mapType\s*=\s*")[^"]*(")'
        if (-not $re.IsMatch($t)) { throw 'CR ini has no mapType line' }
        [IO.File]::WriteAllText($CrIniPath, $re.Replace($t, '${1}instant_action${2}', 1))
    }
    $cfg = [IO.File]::ReadAllText($OgreCfg)
    $cfg = $cfg -replace '(?m)^Full Screen=Yes\s*$', 'Full Screen=No' -replace '(?m)^VSync=Yes\s*$', 'VSync=No' -replace '(?m)^Video Mode=.*$', 'Video Mode=2560 x 1440 @ 32-bit colour'
    [IO.File]::WriteAllText($OgreCfg, $cfg)

    $label = "hp-$Tag"
    $envSet = @{
        OPENSHIM_PERF_TELEMETRY = '1'
        OPENSHIM_PROFILE_NATIVE_CPU_LABEL = $label
        OPENSHIM_NEVER_ACTIVATE = '1'
        # Leftover user-scope sampler settings must not leak into a run.
        OPENSHIM_PROFILE_NATIVE_CPU_HZ = $null
        OPENSHIM_PROFILE_NATIVE_CPU_DEPTH = $null
        OPENSHIM_PROFILE_NATIVE_CPU_DELAY = $null
        OPENSHIM_PROFILE_NATIVE_CPU_DURATION = $null
        OPENSHIM_NEVER_CAPTURE_MOUSE = '1'
        BZR_ALLOW_FOREGROUND_LAUNCH = $null
        BZR_ALLOW_LAUNCH_WHILE_BUSY = $null
        BZR_FORCE_WINDOWED = '1'
    }
    if ($NoSampler) {
        $envSet['OPENSHIM_PROFILE_NATIVE_CPU'] = $null
    } else {
        $envSet['OPENSHIM_PROFILE_NATIVE_CPU'] = '1'
        $envSet['OPENSHIM_PROFILE_NATIVE_CPU_DELAY'] = '80'
        $envSet['OPENSHIM_PROFILE_NATIVE_CPU_DURATION'] = '150'
    }
    foreach ($k in $envSet.Keys) { [Environment]::SetEnvironmentVariable($k, $envSet[$k], 'Process') }
    # The harness reads BZR_FORCE_WINDOWED and $GameRoot when dot-sourced.
    . (Join-Path $Repo 'reverse_engineering\BZRHarness.ps1')
    # Never launch fullscreen: a force-kill of an exclusive-fullscreen game can lock the workstation.
    if ([IO.File]::ReadAllText($OgreCfg) -notmatch '(?m)^Full Screen=No\s*$') { throw 'Ogre.cfg is not windowed (Full Screen=No); refusing to launch' }
    if (-not (Test-Path -LiteralPath $Lock) -or ((Get-Content -Raw -LiteralPath $Lock) -ne $LockToken)) { throw 'lock lost' }
    Assert-BZRSafeToLaunch

    $logPath = Join-Path $GameRoot 'logs\openshim.log'
    $start = Get-Date
    $proc = Start-BZRGameProcess -FilePath (Join-Path $GameRoot 'battlezone98redux.exe') -ArgumentList @($Mission, '-renderer:dx11') -WorkingDirectory $GameRoot -PassThru
    $gp = $proc.Id
    Write-Log "launched pid=$gp label=$label"
    try {
        $deadline = (Get-Date).AddSeconds($LoadTimeoutSeconds); $entered = $false
        while ((Get-Date) -lt $deadline) {
            Start-Sleep -Milliseconds 500
            if ($proc.HasExited) { break }
            if (Test-Path -LiteralPath $logPath) {
                $fr = @(Select-String -LiteralPath $logPath -Pattern "\[pid:$gp .*\[Frames\] seconds=\S+ frames=\d+ fps=([\d.]+).*runState=5" | ForEach-Object { [double]$_.Matches[0].Groups[1].Value })
                if ($fr.Count -ge 2 -and $fr[-1] -ge 30 -and $fr[-2] -ge 30) { $entered = $true; break }
            }
        }
        if (-not $entered) { throw "mission-enter not seen (exited=$($proc.HasExited))" }
        Write-Log "mission entered; running $($SettleSeconds + $MeasureSeconds) s"
        Start-Sleep -Seconds ($SettleSeconds + $MeasureSeconds)
        Write-Log "alive=$(-not $proc.HasExited)"
    } finally {
        Stop-BZRGame -Id $gp -TimeoutSeconds 30 -ErrorAction SilentlyContinue
        if (Get-Process -Id $gp -ErrorAction SilentlyContinue) { Write-Log "pid $gp ignored WM_CLOSE; force"; Stop-BZRGame -Id $gp -Force -ErrorAction SilentlyContinue }
        Start-Sleep -Seconds 3
    }

    $runLog = Join-Path $Out "$label.openshim.log"
    @(Select-String -LiteralPath $logPath -Pattern "\[pid:$gp " | ForEach-Object { $_.Line }) | Set-Content -LiteralPath $runLog
    foreach ($f in @(Get-ChildItem -LiteralPath (Join-Path $GameRoot 'logs') -File | Where-Object { $_.LastWriteTime -gt $start -and $_.Name -match "($label|BZLogger|exu\.log)" })) {
        Copy-Item -LiteralPath $f.FullName -Destination (Join-Path $Out $f.Name) -Force
        Write-Log "copied $($f.Name) $($f.Length)"
    }

    # Hitch report: mission summary lines first, then the analyzer.
    $frames = Join-Path $Out "openshim_frames_${label}_$gp.bin"
    $report = Join-Path $Out "hitch-report-$label.txt"
    if (-not (Test-Path -LiteralPath $frames)) { throw "no frame file copied ($frames)" }
    $analyzer = Join-Path $Repo 'reverse_engineering\analyze_frame_hitches.py'
    $argList = @('-I', $analyzer, $frames)
    $samples = Join-Path $Out "openshim_cpu_samples_${label}_$gp.bin"
    if (Test-Path -LiteralPath $samples) { $argList += @('--samples', $samples) }
    $va = Join-Path $Out "openshim_va_${label}_$gp.csv"
    if (Test-Path -LiteralPath $va) { $argList += @('--va', $va) }
    if ($FunctionsCsv) { $argList += @('--functions', $FunctionsCsv) }
    $header = @("# Hitch profile: mission=$Mission label=$label pid=$gp noSampler=$([bool]$NoSampler)", '# Mission summaries from openshim.log:')
    $header += @(Select-String -LiteralPath $runLog -Pattern '\[Frames\]\[Mission\]' | ForEach-Object { $_.Line })
    $header += ''
    $header | Set-Content -LiteralPath $report
    # Continue locally: under Stop, PS 5.1 turns the analyzer's first stderr line into a terminating error.
    $prevEap = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try { & $Python @argList 2>&1 | ForEach-Object { "$_" } | Add-Content -LiteralPath $report; $pyExit = $LASTEXITCODE }
    finally { $ErrorActionPreference = $prevEap }
    if ($pyExit -ne 0) { throw "analyzer exited $pyExit (see $report)" }
    Write-Log "report $report"
} catch {
    $failed = $true
    Write-Log "ERROR $($_.Exception.Message)"
} finally {
    foreach ($t in $manifest.Keys) {
        $e = $manifest[$t]
        try {
            if ($e.existed) { if ((Get-H $t) -ne $e.hash) { Copy-Item -LiteralPath $e.backup -Destination $t -Force }; Write-Log ("restore {0} hashOk={1}" -f (Split-Path -Leaf $t), ((Get-H $t) -eq $e.hash)) }
            elseif (Test-Path -LiteralPath $t) { Remove-Item -LiteralPath $t -Force; Write-Log "removed new $t" }
        } catch { try { Write-Log "RESTORE FAILED $t" } catch { } }
    }
    if ($manifest.Count -gt 0) {
        try { if (Test-Path -LiteralPath $HarnessOgreBackup) { Remove-Item -LiteralPath $HarnessOgreBackup -Force; Write-Log 'removed harness ogre.cfg backup' } } catch { }
    }
    foreach ($k in $envNames) { try { [Environment]::SetEnvironmentVariable($k, $savedEnv[$k], 'Process') } catch { } }
    if ($lockTaken) {
        try {
            if ((Test-Path -LiteralPath $Lock) -and ([IO.File]::ReadAllText($Lock) -eq $LockToken)) { Remove-Item -LiteralPath $Lock -Force; Write-Log 'lock released' }
            else { Write-Log 'lock not ours any more; left in place' }
        } catch { }
    }
}
if ($failed) { exit 1 }
