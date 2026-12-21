# Unattended mode-transition stress for release qualification
# (Docs/RELEASE_QUALIFICATION.md, "Mode-transition stress (unattended)").
#
# Launches ONE game with OPENSHIM_MODE_STRESS_PLAN set. The native driver
# (src/patches/mode_stress_driver.cpp) chains the plan's missions and Instant
# Action loads through the stock shell paths, returning to the main menu
# between steps, then exits through the main menu exit button. This script
# only watches: no SendInput, no focus changes, no clicks, so it runs with
# Windows locked. It records whether the workstation was locked (LogonUI.exe).
#
# The run as a whole also fails as FAIL-PATCH when the patcher logged a
# [PATCH-STATUS] state=failed line (an expected patch site did not apply) or
# logged none at all (fail closed).
#
# It fails as FAIL-FLAME when an engine-flame [FLAME-CHECK] line reports
# result=FAIL (a faction flame drew a sprite other than its colour's, e.g. a
# stale sprite-table handle, #1120/#1124) or the check was unavailable, and
# fails closed when mission/ia steps ran but no [FLAME-CHECK] line appeared.
# The script turns faction jet flames on for the game it launches
# (OPENSHIM_FACTION_JET_FLAMES=1); the shim asserts whenever
# OPENSHIM_MODE_STRESS_PLAN is set. It fails as FAIL-DLL when
# plugins\openshim.dll changed while the game ran (sampled every 10 s;
# CR's suite updater copying its bundled DLL over it a second after exit is
# not counted, and the cleanup restore undoes it) or openshim.log has no
# "[BUILD] OpenShim version=" line (a DLL older than this check ran).
#
# It fails as FAIL-FIXTURE when the test content is broken: before launch, a
# plan map is not found in the install (loose file, Steam Workshop folder or a
# root .zfs name entry); during the run, a log line matches "Could not load" or
# "No Lua script" (the game would otherwise sit on a modal dialog until the
# overall timeout), which stops the run at once. While the run goes, flagged
# lines that are not allowlisted noise are echoed as [LIVE] the first time
# they appear, so whoever watches the output sees them within seconds.
#
# A luacheck step (plan: luacheck <file.bzn> <seconds> <tag>) is an Instant
# Action load of a check mission whose own Lua prints "[<tag>] ... PASS" lines
# (for example an EXU tests/runtime script). It fails as FAIL-CHECK when no
# such line falls inside the step's window in any log the run wrote; a FAIL,
# assert or Lua error line in it already fails the step as FAIL-LOG (#1316).
#
# Per step it reports PASS, FAIL (driver FAIL line or missing markers), FAIL-CHECK, FAIL-LEAK (a mission step in a non-cr_* campaign
# built resources from the CR Workshop folder, Get-CrLeakLines), FAIL-CRASH (new crash dump or
# the process died), FAIL-STALL (a main-loop stall of -StallFailSeconds or
# more) or FAIL-LOG. FAIL-LOG means a line in ANY log the run wrote (OpenShim,
# stock BZLogger, the Ogre log, EXU, first-chance crash log, mod logs) matched
# the error/exception/fail/assert/warning patterns below and is not in
# mode_stress_known_log_noise.txt. Each log's size and head are snapshotted
# before launch, only content the run added is scanned, and each line is
# attributed to the step whose [MODESTRESS] window holds its timestamp. Hits
# are de-duplicated with counts; allowlisted hits are printed separately with
# counts, so nothing is hidden.
#
# Safety (AGENT_TOOLING.md): takes <game>\bzr_livetest.lock (stops if it
# exists), then Assert-BZRSafeToLaunch, and only then rewrites ogre.cfg
# (windowed, -Renderer) behind the harness backup, restored in finally. One
# game, never force-killed: the overall timeout closes it with WM_CLOSE
# through Stop-BZRGame.
#
# mp_host steps host a one-player LAN game inside the same game process
# (OpenShim's in-process no-sign-in LAN host; no second client, no helper
# process). For a plan with mp_host the script also sets
# OPENSHIM_DISABLE_SYNC_JOIN_DEFAULT_ON=1, multi.ini [multi] syncJoin=0
# (stock refuses a one-player launch with Sync Join on: CanLaunchGame
# FUN_00573d00 lines 51-56) and openshim.ini [Network] NoAuthLan=1, and
# restores both files in finally (the driver also writes the LAN server
# selection into openshim.ini).
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File reverse_engineering\Run-BZRModeStress.ps1
#   ... -Renderer DX9 -PlanPath my.plan
#   ... -AnalyzeOnly <report dir>     # re-score a finished run (after editing the allowlist)
#
# Exit code 0 = every step PASS and nothing outside the steps failed;
# 1 = anything else.
param(
    [string]$GameRoot = 'C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux',
    [string]$PlanPath = '',
    [ValidateSet('DX11', 'DX9')][string]$Renderer = 'DX11',
    # 0 = derive from the plan (load steps get 180 s each on top of their hold).
    [ValidateRange(0, 720)][int]$TimeoutMinutes = 0,
    # Passed through as OPENSHIM_FRAME_CAPTURE (frame numbers, AGENT_TOOLING.md);
    # new openshim_frame_*.png files are moved into the report.
    [string]$FrameCapture = '',
    [string]$NoisePath = '',
    [string]$ReportDir = '',
    [ValidateRange(5, 600)][int]$HeartbeatGapSeconds = 30,
    [ValidateRange(3, 600)][int]$StallFailSeconds = 30,
    [string]$AnalyzeOnly = '',
    # A caller that already holds bzr_livetest.lock (tools/Build-DxbcSeedPack.ps1)
    # passes the lock file's exact contents: the run then uses that lock instead
    # of taking one, and leaves it in place for the caller to remove.
    [string]$HeldLockToken = '',
    # Steam and GOG are separate installs: with -AllowRunning a game running from
    # the OTHER install does not block this run. A game from this -GameRoot always does.
    [switch]$AllowRunning,
    # An ini file whose [section] keys are written into openshim.ini for the run, so
    # features that are off by default are stressed too (mode_stress_features.ini).
    # The player's file is put back afterwards.
    [string]$IniOverlay = '',
    # Mission script that stands in for addon\lcbench\lcbench.lua during the run
    # (a luacheck or ia step on lcbench.bzn then runs it). Restored afterwards.
    [string]$MissionLua = '',
    # Cross-launch quick save tests (#1666): QuickSaveIn is put in place as
    # Save\quick.sav before launch (for a qload in a fresh process);
    # QuickSaveOut receives the quick.sav this run wrote. The player's own
    # quick.sav is still put back afterwards.
    [string]$QuickSaveIn = '',
    [string]$QuickSaveOut = '',
    # Allow an existing campaignReimagined_debug.cfg (CR #802); default refuses.
    [switch]$AllowDebugCfg
)
$ErrorActionPreference = 'Stop'
# No Set-StrictMode: BZRHarness.ps1 is dot-sourced into this scope (see its header).

if (-not $AnalyzeOnly -and -not $AllowDebugCfg -and $env:BZR_ALLOW_DEBUG_CFG -ne '1') {
    $strayDebugCfg = Join-Path $GameRoot 'campaignReimagined_debug.cfg'
    if (Test-Path -LiteralPath $strayDebugCfg) {
        $preview = ''
        try { $preview = (Get-Content -LiteralPath $strayDebugCfg -Raw -ErrorAction SilentlyContinue).Trim() } catch { }
        throw "Refusing to start: stray debug-start config found at '$strayDebugCfg' ($preview). Delete it first, or pass -AllowDebugCfg."
    }
}

if (-not $PlanPath) { $PlanPath = Join-Path $PSScriptRoot 'mode_stress_default.plan' }
if (-not $NoisePath) { $NoisePath = Join-Path $PSScriptRoot 'mode_stress_known_log_noise.txt' }

# --- Log scanning rules ------------------------------------------------------------
# Lines that are flagged. Case-insensitive. OpenShim [WARN]/[ERROR] levels count.
$script:FlagPattern = [regex]::new(
    '\berror|exception|\bfail|assert|\bfatal\b|access violation|first-chance|\bcrash|stack traceback|' +
    'attempt to (index|call|compare|perform|concatenate|arith)|\bunhandled\b|\babort|DXGI_ERROR|' +
    'device (removed|hung|reset)|-200527052[0-9]|out of memory|\[WARN\]|\[GPUWATCH\] stall|\bwarning\b',
    'IgnoreCase, Compiled')
