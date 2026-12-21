<#
.SYNOPSIS
Rebuilds resources/renderer/enhanced/openshim_dxbc_seed.pack from a cold-cache
warm run of the stock shell plus every Campaign Reimagined campaign mission.
.DESCRIPTION
Release step (Docs/RELEASE_QUALIFICATION.md): run it with the DLL that will
ship, since a seed entry only hits when its key (include/dxbc_cache_policy.h:
preprocessed source, entry point, target, flags) matches what that build
compiles.

One game process, driven by the native mode-stress driver through
reverse_engineering/Run-BZRModeStress.ps1 (no input, no focus changes):
main menu, an Instant Action map, a one-player LAN game room, then each CR
campaign mission loaded through the stock campaign path (campaign ids and
missionBZN lists are read from every mapType = "campaign" INI in the CR mod
folder). Each step holds -HoldSeconds after the mission is ready.

The game's openshim\cache\shaders folder is moved aside for the run (so Ogre's
microcode cache cannot hide compiles either), and put back with a hash check.
The new .dxbc entries are attributed to the step whose time window they were
written in, so the report gives entries and bytes per map. The pack is then
built from the warm entries with tools/build_dxbc_seed.py.

-Verify then deploys the new pack, empties the cache again, loads one CR
mission and counts how many of the entries that mission needed came from the
seed and how many were compiled.

Safety: waits (bounded) for bzr_livetest.lock, takes it atomically, and in a
finally block hash-restores everything it or the game may change (both
openshim.dll copies, patches.json, openshim.ini, the seed pack, the shader
cache, openshim_community.key, multi.ini, saves and settings), then removes the
lock. Never sets OPENSHIM_NEVER_ACTIVATE=0 or the foreground overrides; a run
whose logs lack [NOACTIVATE] is a fixture failure.
.EXAMPLE
pwsh -NoProfile -File tools/Build-DxbcSeedPack.ps1 -Dll bin\Release\plugins\openshim.dll -Verify
.EXAMPLE
pwsh -NoProfile -File tools/Build-DxbcSeedPack.ps1 -MeasureOnly -Missions misn03cr.bzn,misn04cr.bzn
#>
#requires -Version 7.0
[CmdletBinding()]
param(
    [string]$GameRoot = '',
    # openshim.dll to deploy for the run (both copies; the checkout's
    # scripts\patches.json goes with it). Empty = use the installed one.
    [string]$Dll = '',
    # Default: this checkout's resources\renderer\enhanced\openshim_dxbc_seed.pack.
    [string]$Output = '',
    # Evidence and warm entries. Default: %TEMP%\openshim-seedpack-<time>.
    [string]$WorkDir = '',
    # Subset of CR missions (basenames; comma-separated works too). Default: all.
    [string[]]$Missions,
    [string]$IaMap = 'call2arm.bzn',
    [string]$MpMap = 'multdm11.bzn',
    [ValidateRange(5, 300)][int]$HoldSeconds = 20,
    # Measure only: write the pack into -WorkDir, never into the checkout.
    [switch]$MeasureOnly,
    [switch]$Verify,
    # Skip the warm run and build; verify the pack already at -Output.
    [switch]$VerifyOnly,
    [string]$VerifyMission = '',
    [ValidateRange(0, 180)][int]$LockWaitMinutes = 45,
    # Allow an existing campaignReimagined_debug.cfg (CR #802); default refuses.
    [switch]$AllowDebugCfg
)
$ErrorActionPreference = 'Stop'

# Paths are computed here, not in parameter defaults.
$repo = Split-Path -Parent $PSScriptRoot
if (-not $GameRoot) { $GameRoot = 'C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux' }
$GameRoot = (Resolve-Path -LiteralPath $GameRoot).Path.TrimEnd('\')
if (-not $Output) { $Output = Join-Path $repo 'resources\renderer\enhanced\openshim_dxbc_seed.pack' }
$Output = [IO.Path]::GetFullPath($Output)
if (-not $WorkDir) { $WorkDir = Join-Path ([IO.Path]::GetTempPath()) ("openshim-seedpack-" + (Get-Date -Format 'yyyyMMdd_HHmmss')) }
$WorkDir = [IO.Path]::GetFullPath($WorkDir)
if ($WorkDir.StartsWith($GameRoot + '\', [StringComparison]::OrdinalIgnoreCase)) { throw 'WorkDir must be outside the game folder' }
if (Test-Path -LiteralPath $WorkDir) { throw "WorkDir $WorkDir exists; use a new one" }
$modeStress = Join-Path $repo 'reverse_engineering\Run-BZRModeStress.ps1'
$builder = Join-Path $repo 'tools\build_dxbc_seed.py'
$crRoot = Join-Path $GameRoot 'mods\3686673790'
$cache = Join-Path $GameRoot 'openshim\cache\shaders'
$aside = "$cache.seedpack-aside"
$gamePack = Join-Path $GameRoot 'openshim\renderer\enhanced\openshim_dxbc_seed.pack'
$lock = Join-Path $GameRoot 'bzr_livetest.lock'
$saveRoot = Join-Path $GameRoot 'save'
New-Item -ItemType Directory -Path $WorkDir | Out-Null
$noteFile = Join-Path $WorkDir 'seedpack.log'

# Steam and GOG are separate installs and may run side by side: only a game from this
# root blocks the run. One whose path cannot be read counts, to stay safe.
function Get-RootGameCount {
    @(Get-Process -Name 'battlezone98redux' -ErrorAction SilentlyContinue |
        Where-Object { -not $_.Path -or $_.Path.StartsWith($GameRoot + '\', [StringComparison]::OrdinalIgnoreCase) }).Count
}

function Write-Note([string]$Text) {
    try { $line = "[{0}] {1}" -f (Get-Date -Format 'HH:mm:ss'), $Text; Write-Host $line; Add-Content -LiteralPath $noteFile -Value $line } catch { }
}

function Get-PackInfo([string]$Path) {
    $info = [pscustomobject]@{ Entries = 0; Bytes = 0; Keys = [Collections.Generic.HashSet[uint64]]::new() }
    if (-not (Test-Path -LiteralPath $Path)) { return $info }
    $b = [IO.File]::ReadAllBytes($Path)
    $info.Bytes = $b.Length
    if ($b.Length -lt 16 -or [Text.Encoding]::ASCII.GetString($b, 0, 8) -ne 'OSDXSEED') { throw "$Path is not a seed pack" }
    $info.Entries = [BitConverter]::ToUInt32($b, 12)
    $o = 16
    for ($i = 0; $i -lt $info.Entries -and $o + 4 -le $b.Length; $i++) {
        $size = [BitConverter]::ToUInt32($b, $o)
        if ($o + 4 + 16 -le $b.Length) { [void]$info.Keys.Add([BitConverter]::ToUInt64($b, $o + 4 + 8)) }
        $o += 4 + $size
    }
    $info
}

# CR campaign missions, in campaign order, from every mapType = "campaign" INI.
function Get-CrMissions {
    $list = [Collections.Generic.List[object]]::new()
    foreach ($ini in Get-ChildItem -LiteralPath $crRoot -Filter '*.ini' -File | Sort-Object Name) {
        $text = [IO.File]::ReadAllText($ini.FullName)
        if ($text -notmatch '(?m)^\s*mapType\s*=\s*"campaign"') { continue }
        $id = [regex]::Match($text, '(?m)^\s*campaignID\s*=\s*"([^"]+)"').Groups[1].Value
        if (-not $id) { continue }
        foreach ($m in [regex]::Matches($text, '(?m)^\s*missionBZN\s*=\s*"([^"]+)"')) {
            $list.Add([pscustomobject]@{ Mission = $m.Groups[1].Value; Campaign = $id; Ini = $ini.Name })
        }
    }
    $list
}

function Get-Manifest([string]$Dir) {
    $m = @{}
    if (Test-Path -LiteralPath $Dir) {
        foreach ($f in Get-ChildItem -LiteralPath $Dir -Recurse -File) {
            $m[[IO.Path]::GetRelativePath($Dir, $f.FullName)] = (Get-FileHash -LiteralPath $f.FullName).Hash
        }
    }
    $m
}

# Moves the real shader cache aside so the game starts cold.
function Enter-ColdCache {
    if (Test-Path -LiteralPath $aside) { throw "$aside exists (an earlier run did not restore it). Move it back to $cache by hand first." }
    $script:cacheManifest = Get-Manifest $cache
    if (Test-Path -LiteralPath $cache) { Move-Item -LiteralPath $cache -Destination $aside }
    $script:cacheAside = $true
    Write-Note ("shader cache moved aside ({0} files)" -f $script:cacheManifest.Count)
}

# Copies what the run wrote, then puts the real cache back and checks it.
function Exit-ColdCache([string]$KeepAs) {
    if (-not $script:cacheAside) { return }
    $dxbc = Join-Path $cache 'dxbc'
    if ($KeepAs -and (Test-Path -LiteralPath $dxbc)) {
        try {
            New-Item -ItemType Directory -Force -Path $KeepAs | Out-Null
            $files = @(Get-ChildItem -LiteralPath $dxbc -Filter '*.dxbc' -File)
            if ($files.Count) { Copy-Item -LiteralPath $files.FullName -Destination $KeepAs }  # keeps LastWriteTime
        } catch { Write-Note "could not keep the warm entries: $_" }
    }
    # Only the run's own cache is deleted, and only while the real one is still aside.
    if (Test-Path -LiteralPath $aside) {
        if (Test-Path -LiteralPath $cache) { Remove-Item -LiteralPath $cache -Recurse -Force }
        Move-Item -LiteralPath $aside -Destination $cache
    }
    $script:cacheAside = $false
    $now = Get-Manifest $cache
    $bad = @($script:cacheManifest.Keys | Where-Object { $now[$_] -ne $script:cacheManifest[$_] }) + @($now.Keys | Where-Object { -not $script:cacheManifest.ContainsKey($_) })
    if ($bad.Count) { throw "shader cache restore mismatch: $($bad.Count) file(s), e.g. $($bad[0])" }
    Write-Note ("shader cache restored and verified ({0} files)" -f $now.Count)
}

function Save-Snapshot([string]$Path) {
    $full = [IO.Path]::GetFullPath($Path)
    if ($script:snapshot.ContainsKey($full)) { return }
    $rel = [IO.Path]::GetRelativePath($GameRoot, $full)
    $bak = Join-Path (Join-Path $WorkDir 'backup') $rel
    $exists = Test-Path -LiteralPath $full -PathType Leaf
    if ($exists) {
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $bak) | Out-Null
        Copy-Item -LiteralPath $full -Destination $bak
    }
    $script:snapshot[$full] = [pscustomobject]@{ Path = $full; Rel = $rel; Backup = $bak; Existed = $exists
        Hash = $(if ($exists) { (Get-FileHash -LiteralPath $full).Hash } else { $null }) }
}

function Restore-Snapshot {
    $failed = 0
    foreach ($s in $script:snapshot.Values) {
        try {
            if ($s.Existed) {
                if ((Get-FileHash -LiteralPath $s.Path -ErrorAction SilentlyContinue).Hash -ne $s.Hash) { Copy-Item -LiteralPath $s.Backup -Destination $s.Path -Force }
                if ((Get-FileHash -LiteralPath $s.Path).Hash -ne $s.Hash) { throw 'hash mismatch after restore' }
            } elseif (Test-Path -LiteralPath $s.Path) {
                $dest = Join-Path (Join-Path $WorkDir 'leftover') $s.Rel
                New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dest) | Out-Null
                Move-Item -LiteralPath $s.Path -Destination $dest -Force
            }
        } catch { $failed++; Write-Note "RESTORE FAILED $($s.Rel): $_" }
    }
    # Saves the run created (autosave, campaign progress) leave the game folder.
    try {
        foreach ($f in @(Get-ChildItem -LiteralPath $saveRoot -File -Recurse -ErrorAction SilentlyContinue)) {
            if ($script:snapshot.ContainsKey([IO.Path]::GetFullPath($f.FullName))) { continue }
            $dest = Join-Path (Join-Path $WorkDir 'leftover') ([IO.Path]::GetRelativePath($GameRoot, $f.FullName))
            New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dest) | Out-Null
            Move-Item -LiteralPath $f.FullName -Destination $dest -Force
        }
    } catch { $failed++; Write-Note "RESTORE FAILED save folder: $_" }
    Write-Note ("restored {0} snapshotted file(s), {1} failure(s)" -f $script:snapshot.Count, $failed)
    $failed
}

# One mode-stress run under our lock. Returns the report folder.
function Invoke-WarmRun([string]$Name, [string[]]$PlanLines) {
    $report = Join-Path $WorkDir $Name
    $plan = Join-Path $WorkDir "$Name.plan"
    [IO.File]::WriteAllLines($plan, $PlanLines)
    Write-Note "$Name`: $(@($PlanLines | Where-Object { $_ -notmatch '^#' }).Count) steps"
    if ((Get-Content -LiteralPath $lock -Raw).Trim() -ne $token) { throw 'lost bzr_livetest.lock before launch' }
    $out = & pwsh -NoProfile -File $modeStress -GameRoot $GameRoot -PlanPath $plan -ReportDir $report -HeldLockToken $token -AllowRunning 2>&1
    $code = $LASTEXITCODE
    $out | Set-Content -LiteralPath (Join-Path $WorkDir "$Name.out.txt")
    $out | Select-Object -Last 12 | ForEach-Object { Write-Host "  $_" }
    Write-Note "$Name`: mode-stress exit $code (FAIL-LOG noise does not void a warm run; steps are checked below)"
    $report
}

function Get-RunLog([string]$Report, [string]$Pattern) {
    $file = Get-ChildItem -LiteralPath (Join-Path $Report 'logs') -File -ErrorAction SilentlyContinue | Where-Object Name -Match $Pattern | Select-Object -First 1
    if ($file) { [IO.File]::ReadAllLines($file.FullName) } else { @() }
}

# Fixture checks: background launch, every step began, CR content mounted.
function Test-WarmFixture([string]$Report, [int]$StepCount) {
    $problems = [Collections.Generic.List[string]]::new()
    $all = Get-ChildItem -LiteralPath (Join-Path $Report 'logs') -File -ErrorAction SilentlyContinue | ForEach-Object { [IO.File]::ReadAllText($_.FullName) }
    if (-not ($all -match '\[NOACTIVATE\]')) { $problems.Add('no [NOACTIVATE] line: not a background launch') }
    $shim = Get-RunLog $Report '^logs_openshim\.log$'
    $begun = @($shim | ForEach-Object { if ($_ -match '\[MODESTRESS\] step (\d+)/\d+ ') { [int]$Matches[1] } } | Sort-Object -Unique)
    if ($begun.Count -lt $StepCount) { $problems.Add("only $($begun.Count) of $StepCount steps began") }
    $fails = @($shim | Where-Object { $_ -match '\[MODESTRESS\] FAIL' })
    if ($fails.Count) { $problems.Add("driver: $(($fails[0] -replace '^.*\[MODESTRESS\] ', '').Trim())") }
    if (-not ($all -match 'mods\\3686673790')) { $problems.Add('no mods\3686673790 path in the logs: CR content did not load') }
    $problems
}

# Attributes each new entry to the step whose window it was written in.
function Get-StepAttribution([string]$Report, [string]$DxbcDir) {
    $starts = [ordered]@{}
    foreach ($line in Get-RunLog $Report '^logs_openshim\.log$') {
        if ($line -match '(\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d(?:\.\d+)?)Z.*\[MODESTRESS\] step (\d+)/\d+ (\S+) (\S+) ') {
            $i = [int]$Matches[2]
            if (-not $starts.Contains("$i")) {
                $starts["$i"] = [pscustomobject]@{ Step = $i; Kind = $Matches[3]; Arg = $Matches[4]
                    At = [datetime]::Parse($Matches[1], [Globalization.CultureInfo]::InvariantCulture, [Globalization.DateTimeStyles]'AdjustToUniversal, AssumeUniversal') }
            }
        }
    }
    $windows = @([pscustomobject]@{ Step = 0; Kind = 'startup'; Arg = 'main menu'; At = [datetime]::MinValue }) + @($starts.Values | Sort-Object Step)
    $rows = foreach ($w in $windows) { [pscustomobject]@{ Step = $w.Step; Kind = $w.Kind; Arg = $w.Arg; Entries = 0; Bytes = [long]0 } }
    foreach ($f in @(Get-ChildItem -LiteralPath $DxbcDir -Filter '*.dxbc' -File -ErrorAction SilentlyContinue)) {
        $t = $f.LastWriteTimeUtc
        $idx = 0
        for ($k = 0; $k -lt $windows.Count; $k++) { if ($windows[$k].At -le $t) { $idx = $k } }
        $rows[$idx].Entries++; $rows[$idx].Bytes += $f.Length
    }
    $rows
}

# --- Preconditions (nothing touched yet) -------------------------------------
if (-not $AllowDebugCfg -and $env:BZR_ALLOW_DEBUG_CFG -ne '1') {
    $strayDebugCfg = Join-Path $GameRoot 'campaignReimagined_debug.cfg'
    if (Test-Path -LiteralPath $strayDebugCfg) {
        $preview = ''
        try { $preview = (Get-Content -LiteralPath $strayDebugCfg -Raw -ErrorAction SilentlyContinue).Trim() } catch { }
        throw "Refusing to start: stray debug-start config found at '$strayDebugCfg' ($preview). Delete it first, or pass -AllowDebugCfg."
    }
}
foreach ($v in 'BZR_ALLOW_FOREGROUND_LAUNCH', 'BZR_ALLOW_LAUNCH_WHILE_BUSY', 'BZR_LAUNCH_LOCK_HELD') { [Environment]::SetEnvironmentVariable($v, $null) }
$env:OPENSHIM_NEVER_ACTIVATE = '1'
$env:OPENSHIM_NEVER_CAPTURE_MOUSE = '1'
if (-not (Test-Path -LiteralPath $crRoot)) { throw "Campaign Reimagined is not installed at $crRoot" }
$crAll = @(Get-CrMissions)
if (-not $crAll.Count) { throw "no mapType = ""campaign"" INI with missionBZN entries in $crRoot" }
$missionList = @($Missions | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$selected = if ($missionList.Count) {
    @(foreach ($m in $missionList) { $hit = $crAll | Where-Object Mission -ieq $m | Select-Object -First 1; if (-not $hit) { throw "$m is not a CR campaign mission" }; $hit })
} else { $crAll }
if ($Dll) {
    $Dll = (Resolve-Path -LiteralPath $Dll).Path
    $patchesJson = Join-Path $repo 'scripts\patches.json'
}
# Keys hash the shader source, so the game's renderer resources must be this checkout's.
$resSrc = Join-Path $repo 'resources\renderer'
function Get-ResourceDrift { @(foreach ($f in Get-ChildItem -LiteralPath $resSrc -Recurse -File) {
    $rel = [IO.Path]::GetRelativePath($resSrc, $f.FullName)
    if ($f.Name -ieq 'openshim_dxbc_seed.pack') { continue }
    $t = Join-Path (Join-Path $GameRoot 'openshim\renderer') $rel
    if (-not (Test-Path -LiteralPath $t) -or (Get-FileHash -LiteralPath $t).Hash -ne (Get-FileHash -LiteralPath $f.FullName).Hash) { $rel }
}) }
$resBad = Get-ResourceDrift
if ($resBad.Count) { throw "The game's openshim\renderer differs from this checkout in $($resBad.Count) file(s) (e.g. $($resBad[0])); deploy the renderer resources first." }
$before = Get-PackInfo $Output
Write-Note ("pack before: {0} entries, {1:N0} bytes ({2})" -f $before.Entries, $before.Bytes, $Output)
Write-Note ("CR missions: {0} of {1} ({2})" -f $selected.Count, $crAll.Count, (($selected | Group-Object Campaign | ForEach-Object { "$($_.Name) $($_.Count)" }) -join ', '))

# --- Lock --------------------------------------------------------------------
$deadline = (Get-Date).AddMinutes($LockWaitMinutes)
$token = "Build-DxbcSeedPack.ps1 pid=$PID started=$(Get-Date -Format o)"
while ($true) {
    try {
        $fs = [IO.File]::Open($lock, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
        try { $bytes = [Text.Encoding]::UTF8.GetBytes($token); $fs.Write($bytes, 0, $bytes.Length) }
        catch { $fs.Dispose(); Remove-Item -LiteralPath $lock -Force -ErrorAction SilentlyContinue; throw }
        finally { $fs.Dispose() }
        break
    } catch [IO.IOException] {
        if ((Get-Date) -ge $deadline) { throw "bzr_livetest.lock still held after $LockWaitMinutes min: $((Get-Content -LiteralPath $lock -Raw -ErrorAction SilentlyContinue))" }
        Write-Note "waiting for bzr_livetest.lock: $((Get-Content -LiteralPath $lock -Raw -ErrorAction SilentlyContinue))"
        Start-Sleep -Seconds 20
    }
}

$script:snapshot = [Collections.Generic.Dictionary[string, object]]::new([StringComparer]::OrdinalIgnoreCase)
$script:cacheAside = $false
$failure = $null
$restoreFailures = 0
try {
    if ((Get-RootGameCount)) { throw 'a Battlezone process is running' }
    if (@(Get-ResourceDrift).Count) { throw "openshim\renderer changed after the precheck (another session deployed?)" }
    $stale = @(Get-ChildItem -LiteralPath $GameRoot -Recurse -Depth 2 -File -Filter '*.modestress-bak' -ErrorAction SilentlyContinue)
    if ($stale.Count) { throw "stale mode-stress backup(s) from an earlier run: $($stale.FullName -join ', ')" }
    foreach ($rel in 'plugins\openshim.dll', 'mods\3686673790\openshim.dll', 'openshim\patches.json', 'openshim\openshim.ini',
        'openshim\renderer\enhanced\openshim_dxbc_seed.pack', 'openshim_community.key', 'multi.ini', 'ogre.cfg', 'modEnabled.dat',
        'career_stats.cfg', 'campaignReimagined_settings.cfg') { Save-Snapshot (Join-Path $GameRoot $rel) }
    foreach ($f in @(Get-ChildItem -LiteralPath $saveRoot -File -Recurse -ErrorAction SilentlyContinue)) { Save-Snapshot $f.FullName }
    if ($Dll) {
        foreach ($rel in 'plugins\openshim.dll', 'mods\3686673790\openshim.dll') {
            $t = Join-Path $GameRoot $rel
            if (Test-Path -LiteralPath $t) { Copy-Item -LiteralPath $Dll -Destination $t -Force }
        }
        Copy-Item -LiteralPath $patchesJson -Destination (Join-Path $GameRoot 'openshim\patches.json') -Force
        Write-Note "deployed $Dll and scripts\patches.json"
    }
    $shim = Get-Item -LiteralPath (Join-Path $GameRoot 'plugins\openshim.dll')
    Write-Note ("openshim.dll {0} sha256 {1}" -f $shim.VersionInfo.FileVersion, (Get-FileHash -LiteralPath $shim.FullName).Hash.Substring(0, 16))
    $terrain = @(Select-String -LiteralPath (Join-Path $GameRoot 'openshim\openshim.ini') -Pattern '^\s*(Renderer|RenderProfile|TerrainHdEnabled|TerrainMicroRelief|TerrainTessellation\w*)\s*=' | ForEach-Object { $_.Line.Trim() })
    Write-Note "settings: $($terrain -join '; ')"

    if ($VerifyOnly) {
        $built = $Output
        $after = $before
        Write-Note "verify only: testing the existing pack $Output"
    } else {
    # --- Warm run --------------------------------------------------------------
    $plan = @('# generated by tools/Build-DxbcSeedPack.ps1', 'shell 5', "ia $IaMap $HoldSeconds", 'shell 3', "mp_host $MpMap $HoldSeconds")
    foreach ($m in $selected) { $plan += "mission $($m.Mission) $HoldSeconds $($m.Campaign)" }
    $plan += 'shell 3'
    $stepCount = @($plan | Where-Object { $_ -notmatch '^#' }).Count
    # A shader found in the installed pack is not compiled, so it never reaches the cache
    # folder and the new pack would miss it. The snapshot puts the pack back.
    if (Test-Path -LiteralPath $gamePack) { Remove-Item -LiteralPath $gamePack -Force; Write-Note 'installed seed pack set aside for the warm run' }
    Enter-ColdCache
    $warmDir = Join-Path $WorkDir 'warm-dxbc'
    $report = $null
    try { $report = Invoke-WarmRun 'warm' $plan } finally { Exit-ColdCache $warmDir }
    $problems = @(Test-WarmFixture $report $stepCount)
    $rows = @(Get-StepAttribution $report $warmDir)
    $rows | Export-Csv -LiteralPath (Join-Path $WorkDir 'per-step.csv') -NoTypeInformation
    Write-Host ''
    Write-Host ('{0,4} {1,-8} {2,-16} {3,8} {4,14}' -f 'step', 'kind', 'arg', 'entries', 'bytes')
    foreach ($r in $rows) { Write-Host ('{0,4} {1,-8} {2,-16} {3,8} {4,14:N0}' -f $r.Step, $r.Kind, $r.Arg, $r.Entries, $r.Bytes) }
    $missionRows = @($rows | Where-Object Kind -eq 'mission')
    if ($missionRows.Count) {
        $m = $missionRows | Measure-Object Entries, Bytes -Sum
        Write-Note ("CR missions: {0} entries, {1:N0} bytes over {2} step(s)" -f $m[0].Sum, $m[1].Sum, $missionRows.Count)
    }
    if ($problems.Count) { throw "warm run fixture failure: $($problems -join '; ')" }

    $built = Join-Path $WorkDir 'openshim_dxbc_seed.pack'
    & python $builder $warmDir $built | ForEach-Object { Write-Note "build_dxbc_seed: $_" }
    if ($LASTEXITCODE -ne 0) { throw 'build_dxbc_seed.py failed' }
    $after = Get-PackInfo $built
    $kept = @($before.Keys | Where-Object { $after.Keys.Contains($_) }).Count
    Write-Note ("pack after:  {0} entries, {1:N0} bytes ({2:+#,0;-#,0;0} bytes); {3} of the old {4} entries still produced" -f $after.Entries, $after.Bytes, ($after.Bytes - $before.Bytes), $kept, $before.Entries)
    if (-not $MeasureOnly) { Copy-Item -LiteralPath $built -Destination $Output -Force; Write-Note "wrote $Output" }
    }

    # --- Verify: cold cache + new seed ----------------------------------------
    if ($Verify -or $VerifyOnly) {
        $vm = if ($VerifyMission) { $crAll | Where-Object Mission -ieq $VerifyMission | Select-Object -First 1 } else { $selected[0] }
        if (-not $vm) { throw "$VerifyMission is not a CR campaign mission" }
        Copy-Item -LiteralPath $built -Destination $gamePack -Force
        Enter-ColdCache
        $verifyDir = Join-Path $WorkDir 'verify-dxbc'
        $vreport = $null
        try { $vreport = Invoke-WarmRun 'verify' @('shell 5', "mission $($vm.Mission) $HoldSeconds $($vm.Campaign)", 'shell 3') } finally { Exit-ColdCache $verifyDir }
        $vproblems = @(Test-WarmFixture $vreport 3)
        $keys = @(Get-ChildItem -LiteralPath $verifyDir -Filter '*.dxbc' -File -ErrorAction SilentlyContinue | ForEach-Object { [Convert]::ToUInt64($_.BaseName, 16) })
        $fromSeed = @($keys | Where-Object { $after.Keys.Contains($_) }).Count
        $summary = @(Get-RunLog $vreport '^logs_openshim\.log$' | Where-Object { $_ -match '\[DXBC\] (compiles=|seed pack)' })
        foreach ($l in $summary | Select-Object -Last 3) { Write-Note ("verify log: " + ($l -replace '^.*\[DXBC\] ', '[DXBC] ')) }
        Write-Note ("verify {0}: {1} entries needed, {2} from the seed, {3} compiled" -f $vm.Mission, $keys.Count, $fromSeed, ($keys.Count - $fromSeed))
        if ($vproblems.Count) { throw "verify run fixture failure: $($vproblems -join '; ')" }
    }
} catch {
    $failure = $_.ToString()
    Write-Note "FAILED: $failure"
} finally {
  if ((Get-RootGameCount)) {
    $restoreFailures++
    Write-Note "a Battlezone process is still running: nothing restored, lock kept. Close it, then restore by hand from $WorkDir\backup (and move $aside back to $cache if present)."
  } else {
    try { Exit-ColdCache $null } catch { $restoreFailures++; Write-Note "RESTORE FAILED shader cache: $_ (the real cache is at $aside)" }
    try { $restoreFailures += Restore-Snapshot } catch { $restoreFailures++; Write-Note "RESTORE FAILED: $_" }
    try { if ((Get-Content -LiteralPath $lock -Raw).Trim() -eq $token) { Remove-Item -LiteralPath $lock -Force } } catch { Write-Note "could not remove the lock: $_" }
  }
    Write-Note "evidence: $WorkDir"
}
if ($failure -or $restoreFailures) { exit 1 }
exit 0