# Handled as markers, stall episodes or the patchSites section, not as log findings.
$script:SkipPattern = [regex]::new('\[MODESTRESS\]|\[SOAK\] (heartbeat|main-loop)|\[PATCH-STATUS\]|\[FLAME-CHECK\]', 'Compiled')
# The test content itself is broken (missing map, terrain or mission Lua): the
# game would sit on a modal dialog until the overall timeout, so the live loop
# stops the run at the first such line and reports FAIL-FIXTURE.
# Resolver lines are excluded: the CurrentTrnName identity text in patches.json
# quotes "Could not load terrain %s" and is logged on every start.
$script:FixturePattern = [regex]::new('^(?!.*(\[RESOLVE\]|identity=)).*(Could not load|No Lua script)', 'IgnoreCase, Compiled')
# Stock multiplayer maps ship no mission Lua, so "No Lua script" for an mp_host
# map, or for a stock mult* map loaded as an ia step (OpenShim skirmish,
# src/patches/skirmish.cpp), is the normal state of the content, not a broken fixture.
function Test-FixtureLine([string]$Line, $Steps) {
    if (-not $script:FixturePattern.IsMatch($Line)) { return $false }
    if ($Line -match 'No Lua script "([^"]+)\.lua"') {
        $stem = $Matches[1]
        if (@($Steps | Where-Object { ($_.kind -eq 'mp_host' -or ($_.kind -eq 'ia' -and $stem -match '^mult')) -and [IO.Path]::GetFileNameWithoutExtension($_.arg) -ieq $stem }).Count) { return $false }
    }
    return $true
}
$script:TsIso = [regex]::new('(\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d(?:\.\d+)?)Z', 'Compiled')
$script:TsLocal = [regex]::new('^\[?(?:[A-Z-]+\] )?(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d(?:\.\d+)?)', 'Compiled')
$script:TsClock = [regex]::new('^(\d\d):(\d\d):(\d\d):', 'Compiled')

function Get-ModeStressPlan([string]$Path) {
    $steps = @(); $loops = 1
    $n = 0
    foreach ($raw in [IO.File]::ReadAllLines($Path)) {
        $n++
        $line = ($raw -replace '#.*$', '').Trim()
        if (-not $line) { continue }
        $tok = @($line -split '\s+')
        switch ($tok[0]) {
            'loop' { $loops = [int]$tok[1] }
            { $_ -in @('shell', 'qsave', 'qload') } {
                $steps += [pscustomobject]@{ kind = $tok[0]; arg = '-'; seconds = [int]$tok[1] }
            }
            # display <cycles>: two Alt+Enter posts per cycle, about 3 s each.
            'display' {
                $steps += [pscustomobject]@{ kind = 'display'; arg = '-'; seconds = 6 * [int]$tok[1] }
            }
            { $_ -in @('mission', 'ia', 'mp_host', 'ui') } {
                $campaign = if ($tok[0] -eq 'mission' -and $tok.Count -ge 4) { $tok[3] } else { '' }
                $steps += [pscustomobject]@{ kind = $tok[0]; arg = $tok[1]; seconds = [int]$tok[2]; campaign = $campaign }
            }
            'luacheck' {
                # The driver parses this as an ia step; the tag is the runner's to check.
                if ($tok.Count -ne 4 -or $tok[3] -notmatch '^[A-Za-z0-9_-]{1,31}$') { throw "Plan line ${n}: luacheck takes <file.bzn> <seconds> <tag>" }
                $steps += [pscustomobject]@{ kind = 'luacheck'; arg = $tok[1]; seconds = [int]$tok[2]; tag = $tok[3] }
            }
            default { throw "Plan line ${n}: unknown step '$($tok[0])' (the driver would refuse it too)" }
        }
    }
    if (-not $steps.Count) { throw "Plan $Path has no steps" }
    $all = @()
    for ($p = 0; $p -lt $loops; $p++) { $all += $steps }
    return $all
}

# Pre-launch fixture check: is a plan's map anywhere the game could load it from?
# Loose files under the install (addon\, mods\), Steam's Workshop folder for the
# game, or a name entry in a root .zfs archive (stock maps live in bzone.zfs).
# A name match only, not a load test: the live FixturePattern abort covers the rest.
# The index (every .bzn name found) is built once per run. A .zfs token can carry a
# stray leading byte from the directory entry, so a token ending in the name counts.
$script:MapIndex = $null
function Test-ModeStressMapPresent([string]$Root, [string]$Name) {
    if ($null -eq $script:MapIndex) {
        $set = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
        $roots = @($Root)
        $ws = Join-Path $Root '..\..\workshop\content\301650'
        if (Test-Path -LiteralPath $ws) { $roots += (Resolve-Path -LiteralPath $ws).Path }
        foreach ($r in $roots) {
            foreach ($f in @(Get-ChildItem -LiteralPath $r -Recurse -File -Filter '*.bzn' -ErrorAction SilentlyContinue)) { [void]$set.Add($f.Name) }
        }
        foreach ($z in @(Get-ChildItem -LiteralPath $Root -File -Filter '*.zfs' -ErrorAction SilentlyContinue)) {
            $text = [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes($z.FullName))
            $i = $text.IndexOf('.bzn', [StringComparison]::OrdinalIgnoreCase)
            while ($i -ge 0) {
                $s = $i
                while ($s -gt 0 -and ($i - $s) -lt 64 -and ([char]::IsLetterOrDigit($text[$s - 1]) -or $text[$s - 1] -in '_', '-')) { $s-- }
                if ($s -lt $i) { [void]$set.Add($text.Substring($s, $i - $s + 4)) }
                $i = $text.IndexOf('.bzn', $i + 4, [StringComparison]::OrdinalIgnoreCase)
            }
            $text = $null
        }
        $script:MapIndex = $set
    }
    if ($script:MapIndex.Contains($Name)) { return $true }
    foreach ($n in $script:MapIndex) { if ($n.EndsWith('' + $Name, [StringComparison]::OrdinalIgnoreCase) -or $n.EndsWith('/' + $Name, [StringComparison]::OrdinalIgnoreCase)) { return $true } }
    return $false
}

function Read-NoiseRules([string]$Path) {
    $rules = @()
    if (-not (Test-Path -LiteralPath $Path)) { return , $rules }
    $n = 0
    foreach ($raw in [IO.File]::ReadAllLines($Path)) {
        $n++
        $line = $raw.Trim()
        if (-not $line -or $line.StartsWith('#')) { continue }
        $parts = $line -split ' :: ', 2
        if ($parts.Count -ne 2) { throw "${Path}:${n}: expected '<log glob> :: <regex>'" }
        $rules += [pscustomobject]@{
            id = "line $n"; log = $parts[0].Trim(); text = $parts[1]
            regex = [regex]::new($parts[1], 'IgnoreCase')
        }
    }
    return , $rules
}

# Readable while the game holds the file open for writing.
function Read-FileBytes([string]$Path, [long]$Offset, [int]$MaxBytes = [int]::MaxValue) {
    $fs = [IO.File]::Open($Path, 'Open', 'Read', 'ReadWrite, Delete')
    try {
        $len = $fs.Length
        if ($Offset -ge $len) { return , [byte[]]@() }
        $count = [int][Math]::Min([long]$MaxBytes, $len - $Offset)
        $buf = New-Object byte[] $count
        [void]$fs.Seek($Offset, 'Begin')
        $read = 0
        while ($read -lt $count) {
            $r = $fs.Read($buf, $read, $count - $read)
            if ($r -le 0) { break }
            $read += $r
        }
        if ($read -lt $count) { $buf = $buf[0..($read - 1)] }
        return , $buf
    } finally { $fs.Dispose() }
}

function Get-LogCandidates([string]$Root) {
    $logs = Join-Path $Root 'logs'
    $files = @()
    if (Test-Path -LiteralPath $logs) {
        $files += @(Get-ChildItem -LiteralPath $logs -File | Where-Object {
            $_.Extension -in @('.log', '.txt') -and $_.Name -notmatch '\.prev\.' })
    }
    foreach ($n in @('BZLogger.txt', 'BZOgreLogfile.log')) {
        $p = Join-Path $Root $n
        if (Test-Path -LiteralPath $p) { $files += Get-Item -LiteralPath $p }
    }
    return , $files
}

function Get-LogSnapshot([string]$Root) {
    $snap = @{}
    foreach ($f in (Get-LogCandidates $Root)) {
        $head = Read-FileBytes $f.FullName 0 256
        $snap[$f.FullName] = [pscustomobject]@{ length = $f.Length; head = [Convert]::ToBase64String($head) }
    }
    return $snap
}

# Offset where this run's content starts: 0 for a file that is new or was
# rewritten (rotated at launch), else the length seen before launch.
function Get-NewContentStart([string]$Path, $Snap) {
    if (-not $Snap.ContainsKey($Path)) { return 0 }
    $old = $Snap[$Path]
    $len = (Get-Item -LiteralPath $Path).Length
    if ($len -lt $old.length) { return 0 }
    $headNow = [Convert]::ToBase64String((Read-FileBytes $Path 0 256))
    $oldHead = [Convert]::FromBase64String($old.head)
    $nowHead = [Convert]::FromBase64String($headNow)
    $n = [Math]::Min($oldHead.Length, $nowHead.Length)
    for ($i = 0; $i -lt $n; $i++) { if ($oldHead[$i] -ne $nowHead[$i]) { return 0 } }
    return $old.length
}

function Get-LogLabel([string]$Root, [string]$Path) {
    $rel = $Path.Substring($Root.TrimEnd('\').Length).TrimStart('\')
    return ($rel -replace '[\\/]', '_')
}

function ConvertTo-LineTime([string]$Line, [datetime]$RunStartLocal) {
    $m = $script:TsIso.Match($Line)
    if ($m.Success -and $m.Index -lt 4) {
        return [datetime]::Parse($m.Groups[1].Value, [Globalization.CultureInfo]::InvariantCulture,
            [Globalization.DateTimeStyles]'AdjustToUniversal, AssumeUniversal')
    }
    $m = $script:TsLocal.Match($Line)
    if ($m.Success) {
        $t = [datetime]::Parse($m.Groups[1].Value, [Globalization.CultureInfo]::InvariantCulture,
            [Globalization.DateTimeStyles]::AssumeLocal)
        return $t.ToUniversalTime()
    }
    $m = $script:TsClock.Match($Line)
    if ($m.Success) {
        $t = $RunStartLocal.Date.AddHours([int]$m.Groups[1].Value).AddMinutes([int]$m.Groups[2].Value).AddSeconds([int]$m.Groups[3].Value)
        if ($t -lt $RunStartLocal.AddHours(-1)) { $t = $t.AddDays(1) }  # ran past midnight
        return $t.ToUniversalTime()
    }
    return $null
}

function Get-NormalizedLine([string]$Line) {
    $s = $script:TsIso.Replace($Line, '')
    $s = $s -replace '^\[?(?:[A-Z-]+\] )?\d{4}-\d\d-\d\d \d\d:\d\d:\d\d(?:\.\d+)?\]?', ''
    $s = $s -replace '^\d\d:\d\d:\d\d:', ''
    $s = $s -replace '\[pid:\d+ tid:\d+\]', ''
    $s = $s -replace '0x[0-9A-Fa-f]+', '0x#'
    $s = $s -replace '\d+', '#'
    return $s.Trim()
}

# --- Run analysis ------------------------------------------------------------------
function Get-MarkerTimeline([string[]]$ShimLines) {
    $tl = [ordered]@{ planLoaded = $null; menu = $null; done = $null; exit = $null; shutdown = $null; fails = @();
        steps = @{}; heartbeats = @(); stalls = @(); listener = $false }
    $stepRx = [regex]'\[MODESTRESS\] step (\d+)/(\d+) (\S+) (\S+) (\S+)(.*)$'
    $openStall = $null
    foreach ($line in $ShimLines) {
        $tsm = $script:TsIso.Match($line)
        if (-not $tsm.Success) { continue }
        $t = [datetime]::Parse($tsm.Groups[1].Value, [Globalization.CultureInfo]::InvariantCulture,
            [Globalization.DateTimeStyles]'AdjustToUniversal, AssumeUniversal')
        if ($line -match '\[SOAK\] heartbeat') { $tl.heartbeats += $t; continue }
        if ($line -match '\[SOAK\] main-loop stalled ms=(\d+)') {
            $openStall = [pscustomobject]@{ start = $t.AddMilliseconds(-[double]$Matches[1]); ms = $null; resolved = $false }
            $tl.stalls += $openStall; continue
        }
        if ($line -match '\[SOAK\] main-loop resumed after ms=(\d+)') {
            if ($openStall) { $openStall.ms = [int]$Matches[1]; $openStall.resolved = $true; $openStall = $null }
            continue
        }
        if ($line -notmatch '\[MODESTRESS\]') { continue }
        $m = $stepRx.Match($line)
        if ($m.Success) {
            $i = [int]$m.Groups[1].Value
            if (-not $tl.steps.ContainsKey($i)) { $tl.steps[$i] = [ordered]@{ events = [ordered]@{}; detail = @() } }
            $what = $m.Groups[5].Value
            if (-not $tl.steps[$i].events.Contains($what)) { $tl.steps[$i].events[$what] = $t }
            continue
        }
        if ($line -match '\[MODESTRESS\] FAIL (.*)$') {
            $reason = $Matches[1]
            $si = if ($reason -match 'step=(\d+)/') { [int]$Matches[1] } else { 0 }
            $tl.fails += [pscustomobject]@{ time = $t; step = $si; reason = $reason }
        }
        elseif ($line -match '\[MODESTRESS\] plan loaded') { $tl.planLoaded = $t }
        elseif ($line -match '\[MODESTRESS\] main menu reached') { $tl.menu = $t }
        elseif ($line -match '\[MODESTRESS\] done') { $tl.done = $t }
        elseif ($line -match '\[MODESTRESS\] exit requested') { $tl.exit = $t }
        elseif ($line -match '\[MODESTRESS\] shutdown') { $tl.shutdown = $line }
        elseif ($line -match '\[MODESTRESS\] frame listener installed') { $tl.listener = $true }
    }
    return $tl
}

# Step index for a UTC time: the step whose begin is the latest at or before
# it; 0 = startup (before step 1); -1 = shutdown (after "done").
function Get-StepForTime($Timeline, [int]$StepCount, $Time) {
    if ($null -eq $Time) { return $null }
    if ($Timeline.done -and $Time -gt $Timeline.done) { return -1 }
    $best = 0
    for ($i = 1; $i -le $StepCount; $i++) {
        if (-not $Timeline.steps.ContainsKey($i)) { continue }
        $b = $Timeline.steps[$i].events['begin']
        if ($b -and $b -le $Time) { $best = $i }
    }
    return $best
}

function Invoke-LogScan([string]$Dir, $Segments, $Timeline, [int]$StepCount, $Rules, [datetime]$RunStartLocal) {
    $findings = @{}
    foreach ($seg in $Segments) {
        $lastTime = $null
        foreach ($line in [IO.File]::ReadAllLines((Join-Path $Dir $seg.file))) {
            $t = ConvertTo-LineTime $line $RunStartLocal
            if ($t) { $lastTime = $t }
            if ($script:SkipPattern.IsMatch($line) -or -not $script:FlagPattern.IsMatch($line)) { continue }
            $step = Get-StepForTime $Timeline $StepCount $lastTime
            if ($null -eq $step) { $step = 0 }
            $rule = $null
            foreach ($r in $Rules) {
                if ($seg.label -like $r.log -and $r.regex.IsMatch($line)) { $rule = $r; break }
            }
            $key = "$step|$($seg.label)|$(Get-NormalizedLine $line)"
            if (-not $findings.ContainsKey($key)) {
                $findings[$key] = [pscustomobject]@{
                    step = $step; log = $seg.label; count = 0; sample = $line.Trim()
                    allowlisted = [bool]$rule; rule = $(if ($rule) { $rule.id } else { $null })
                }
            }
            $findings[$key].count++
        }
    }
    return , @($findings.Values | Sort-Object step, log, sample)
}

# luacheck steps: "[<tag>] ... PASS" lines per step index, from every log
# segment, attributed by the same timestamps as the log scan.
function Get-CheckPassCounts([string]$Dir, $Segments, $Timeline, $Steps, [datetime]$RunStartLocal) {
    $counts = @{}
    $tags = @($Steps | Where-Object { $_.kind -eq 'luacheck' } | ForEach-Object { $_.tag } | Sort-Object -Unique)
    if (-not $tags.Count) { return $counts }
    $rx = [regex]::new('\[(' + (($tags | ForEach-Object { [regex]::Escape($_) }) -join '|') + ')\][^\r\n]*\bPASS(?![A-Za-z])')  # BZLogger can glue the next timestamp on: PASS2026-12-17
    foreach ($seg in $Segments) {
        $lastTime = $null
        foreach ($line in [IO.File]::ReadAllLines((Join-Path $Dir $seg.file))) {
            $t = ConvertTo-LineTime $line $RunStartLocal
            if ($t) { $lastTime = $t }
            $m = $rx.Match($line)
            if (-not $m.Success) { continue }
            $step = Get-StepForTime $Timeline $Steps.Count $lastTime
            if ($null -eq $step -or $step -lt 1) { continue }
            if ($Steps[$step - 1].kind -ne 'luacheck' -or $Steps[$step - 1].tag -cne $m.Groups[1].Value) { continue }
            $counts[$step] = 1 + $(if ($counts.ContainsKey($step)) { $counts[$step] } else { 0 })
        }
    }
    return $counts
}

# A mission step in a campaign that is not Campaign Reimagined's (campaign id not cr_*, e.g. the bundled
# "Battlezone: A Chronology", bzcmpgns) must never build its resources from the CR Workshop folder: the engine
# resolves a mission BZN by name across every mod folder, so a CR file with a stock name replaced the stock map
# (CR misn01.bzn bounced Chronology mission 1 to the menu). Returns the offending lines per step index.
function Get-CrLeakLines([string]$Dir, $Segments, $Timeline, $Steps, [datetime]$RunStartLocal) {
    $leaks = @{}
    if (-not @($Steps | Where-Object { $_.kind -eq 'mission' -and $_.campaign -and $_.campaign -notlike 'cr_*' }).Count) { return $leaks }
    $rx = [regex]::new('build\w*Resource for .*\\3686673790\\', 'IgnoreCase')
    foreach ($seg in $Segments) {
        $lastTime = $null
        foreach ($line in [IO.File]::ReadAllLines((Join-Path $Dir $seg.file))) {
            $t = ConvertTo-LineTime $line $RunStartLocal
            if ($t) { $lastTime = $t }
            if (-not $rx.IsMatch($line)) { continue }
            $step = Get-StepForTime $Timeline $Steps.Count $lastTime
            if ($null -eq $step -or $step -lt 1) { continue }
            $s = $Steps[$step - 1]
            if ($s.kind -ne 'mission' -or -not $s.campaign -or $s.campaign -like 'cr_*') { continue }
            if (-not $leaks.ContainsKey($step)) { $leaks[$step] = @() }
            $leaks[$step] += $line.Trim()
        }
    }
    return $leaks
}

function Get-StepName([int]$Index, $Steps) {
    if ($Index -eq 0) { return 'startup' }
    if ($Index -eq -1) { return 'shutdown' }
    $s = $Steps[$Index - 1]
    return "step $Index/$($Steps.Count) $($s.kind) $($s.arg)"
}

# D3D9 device loss in BZOgreLogfile.log without a later restore is a hard step
# failure: Ogre loops on lost-device recovery and stops rendering until exit (#1688).
function Get-UnrecoveredDeviceLosses([string]$Dir, $Segments, $Timeline, $Steps, [datetime]$RunStartLocal) {
    $losses = @()
    $ogreSegs = @($Segments | Where-Object { $_.label -like '*BZOgreLogfile.log' })
    if (-not $ogreSegs.Count) { return , $losses }
    $lostRx = [regex]::new('entered lost state', 'IgnoreCase')
    $restoredRx = [regex]::new('Direct3D Device successfully restored|DeviceRestored', 'IgnoreCase')
    foreach ($seg in $ogreSegs) {
        $lastTime = $null
        $openLoss = $null
        foreach ($line in [IO.File]::ReadAllLines((Join-Path $Dir $seg.file))) {
            $t = ConvertTo-LineTime $line $RunStartLocal
            if ($t) { $lastTime = $t }
            if ($restoredRx.IsMatch($line)) {
                $openLoss = $null
                continue
            }
            if ($lostRx.IsMatch($line)) {
                if ($null -eq $openLoss) {
                    $step = Get-StepForTime $Timeline $Steps.Count $lastTime
                    if ($null -eq $step) { $step = 0 }
                    $openLoss = [pscustomobject]@{
                        step = $step; log = $seg.label; count = 1; sample = $line.Trim()
                        timeUtc = $(if ($lastTime) { $lastTime.ToString('o') } else { $null })
                    }
                } else {
                    $openLoss.count++
                }
            }
        }
        if ($null -ne $openLoss) { $losses += $openLoss }
    }
    return , $losses
}

function Invoke-ModeStressAnalysis([string]$Dir) {
    $meta = Get-Content -LiteralPath (Join-Path $Dir 'run.json') -Raw | ConvertFrom-Json
    $steps = @(Get-ModeStressPlan (Join-Path $Dir 'plan.txt'))
    $rules = Read-NoiseRules $NoisePath
    $runStartLocal = [datetime]::Parse($meta.startedLocal, [Globalization.CultureInfo]::InvariantCulture)
    $segments = @($meta.segments | Where-Object { $_ })
    $shim = @($segments | Where-Object { $_.label -eq 'logs_openshim.log' })
    $shimLines = if ($shim.Count) { [IO.File]::ReadAllLines((Join-Path $Dir $shim[0].file)) } else { @() }
    $tl = Get-MarkerTimeline $shimLines
    $findings = Invoke-LogScan $Dir $segments $tl $steps.Count $rules $runStartLocal
    $checkPasses = Get-CheckPassCounts $Dir $segments $tl $steps $runStartLocal
    $crLeaks = Get-CrLeakLines $Dir $segments $tl $steps $runStartLocal
    $deviceLosses = Get-UnrecoveredDeviceLosses $Dir $segments $tl $steps $runStartLocal

    $crashes = @($meta.crashDumps | Where-Object { $_ } | ForEach-Object {
        $t = [datetime]::Parse($_.timeUtc, [Globalization.CultureInfo]::InvariantCulture,
            [Globalization.DateTimeStyles]'AdjustToUniversal, AssumeUniversal')
        [pscustomobject]@{ file = $_.file; step = (Get-StepForTime $tl $steps.Count $t) } })

    $gaps = @()
    for ($i = 1; $i -lt $tl.heartbeats.Count; $i++) {
        $g = ($tl.heartbeats[$i] - $tl.heartbeats[$i - 1]).TotalSeconds
        if ($g -gt $HeartbeatGapSeconds) {
            $gaps += [pscustomobject]@{ seconds = [Math]::Round($g, 1); step = (Get-StepForTime $tl $steps.Count $tl.heartbeats[$i - 1]) }
        }
    }
    $stalls = @($tl.stalls | ForEach-Object {
        [pscustomobject]@{ step = (Get-StepForTime $tl $steps.Count $_.start); ms = $_.ms; resolved = $_.resolved } })

    # [FLAME-CHECK]: once per ODF per mission. "unavailable" lines count as failures.
    $flameLines = @()
    foreach ($l in $shimLines) {
        if ($l -notmatch '\[FLAME-CHECK\]') { continue }
        $tsm = $script:TsIso.Match($l)
        $ft = if ($tsm.Success) { [datetime]::Parse($tsm.Groups[1].Value, [Globalization.CultureInfo]::InvariantCulture,
                [Globalization.DateTimeStyles]'AdjustToUniversal, AssumeUniversal') } else { $null }
        $fs = Get-StepForTime $tl $steps.Count $ft
        $flameLines += [pscustomobject]@{ step = $(if ($null -eq $fs) { 0 } else { $fs })
            ok = ($l -match 'result=ok\b'); line = ($l -replace '^.*\[FLAME-CHECK\]', '[FLAME-CHECK]').Trim() }
    }

    $results = @()
    for ($i = 1; $i -le $steps.Count; $i++) {
        $s = $steps[$i - 1]
        $ev = if ($tl.steps.ContainsKey($i)) { $tl.steps[$i].events } else { [ordered]@{} }
        $reasons = @()
        $status = 'PASS'
        # qsave/qload hold from "saved"/"reloaded" instead of "ready".
        $readyMarker = switch ($s.kind) { 'qsave' { 'saved' } 'qload' { 'reloaded' } default { 'ready' } }
        $fail = @($tl.fails | Where-Object { $_.step -eq $i })
        if ($fail.Count) { $status = 'FAIL'; $reasons += @($fail | ForEach-Object { $_.reason }) }
        elseif (-not $ev.Contains('begin')) { $status = 'NOT-RUN'; $reasons += 'no begin marker' }
        elseif (-not $ev.Contains('end')) { $status = 'FAIL'; $reasons += 'no end marker' }
        elseif (-not $ev.Contains($readyMarker)) { $status = 'FAIL'; $reasons += "no $readyMarker marker" }
        $checkPass = $null
        if ($s.kind -eq 'luacheck') {
            $checkPass = if ($checkPasses.ContainsKey($i)) { $checkPasses[$i] } else { 0 }
            if (-not $checkPass -and $status -eq 'PASS') { $status = 'FAIL-CHECK'; $reasons += "no [$($s.tag)] ... PASS line in the step" }
        }
        if ($crLeaks.ContainsKey($i)) {
            if ($status -eq 'PASS') { $status = 'FAIL-LEAK' }
            $reasons += @($crLeaks[$i] | Select-Object -First 3 | ForEach-Object { "CR folder used outside CR: $_" })
        }
        $stepCrash = @($crashes | Where-Object { $_.step -eq $i })
        if ($stepCrash.Count) { $status = 'FAIL-CRASH'; $reasons += @($stepCrash | ForEach-Object { "crash dump $($_.file)" }) }
        $stepLoss = @($deviceLosses | Where-Object { $_.step -eq $i })
        if ($stepLoss.Count) {
            if ($status -eq 'PASS') { $status = 'FAIL-DEVICELOST' }
            $reasons += @($stepLoss | ForEach-Object { "D3D9 device entered lost state ($($_.count)x) without a later restore" })
        }
        if ($meta.PSObject.Properties['stalledStep'] -and $meta.stalledStep -and $meta.stalledStep.step -eq $i) {
            if ($status -eq 'PASS' -or $status -eq 'FAIL') { $status = 'FAIL-STALL' }
            $reasons += "per-step watchdog: no [MODESTRESS] marker for $($meta.stalledStep.silentSeconds) s (budget $($meta.stalledStep.budgetSeconds) s)"
        }
        $limitMs = $StallFailSeconds * 1000
        $bad = @($stalls | Where-Object { $_.step -eq $i -and (-not $_.resolved -or $_.ms -ge $limitMs) })
        if ($bad.Count -and $status -eq 'PASS') { $status = 'FAIL-STALL' }
        if ($bad.Count) { $reasons += @($bad | ForEach-Object { if ($_.resolved) { "main-loop stall $($_.ms) ms" } else { 'main-loop stall never resumed' } }) }
        $stepGaps = @($gaps | Where-Object { $_.step -eq $i })
        if ($stepGaps.Count) { $reasons += @($stepGaps | ForEach-Object { "heartbeat gap $($_.seconds) s" }) }
        $logHits = @($findings | Where-Object { $_.step -eq $i -and -not $_.allowlisted })
        if ($logHits.Count -and $status -eq 'PASS') { $status = 'FAIL-LOG' }
        if ($logHits.Count) { $reasons += "$($logHits.Count) non-allowlisted log line kind(s)" }
        $stepFlames = @($flameLines | Where-Object { $_.step -eq $i })
        $flameFails = @($stepFlames | Where-Object { -not $_.ok })
        if ($flameFails.Count -and $status -eq 'PASS') { $status = 'FAIL-FLAME' }
        if ($flameFails.Count) { $reasons += "FAIL-FLAME $($flameFails.Count) flame check(s) failed" }
        $flames = [ordered]@{ ok = ($stepFlames.Count - $flameFails.Count); fail = $flameFails.Count
            failing = @($flameFails | ForEach-Object { $_.line }) }
        $holdSeconds = $null
        if ($ev.Contains($readyMarker) -and $ev.Contains('end')) { $holdSeconds = [Math]::Round(($ev['end'] - $ev[$readyMarker]).TotalSeconds, 1) }
        $loadSeconds = $null
        $loadStart = if ($s.kind -eq 'qload') { 'load-requested' } else { 'launched' }
        if ($ev.Contains($loadStart) -and $ev.Contains($readyMarker)) { $loadSeconds = [Math]::Round(($ev[$readyMarker] - $ev[$loadStart]).TotalSeconds, 1) }
        $results += [pscustomobject]@{
            index = $i; kind = $s.kind; arg = $s.arg; seconds = $s.seconds; status = $status
            checkTag = $s.tag; checkPassLines = $checkPass
            loadSeconds = $loadSeconds; readyToEndSeconds = $holdSeconds; earlyEnd = $ev.Contains('early-end')
            flames = $flames
            markers = @($ev.Keys | ForEach-Object { "$_@$($ev[$_].ToString('HH:mm:ss.fff'))Z" })
            reasons = $reasons
        }
    }

    $outside = @()
    foreach ($idx in @(0, -1)) {
        $name = Get-StepName $idx $steps
        $hits = @($findings | Where-Object { $_.step -eq $idx -and -not $_.allowlisted })
        $cr = @($crashes | Where-Object { $_.step -eq $idx })
        $outside += [pscustomobject]@{ phase = $name; nonAllowlisted = $hits.Count; crashes = $cr.Count }
    }
    $globalReasons = @()
    # Broken test content (missing map/terrain/mission Lua) is a fixture failure,
    # not a product result: every other verdict of such a run is suspect.
    $fixtureLines = [ordered]@{}
    foreach ($seg in $segments) {
        foreach ($l in [IO.File]::ReadAllLines((Join-Path $Dir $seg.file))) {
            if (Test-FixtureLine $l $steps) { $fixtureLines["$($seg.label): $(Get-NormalizedLine $l)"] = "$($seg.label): $($l.Trim())" }
        }
    }
    foreach ($fx in @($fixtureLines.Values | Select-Object -First 5)) { $globalReasons += "FAIL-FIXTURE $fx" }
    if ($meta.PSObject.Properties['fixtureAbort'] -and $meta.fixtureAbort) { $globalReasons += "FAIL-FIXTURE run stopped early at: $($meta.fixtureAbort)" }
    # One [PATCH-STATUS] line per patch per apply pass; the last line per name wins.
    $patchState = [ordered]@{}
    foreach ($l in $shimLines) {
        if ($l -match '\[PATCH-STATUS\] name=(.+?) state=(applied|skipped|failed) reason=(.*)$') {
            $patchState[$Matches[1]] = [pscustomobject]@{ name = $Matches[1]; state = $Matches[2]; reason = $Matches[3].Trim() }
        }
    }
    $patchRows = @($patchState.Values)
    # A plan with mp_host sets OPENSHIM_DISABLE_SYNC_JOIN_DEFAULT_ON=1 (see the header),
    # so that patch has no payload by the run's own choice.
    $syncJoinOff = @($steps | Where-Object { $_.kind -eq 'mp_host' }).Count -gt 0
    $patchFailed = @($patchRows | Where-Object { $_.state -eq 'failed' -and -not ($syncJoinOff -and $_.name -eq 'Sync Join Default On') })
    $patchSites = [ordered]@{
        applied = @($patchRows | Where-Object { $_.state -eq 'applied' }).Count
        skipped = @($patchRows | Where-Object { $_.state -eq 'skipped' }).Count
        failed = $patchFailed.Count
        failedNames = @($patchFailed | ForEach-Object { "$($_.name) ($($_.reason))" })
    }
    if (-not $patchRows.Count) { $globalReasons += 'FAIL-PATCH no patch status lines' }
    elseif ($patchFailed.Count) { $globalReasons += "FAIL-PATCH $($patchFailed.Count) patch site(s) did not apply: $($patchSites.failedNames -join '; ')" }
    $flameOutside = @($flameLines | Where-Object { $_.step -le 0 -and -not $_.ok })
    if ($flameOutside.Count) { $globalReasons += "FAIL-FLAME $($flameOutside.Count) flame check(s) failed outside the steps" }
    $loadStepsRan = @($results | Where-Object { $_.kind -in @('mission', 'ia', 'luacheck') -and $_.markers -match '^ready@' }).Count
    if ($loadStepsRan -and -not $flameLines.Count) { $globalReasons += "FAIL-FLAME $loadStepsRan mission/ia step(s) reached ready but no [FLAME-CHECK] line appeared" }
    # The DLL that ran: hashed before launch and after exit, plus the shim's own startup line.
    $buildLine = @($shimLines | Where-Object { $_ -match '\[BUILD\] OpenShim version=' } | Select-Object -First 1)
    $shimBuild = if ($buildLine.Count) { ($buildLine[0] -replace '^.*\[BUILD\] ', '').Trim() } else { $null }
    $shimAfter = if ($meta.PSObject.Properties['shimSha256After']) { $meta.shimSha256After } else { $null }
    if (-not $meta.shimSha256 -or -not $shimAfter) { $globalReasons += 'FAIL-DLL plugins\openshim.dll hash not recorded before launch and after exit' }
    elseif ($meta.shimSha256 -ne $shimAfter) { $globalReasons += "FAIL-DLL plugins\openshim.dll changed during the run ($($meta.shimSha256) -> $shimAfter)" }
    if (-not $shimBuild) { $globalReasons += 'FAIL-DLL openshim.log has no "[BUILD] OpenShim version=" line (the DLL that ran predates this check)' }
    if (-not $tl.planLoaded) { $globalReasons += 'driver never logged "plan loaded" (env var not seen, plan rejected or rows did not bind)' }
    if (@($tl.fails | Where-Object { $_.step -eq 0 }).Count) { $globalReasons += @($tl.fails | Where-Object { $_.step -eq 0 } | ForEach-Object { "FAIL $($_.reason)" }) }
    if (-not $tl.done) { $globalReasons += 'no "[MODESTRESS] done"' }
    if ($meta.timedOut) { $globalReasons += 'overall timeout: closed with WM_CLOSE' }
    if ($meta.PSObject.Properties['stalledStep'] -and $meta.stalledStep) {
        $st = $meta.stalledStep
        $dumpNote = if ($meta.PSObject.Properties['hangDump'] -and $meta.hangDump) { " (hang dump: $($meta.hangDump))" } else { '' }
        $globalReasons += "per-step watchdog triggered at step $($st.step) after $($st.silentSeconds) s without a [MODESTRESS] marker$dumpNote"
    }
    $lossOutside = @($deviceLosses | Where-Object { $_.step -le 0 })
    if ($lossOutside.Count) { $globalReasons += "FAIL-DEVICELOST D3D9 device entered lost state without restore outside the steps ($($lossOutside.Count) episode(s))" }
    if ($meta.leftRunning) { $globalReasons += 'game ignored WM_CLOSE and was left running' }
    if ($tl.done -and -not $tl.exit) { $globalReasons += 'done but no exit request' }
    if ($meta.exitedUnexpectedly) { $globalReasons += "process exited without an exit request (code $($meta.exitCode))" }
    foreach ($o in $outside) {
        if ($o.nonAllowlisted) { $globalReasons += "$($o.nonAllowlisted) non-allowlisted log line kind(s) during $($o.phase)" }
        if ($o.crashes) { $globalReasons += "$($o.crashes) crash dump(s) during $($o.phase)" }
    }
    if (@($gaps | Where-Object { $_.step -le 0 }).Count) { $globalReasons += 'heartbeat gap outside the steps' }
    $verdict = if ($globalReasons.Count -eq 0 -and -not @($results | Where-Object { $_.status -ne 'PASS' }).Count) { 'PASS' } else { 'FAIL' }

    $report = [ordered]@{
        verdict = $verdict
        reasons = $globalReasons
        renderer = $meta.renderer
        plan = $meta.planPath
        startedLocal = $meta.startedLocal
        workstationLocked = $meta.locked
        displaySkipped = [bool]$meta.displaySkipped
        exeSha256 = $meta.exeSha256
        shimSha256 = $meta.shimSha256
        shimSha256After = $shimAfter
        shimBuild = $shimBuild
        flames = [ordered]@{ ok = @($flameLines | Where-Object { $_.ok }).Count; fail = @($flameLines | Where-Object { -not $_.ok }).Count }
        allowlist = $NoisePath
        patchSites = $patchSites
        steps = $results
        logFindings = @($findings | ForEach-Object {
            [pscustomobject]@{ phase = (Get-StepName $_.step $steps); log = $_.log; count = $_.count
                allowlisted = $_.allowlisted; rule = $_.rule; sample = $_.sample } })
        crashDumps = $crashes
        heartbeatGaps = $gaps
        mainLoopStalls = $stalls
        unrecoveredDeviceLosses = $deviceLosses
        stalledStep = $(if ($meta.PSObject.Properties['stalledStep']) { $meta.stalledStep } else { $null })
        hangDump = $(if ($meta.PSObject.Properties['hangDump']) { $meta.hangDump } else { $null })
        logSegments = @($segments | ForEach-Object { [pscustomobject]@{ log = $_.label; fromOffset = $_.offset; bytes = $_.bytes } })
        frameCaptures = @($meta.frameCaptures | Where-Object { $_ })
    }
    $json = $report | ConvertTo-Json -Depth 8
    [IO.File]::WriteAllText((Join-Path $Dir 'mode_stress_report.json'), $json)

    Write-Host ''
    Write-Host "Mode-transition stress: $verdict  ($($meta.renderer), locked: $($meta.locked))"
    foreach ($r in $results) {
        $extra = if ($r.reasons.Count) { ' - ' + ($r.reasons -join '; ') } else { '' }
        Write-Host ('{0,-10} step {1}/{2} {3} {4}{5}' -f $r.status, $r.index, $results.Count, $r.kind, $r.arg, $extra)
        if ($r.flames.ok -or $r.flames.fail) { Write-Host ('           flames ok={0} fail={1}' -f $r.flames.ok, $r.flames.fail) }
        foreach ($fl in $r.flames.failing) { Write-Host "             $fl" }
    }
    Write-Host "DLL: $(if ($shimBuild) { $shimBuild } else { '<no [BUILD] line>' }) sha256 $($meta.shimSha256) -> $shimAfter"
    foreach ($g in $globalReasons) { Write-Host "FAIL       run: $g" }
    $bad = @($findings | Where-Object { -not $_.allowlisted })
    if ($bad.Count) {
        Write-Host ''
        Write-Host 'Non-allowlisted log lines (phase, log, count, first sample):'
        foreach ($f in $bad) { Write-Host ('  [{0}] {1} x{2}: {3}' -f (Get-StepName $f.step $steps), $f.log, $f.count, $f.sample) }
    }
    $ok = @($findings | Where-Object { $_.allowlisted })
    if ($ok.Count) {
        Write-Host ''
        Write-Host 'Allowlisted log lines (known noise, still counted):'
        $grouped = $ok | Group-Object log, rule
        foreach ($g in $grouped) {
            $total = ($g.Group | Measure-Object count -Sum).Sum
            Write-Host ('  {0} x{1} ({2}): {3}' -f $g.Group[0].log, $total, $g.Group[0].rule, $g.Group[0].sample)
        }
    }
    Write-Host ''
    Write-Host "Report: $(Join-Path $Dir 'mode_stress_report.json')"
    return $verdict
}

if ($AnalyzeOnly) {
    $verdict = Invoke-ModeStressAnalysis (Resolve-Path -LiteralPath $AnalyzeOnly).Path
    if ($verdict -eq 'PASS') { exit 0 } else { exit 1 }
}

# Sets [Section] Key = Value in an INI file, keeping every other line; adds
# the key (and the section) when missing.
function Set-IniValue([string]$Path, [string]$Section, [string]$Key, [string]$Value) {
    $lines = [Collections.Generic.List[string]]::new()
    if (Test-Path -LiteralPath $Path) { $lines.AddRange([string[]][IO.File]::ReadAllLines($Path)) }
    $inSection = $false; $sectionEnd = -1; $done = $false
    for ($i = 0; $i -lt $lines.Count; $i++) {
        $t = $lines[$i].Trim()
        if ($t -match '^\[(.+)\]$') {
            if ($inSection) { $sectionEnd = $i; break }
            $inSection = $Matches[1].Trim() -ieq $Section
            continue
        }
        if ($inSection -and $t -match '^([^=;#]+?)\s*=' -and $Matches[1].Trim() -ieq $Key) {
            $lines[$i] = "$Key = $Value"; $done = $true; break
        }
    }
    if (-not $done) {
        if ($inSection) {
            if ($sectionEnd -lt 0) { $sectionEnd = $lines.Count }
            $lines.Insert($sectionEnd, "$Key = $Value")
        } else {
            $lines.Add("[$Section]"); $lines.Add("$Key = $Value")
        }
    }
    [IO.File]::WriteAllLines($Path, $lines)
}

# --- Live run ------------------------------------------------------------------------
$gameExe = Join-Path $GameRoot 'battlezone98redux.exe'
if (-not (Test-Path -LiteralPath $gameExe)) { throw "Game not found: $gameExe" }
$PlanPath = (Resolve-Path -LiteralPath $PlanPath).Path
# D3D9 exclusive fullscreen needs the foreground, which a locked workstation never
# gives: Alt+Enter then leaves a lost device that retries forever without a frame.
$displaySkipped = $false
if ($Renderer -eq 'DX9' -and @(Get-Process -Name 'LogonUI' -ErrorAction SilentlyContinue).Count) {
    $planLines = [IO.File]::ReadAllLines($PlanPath)
    $kept = @($planLines | Where-Object { $_ -notmatch '^\s*display\b' })
    if ($kept.Count -ne $planLines.Count) {
        $PlanPath = Join-Path ([IO.Path]::GetTempPath()) "modestress_nodisplay_$PID.plan"
        [IO.File]::WriteAllLines($PlanPath, $kept)
        $displaySkipped = $true
        Write-Warning 'DX9 on a locked workstation: the display steps are left out. Run them unlocked.'
    }
}
$steps = @(Get-ModeStressPlan $PlanPath)
$liveRules = Read-NoiseRules $NoisePath  # a malformed allowlist fails before launch
$missingMaps = @($steps | Where-Object { $_.kind -in @('mission', 'ia', 'luacheck', 'mp_host') } | ForEach-Object { $_.arg } |
    Sort-Object -Unique | Where-Object { -not (Test-ModeStressMapPresent $GameRoot $_) })
if ($missingMaps.Count) {
    Write-Host "FAIL-FIXTURE plan map(s) not found in $GameRoot (loose, Workshop or .zfs): $($missingMaps -join ', ')"
    exit 1
}
if ($TimeoutMinutes -eq 0) {
    $sec = 300
    foreach ($s in $steps) { $sec += $s.seconds + $(if ($s.kind -in @('mission', 'ia', 'luacheck', 'mp_host', 'qload')) { 180 } else { 30 }) }
    $TimeoutMinutes = [int][Math]::Ceiling($sec / 60.0)
}
$stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
if (-not $ReportDir) { $ReportDir = Join-Path $GameRoot "openshim_test_results\modestress_${Renderer}_$stamp" }
New-Item -ItemType Directory -Path (Join-Path $ReportDir 'logs') -Force | Out-Null
Copy-Item -LiteralPath $PlanPath -Destination (Join-Path $ReportDir 'plan.txt') -Force

$runningGames = @(Get-Process -Name 'battlezone98redux' -ErrorAction SilentlyContinue)
if ($AllowRunning) {
    # A process whose path can't be read is treated as this install's (fail closed).
    $rootPrefix = [IO.Path]::GetFullPath($GameRoot).TrimEnd('\') + '\'
    $runningGames = @($runningGames | Where-Object {
        -not $_.Path -or $_.Path.StartsWith($rootPrefix, [StringComparison]::OrdinalIgnoreCase) })
}
if ($runningGames.Count -gt 0) {
    throw ('Refusing to start while another Battlezone process is running (pid {0}){1}' -f
        (($runningGames | ForEach-Object { $_.Id }) -join ', '),
        $(if ($AllowRunning) { ' from this install' } else { '; pass -AllowRunning if it is the other install' }))
}
$lock = Join-Path $GameRoot 'bzr_livetest.lock'
if ($HeldLockToken) {
    $holder = if (Test-Path -LiteralPath $lock) { (Get-Content -LiteralPath $lock -Raw).Trim() } else { '' }
    if ($holder -ne $HeldLockToken.Trim()) { throw "-HeldLockToken given, but the live-test lock is not the caller's: '$holder'" }
} else {
    if (Test-Path -LiteralPath $lock) { throw "Live-test lock held: $(Get-Content -LiteralPath $lock -Raw)" }
    [IO.File]::WriteAllText($lock, "Run-BZRModeStress.ps1 pid=$PID $(Get-Date -Format o)")
}

$meta = [ordered]@{
    planPath = $PlanPath; renderer = $Renderer; startedLocal = $null; locked = 'unknown'
    exeSha256 = $null; shimSha256 = $null; shimSha256After = $null; timedOut = $false; leftRunning = $false
    exitedUnexpectedly = $false; exitCode = $null; segments = @(); crashDumps = @(); frameCaptures = @()
    fixtureAbort = $null; iniOverlay = $null; missionLua = $null; displaySkipped = $displaySkipped
    stalledStep = $null; hangDump = $null
}
$ogreTouched = $false
$process = $null
$hasMpHost = @($steps | Where-Object { $_.kind -eq 'mp_host' }).Count -gt 0
$iniBackups = @()
try {
    # Harness helpers (launch mutex, foreground watchdog). BZR_FORCE_WINDOWED stays
    # unset here so dot-sourcing does not touch ogre.cfg before the safety check.
    $env:BZR_FORCE_WINDOWED = $null
    . "$PSScriptRoot\BZRHarness.ps1"
    $env:OPENSHIM_NEVER_ACTIVATE = '1'
    Assert-BZRSafeToLaunch -AllowRunning:$AllowRunning

    # ogre.cfg: windowed + renderer, behind the harness backup name so a crash of
    # this script is recovered by the next harness run (Restore-BZROrphanedOgreConfig).
    $ogre = Join-Path $GameRoot 'ogre.cfg'
    Copy-Item -LiteralPath $ogre -Destination (Join-Path $GameRoot $script:BZROgreBackupName) -Force
    $ogreTouched = $true
    [void](Set-BZROgreWindowed -GameRoot $GameRoot)
    $renderSystem = if ($Renderer -eq 'DX9') { 'Direct3D9 Rendering Subsystem' } else { 'Direct3D11 Rendering Subsystem' }
    $cfg = [IO.File]::ReadAllText($ogre) -replace '(?m)^Render System=.*$', "Render System=$renderSystem"
    [IO.File]::WriteAllText($ogre, $cfg)

    # openshim.ini [Graphics] Renderer overrides ogre.cfg unless it is Auto, so a
    # player ini with Renderer=DX11 made a -Renderer DX9 run silently use DX11.
    $shimIniRel = if (Test-Path -LiteralPath (Join-Path $GameRoot 'openshim\openshim.ini')) { 'openshim\openshim.ini' } else { 'openshim.ini' }
    $iniFiles = @($shimIniRel)
    if ($hasMpHost) { $iniFiles += 'multi.ini' }
    foreach ($n in $iniFiles) {
        $src = Join-Path $GameRoot $n
        if (-not (Test-Path -LiteralPath $src)) { continue }
        $bak = "$src.modestress-bak"
        if (Test-Path -LiteralPath $bak) { throw "$bak exists (an earlier run did not restore it); restore it by hand first" }
        Copy-Item -LiteralPath $src -Destination $bak
        $iniBackups += [pscustomobject]@{ file = $src; backup = $bak }
    }
    Set-IniValue (Join-Path $GameRoot $shimIniRel) 'Graphics' 'Renderer' $Renderer

    if ($IniOverlay) {
        $section = ''
        foreach ($line in [IO.File]::ReadAllLines((Resolve-Path -LiteralPath $IniOverlay).Path)) {
            $t = $line.Trim()
            if (-not $t -or $t[0] -in ';', '#') { continue }
            if ($t -match '^\[(.+)\]$') { $section = $Matches[1].Trim(); continue }
            if (-not $section -or $t -notmatch '^([^=]+?)\s*=\s*(.*)$') { throw "${IniOverlay}: cannot read line '$line'" }
            Set-IniValue (Join-Path $GameRoot $shimIniRel) $section $Matches[1] $Matches[2]
        }
        Copy-Item -LiteralPath $IniOverlay -Destination (Join-Path $ReportDir 'overlay.ini')
        $meta.iniOverlay = $IniOverlay
    }
    if ($MissionLua) {
        $benchLua = Join-Path $GameRoot 'addon\lcbench\lcbench.lua'
        $benchBak = "$benchLua.modestress-bak"
        if (-not (Test-Path -LiteralPath $benchLua)) { throw "-MissionLua needs the lcbench addon ($benchLua is missing)" }
        if (Test-Path -LiteralPath $benchBak) { throw "$benchBak exists (an earlier run did not restore it); restore it by hand first" }
        Copy-Item -LiteralPath $benchLua -Destination $benchBak
        $iniBackups += [pscustomobject]@{ file = $benchLua; backup = $benchBak }
        # The script can ask which renderer it runs on (player paint is DX11 only).
        [IO.File]::WriteAllText($benchLua, "STRESS_RENDERER = '$Renderer'`n" + [IO.File]::ReadAllText((Resolve-Path -LiteralPath $MissionLua).Path))
        Copy-Item -LiteralPath $benchLua -Destination (Join-Path $ReportDir 'mission.lua')
        $meta.missionLua = $MissionLua
    }

    if ($hasMpHost) {
        Set-IniValue (Join-Path $GameRoot 'multi.ini') 'multi' 'syncJoin' '0'
        Set-IniValue (Join-Path $GameRoot $shimIniRel) 'Network' 'NoAuthLan' '1'
        $env:OPENSHIM_DISABLE_SYNC_JOIN_DEFAULT_ON = '1'
    }

    # qsave overwrites the player's Save\quick.sav: keep it and put it back.
    if (@($steps | Where-Object { $_.kind -in @('qsave', 'qload') }).Count) {
        $quickSav = Join-Path $GameRoot 'Save\quick.sav'
        $quickBak = "$quickSav.modestress-bak"
        if (Test-Path -LiteralPath $quickBak) { throw "$quickBak exists (an earlier run did not restore it); restore it by hand first" }
        if (Test-Path -LiteralPath $quickSav) {
            Copy-Item -LiteralPath $quickSav -Destination $quickBak
            $iniBackups += [pscustomobject]@{ file = $quickSav; backup = $quickBak }
        } else {
            # No player save: the one the run writes is removed afterwards.
            $iniBackups += [pscustomobject]@{ file = $quickSav; backup = $null }
        }
        if ($QuickSaveIn) { Copy-Item -LiteralPath $QuickSaveIn -Destination $quickSav -Force }
    }

    $env:OPENSHIM_MODE_STRESS_PLAN = $PlanPath
    $env:OPENSHIM_SOAK_TELEMETRY = '1'
    # Faction jet flames on, so every faction route is coloured and checked.
    $env:OPENSHIM_FACTION_JET_FLAMES = '1'
    if ($FrameCapture) { $env:OPENSHIM_FRAME_CAPTURE = $FrameCapture } else { $env:OPENSHIM_FRAME_CAPTURE = $null }

    $meta.exeSha256 = (Get-FileHash -LiteralPath $gameExe -Algorithm SHA256).Hash
    $dll = Join-Path $GameRoot 'plugins\openshim.dll'
    if (Test-Path -LiteralPath $dll) { $meta.shimSha256 = (Get-FileHash -LiteralPath $dll -Algorithm SHA256).Hash }

    $snapshot = Get-LogSnapshot $GameRoot
    $dumpRx = '^openshim_crash_.*\.dmp$'
    $dumpDirs = @((Join-Path $GameRoot 'logs'), $GameRoot)
    $dumpsBefore = @{}
    foreach ($d in $dumpDirs) {
        if (Test-Path -LiteralPath $d) {
            Get-ChildItem -LiteralPath $d -File | Where-Object { $_.Name -match $dumpRx } | ForEach-Object { $dumpsBefore[$_.FullName] = $true }
        }
    }
    $startUtc = (Get-Date).ToUniversalTime()
    $meta.startedLocal = (Get-Date).ToString('o')

    Write-Host "Launching $Renderer, $($steps.Count) steps, timeout $TimeoutMinutes min, report $ReportDir"
    $process = Start-BZRGameProcess -FilePath $gameExe -ArgumentList '/nointro' -WorkingDirectory $GameRoot -PassThru
    $deadline = (Get-Date).AddMinutes($TimeoutMinutes)
    $shimLog = Join-Path $GameRoot 'logs\openshim.log'
    $lockedSamples = 0; $samples = 0
    $sawExit = $false; $sawFail = $false; $failSince = $null; $exitSince = $null
    # Tail openshim.log and BZLogger.txt from where this run's content starts (the
    # game rotates them at launch, so that start moves to 0 once the new file
    # appears). Driver markers are echoed; a FixturePattern line stops the run at
    # once; any other flagged line that is not allowlisted noise is echoed as
    # [LIVE] the first time it is seen, so a watcher learns of it within seconds.
    $tails = @(
        [pscustomobject]@{ path = $shimLog; label = 'logs_openshim.log'; base = -1; pos = 0; carry = '' },
        [pscustomobject]@{ path = (Join-Path $GameRoot 'BZLogger.txt'); label = 'BZLogger.txt'; base = -1; pos = 0; carry = '' },
        [pscustomobject]@{ path = (Join-Path $GameRoot 'logs\BZOgreLogfile.log'); label = 'logs_BZOgreLogfile.log'; base = -1; pos = 0; carry = '' })
    $liveSeen = @{}
    $lastMarkerTime = Get-Date
    $activeStep = 0
    $stepBudgetSec = 180
    while (-not $process.HasExited) {
        Start-Sleep -Seconds 2
        $samples++
        # Hash while the game is alive: CR's suite updater replaces the DLL a
        # second after exit, which is not the DLL this process ran.
        if (($samples % 5) -eq 1 -and (Test-Path -LiteralPath $dll)) {
            try { $meta.shimSha256After = (Get-FileHash -LiteralPath $dll -Algorithm SHA256 -ErrorAction Stop).Hash } catch { }
        }
        if (@(Get-Process -Name 'LogonUI' -ErrorAction SilentlyContinue).Count) { $lockedSamples++ }
        foreach ($tl in $tails) {
            if (-not (Test-Path -LiteralPath $tl.path)) { continue }
            $base = Get-NewContentStart $tl.path $snapshot
            if ($base -ne $tl.base) { $tl.base = $base; $tl.pos = $base; $tl.carry = '' }
            $bytes = Read-FileBytes $tl.path $tl.pos
            $tl.pos += $bytes.Length
            $chunk = $tl.carry + [Text.Encoding]::UTF8.GetString($bytes)
            $cut = $chunk.LastIndexOf("`n")
            if ($cut -ge 0) { $tl.carry = $chunk.Substring($cut + 1); $chunk = $chunk.Substring(0, $cut) } else { $tl.carry = $chunk; $chunk = '' }
            foreach ($line in @($chunk -split "`n")) {
                if ($line -match '\[MODESTRESS\]') {
                    Write-Host ($line.Trim() -replace '^.*\[MODESTRESS\]', '[MODESTRESS]')
                    $lastMarkerTime = Get-Date
                    if ($line -match '\[MODESTRESS\] step (\d+)/(\d+)\b') {
                        $si = [int]$Matches[1]
                        if ($si -ge 1 -and $si -le $steps.Count) {
                            $activeStep = $si
                            $curStep = $steps[$si - 1]
                            $loadPad = if ($curStep.kind -in @('mission', 'ia', 'luacheck', 'mp_host', 'qload')) { 180 } else { 60 }
                            $holdPad = [Math]::Max(120, [int]($curStep.seconds * 3))
                            $stepBudgetSec = $loadPad + $holdPad
                        }
                    }
                    if (-not $sawExit -and $line -match '\[MODESTRESS\] exit requested') { $sawExit = $true; $exitSince = Get-Date }
                    if (-not $sawFail -and $line -match '\[MODESTRESS\] FAIL') { $sawFail = $true; $failSince = Get-Date }
                    continue
                }
                if (Test-FixtureLine $line $steps) {
                    if (-not $meta.fixtureAbort) {
                        $meta.fixtureAbort = "$($tl.label): $($line.Trim())"
                        Write-Host "[FIXTURE] $($meta.fixtureAbort) - stopping the run"
                    }
                    continue
                }
                if ($script:SkipPattern.IsMatch($line) -or -not $script:FlagPattern.IsMatch($line)) { continue }
                $key = "$($tl.label)|$(Get-NormalizedLine $line)"
                if ($liveSeen.ContainsKey($key)) { continue }
                $liveSeen[$key] = $true
                if (@($liveRules | Where-Object { $tl.label -like $_.log -and $_.regex.IsMatch($line) }).Count) { continue }
                Write-Host "[LIVE] $($tl.label): $($line.Trim())"
            }
        }
        if ($meta.fixtureAbort) { break }
        # A driver FAIL stops the plan; give the logs a few seconds, then close.
        if ($sawFail -and ((Get-Date) - $failSince).TotalSeconds -ge 10) { break }
        # The exit button normally ends the process within seconds.
        if ($sawExit -and ((Get-Date) - $exitSince).TotalSeconds -ge 120) { break }
        if ((Get-Date) -ge $deadline) { $meta.timedOut = $true; break }
        if (-not $sawFail -and -not $sawExit) {
            $silentSec = [Math]::Round(((Get-Date) - $lastMarkerTime).TotalSeconds, 1)
            if ($silentSec -ge $stepBudgetSec) {
                $meta.stalledStep = [pscustomobject]@{ step = $activeStep; silentSeconds = $silentSec; budgetSeconds = $stepBudgetSec }
                Write-Host "[WATCHDOG] step $activeStep stalled ($silentSec s without a [MODESTRESS] marker; budget $stepBudgetSec s) - capturing hang dump and stopping"
                $cdbCmd = Get-Command 'bzr-cdb32.cmd' -ErrorAction SilentlyContinue
                if ($cdbCmd) {
                    $dumpPath = Join-Path $ReportDir ("hang_step_{0}_pid_{1}.dmp" -f $activeStep, $process.Id)
                    try {
                        & $cdbCmd.Source -pv -p $process.Id -c ".dump /ma `"$dumpPath`"; qd" *> $null
                        if (Test-Path -LiteralPath $dumpPath) { $meta.hangDump = $dumpPath }
                    } catch { }
                }
                break
            }
        }
    }
    $process.Refresh()
    if ($process.HasExited -and -not $meta.shimSha256After -and (Test-Path -LiteralPath $dll)) { $meta.shimSha256After = (Get-FileHash -LiteralPath $dll -Algorithm SHA256).Hash }
    $meta.locked = if ($samples -eq 0) { 'unknown' } elseif ($lockedSamples -eq $samples) { 'all' } elseif ($lockedSamples) { 'partly' } else { 'never' }
    if (-not $process.HasExited) {
        Stop-BZRGame -Id $process.Id -ErrorAction Continue
        $process.Refresh()
        if (-not $process.HasExited) { $meta.leftRunning = $true }
    } elseif (-not $sawExit) {
        $meta.exitedUnexpectedly = -not $sawFail
        try { $meta.exitCode = $process.ExitCode } catch { }
    }

    # This run's new log content, one file per log.
    foreach ($f in (Get-LogCandidates $GameRoot)) {
        $start = Get-NewContentStart $f.FullName $snapshot
        $bytes = Read-FileBytes $f.FullName $start
        if (-not $bytes.Length) { continue }
        $label = Get-LogLabel $GameRoot $f.FullName
        [IO.File]::WriteAllBytes((Join-Path $ReportDir "logs\$label"), $bytes)
        $meta.segments += [pscustomobject]@{ label = $label; source = $f.FullName; offset = $start; bytes = $bytes.Length; file = "logs\$label" }
    }
    foreach ($d in $dumpDirs) {
        if (-not (Test-Path -LiteralPath $d)) { continue }
        foreach ($f in @(Get-ChildItem -LiteralPath $d -File | Where-Object { $_.Name -match $dumpRx -and -not $dumpsBefore.ContainsKey($_.FullName) })) {
            $meta.crashDumps += [pscustomobject]@{ file = $f.FullName; timeUtc = $f.LastWriteTimeUtc.ToString('o') }
        }
    }
    # The WER dump of this game process (C:\BZDumps on the dev rig). A crash
    # that OpenShim's handler never saw (fail-fast, heap corruption, abort)
    # leaves only this one.
    $exitForDump = 0
    try { if ($process.HasExited) { $exitForDump = $process.ExitCode } } catch { }
    foreach ($w in @(Get-BZRGameCrashDumps -ProcessId $process.Id -SinceUtc $startUtc -ExitCode $exitForDump -WaitSeconds 60)) {
        if (@($meta.crashDumps | Where-Object { $_.file -eq $w }).Count) { continue }
        $wf = Get-Item -LiteralPath $w
        $meta.crashDumps += [pscustomobject]@{ file = $wf.FullName; timeUtc = $wf.LastWriteTimeUtc.ToString('o') }
        Write-Host "[CRASHDUMP] $($wf.FullName)" -ForegroundColor Red
    }
    if ($FrameCapture) {
        # Captures land in logs\ now; older builds wrote them beside the exe.
        foreach ($f in @(@($GameRoot, (Join-Path $GameRoot 'logs')) | Where-Object { Test-Path -LiteralPath $_ } |
                ForEach-Object { Get-ChildItem -LiteralPath $_ -File -Filter 'openshim_frame_*.png' } |
                Where-Object { $_.LastWriteTimeUtc -ge $startUtc })) {
            Move-Item -LiteralPath $f.FullName -Destination (Join-Path $ReportDir $f.Name) -Force
            $meta.frameCaptures += $f.Name
        }
    }
} finally {
    if ($process -and -not $process.HasExited) {
        Stop-BZRGame -Id $process.Id -ErrorAction Continue
        $process.Refresh()
    }
    if ($process -and -not $process.HasExited) {
        # Unattended run: escalate on our own PID only (windowed, so no
        # exclusive-fullscreen device to hang the desktop).
        Stop-BZRGame -Id $process.Id -Force -ErrorAction Continue
        $process.Refresh()
    }
    foreach ($v in @('OPENSHIM_MODE_STRESS_PLAN', 'OPENSHIM_FRAME_CAPTURE', 'OPENSHIM_DISABLE_SYNC_JOIN_DEFAULT_ON', 'OPENSHIM_FACTION_JET_FLAMES')) { Set-Item -Path "env:$v" -Value $null -ErrorAction SilentlyContinue }
    if ($process -and $process.HasExited -and -not $meta.shimSha256After) {
        $dllAfter = Join-Path $GameRoot 'plugins\openshim.dll'
        if (Test-Path -LiteralPath $dllAfter) { $meta.shimSha256After = (Get-FileHash -LiteralPath $dllAfter -Algorithm SHA256).Hash }
    }
    if ($process -and -not $process.HasExited) {
        # Even -Force failed. Restoring configs under a live game would
        # let its exit save write the test settings back, and dropping the lock
        # would let another session launch into this folder: keep both.
        $meta.leftRunning = $true
        Write-Warning ("Game PID {0} ignored WM_CLOSE. Kept {1} and the *.modestress-bak config backups; close the game, then restore them and remove the lock." -f $process.Id, $lock)
    } else {
        if ($ogreTouched) { [void](Restore-BZROrphanedOgreConfig -GameRoot $GameRoot) }
        if ($QuickSaveOut) {
            $runSav = Join-Path $GameRoot 'Save\quick.sav'
            if (Test-Path -LiteralPath $runSav) { Copy-Item -LiteralPath $runSav -Destination $QuickSaveOut -Force }
        }
        foreach ($b in $iniBackups) {
            if ($b.backup) {
                Copy-Item -LiteralPath $b.backup -Destination $b.file -Force
                Remove-Item -LiteralPath $b.backup -Force
            } else {
                Remove-Item -LiteralPath $b.file -Force -ErrorAction SilentlyContinue
            }
        }
        if (-not $HeldLockToken) { Remove-Item -LiteralPath $lock -Force -ErrorAction SilentlyContinue }
    }
    [IO.File]::WriteAllText((Join-Path $ReportDir 'run.json'), ($meta | ConvertTo-Json -Depth 6))
}

$verdict = Invoke-ModeStressAnalysis $ReportDir
if ($verdict -eq 'PASS') { exit 0 } else { exit 1 }
