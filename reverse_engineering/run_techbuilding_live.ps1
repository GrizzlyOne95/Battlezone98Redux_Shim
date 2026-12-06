# Live test for the techbuilding classLabel (PR #1157 / issue #1102).
# Reuses the lcbench world (live_combat_scaling) and the lcbench_roadmap flow:
# fixture ODFs + lcbench.lua go into addon\lcbench, lcbench.bzn is launched by
# file name. The caller must already hold bzr_livetest.lock in $GameRoot.
param(
    [string]$GameRoot = "C:\Program Files (x86)\Steam\steamapps\common\Battlezone 98 Redux",
    [ValidateSet("player", "ai", "aipowered", "human", "armory")]
    [string[]]$Cases = @("player", "ai"),
    [int]$RunSeconds = 120,
    [string]$OutputRoot = "",
    # human case only: exu.dll (exu.SelectOne) copied into the mission folder.
    [string]$ExuDll = "",
    # armory case: comma-separated key path to apwrck ("" = discovery, one key per request).
    [string]$ArmoryPath = "",
    # Key presses call SetForegroundWindow and pull the game over the user's desktop.
    # Only with the user's OK in this session (BZ_LIVETEST_RULES.md).
    [switch]$AllowFocusedInput
)
$ErrorActionPreference = "Stop"
$env:BZR_FORCE_WINDOWED = "1"
$repo = Split-Path $PSScriptRoot -Parent
$fixture = Join-Path $PSScriptRoot "test_missions\lcbench_techbuilding"
$baseline = Join-Path $PSScriptRoot "test_missions\live_combat_scaling"
$lockPath = Join-Path $GameRoot "bzr_livetest.lock"
if (-not (Test-Path -LiteralPath $lockPath)) { throw "Take bzr_livetest.lock first" }
$GameRoot = $GameRoot   # must be set before the harness is dot-sourced
. "$PSScriptRoot\BZRHarness.ps1"
if ($Cases -contains "human" -or $ArmoryPath) {
    if (-not $AllowFocusedInput) { throw "human case / -ArmoryPath send focused keys that take the user's foreground: pass -AllowFocusedInput only with their OK" }
    if (-not $ExuDll) { $ExuDll = Join-Path (Split-Path $repo -Parent) "ExtraUtilities\Release\exu.dll" }
}
if ($Cases -contains "human" -or $Cases -contains "armory") {
    if (-not $ExuDll) { $ExuDll = Join-Path (Split-Path $repo -Parent) "ExtraUtilities\Release\exu.dll" }
    if (-not (Test-Path -LiteralPath $ExuDll)) { throw "human/armory case needs -ExuDll (exu.dll with exu.SelectOne)" }
    . "$PSScriptRoot\BZRWindowInput.ps1"
}

$exe = Join-Path $GameRoot "battlezone98redux.exe"
$logRoot = Join-Path $GameRoot "logs"
$mission = Join-Path $GameRoot "addon\lcbench"
$stamp = Get-Date -Format "yyyyMMdd_HHmmss"
if (-not $OutputRoot) { $OutputRoot = Join-Path $env:TEMP "tbl_$stamp" }
New-Item -ItemType Directory -Force -Path $OutputRoot | Out-Null

# --- backup set: DLL, patches.json, ini, community key
$dllLive = Join-Path $GameRoot "plugins\openshim.dll"
$patchLive = Join-Path $GameRoot "openshim\patches.json"
$keyLive = Join-Path $GameRoot "openshim_community.key"
$dllNew = Join-Path $repo "bin\Release\plugins\openshim.dll"
$patchNew = Join-Path $repo "scripts\patches.json"
$iniLive = Join-Path $GameRoot "openshim\openshim.ini"
$bk = Join-Path $OutputRoot "backup"
New-Item -ItemType Directory -Force -Path $bk | Out-Null
$restore = @(
    @{ Live = $dllLive; Bk = Join-Path $bk "openshim.dll" },
    @{ Live = $patchLive; Bk = Join-Path $bk "patches.json" },
    @{ Live = $iniLive; Bk = Join-Path $bk "openshim.ini" },
    @{ Live = $keyLive; Bk = Join-Path $bk "openshim_community.key" })
$hashBefore = @{}
foreach ($r in $restore) {
    if (Test-Path -LiteralPath $r.Live) {
        Copy-Item -LiteralPath $r.Live -Destination $r.Bk -Force
        $hashBefore[$r.Live] = (Get-FileHash -LiteralPath $r.Live).Hash
    }
}
$mission_existed = Test-Path -LiteralPath $mission
$missionBk = Join-Path $bk "lcbench"
if ($mission_existed) { Copy-Item -LiteralPath $mission -Destination $missionBk -Recurse -Force }
$results = @()
try {
    Copy-Item -LiteralPath $dllNew -Destination $dllLive -Force
    Copy-Item -LiteralPath $patchNew -Destination $patchLive -Force
    New-Item -ItemType Directory -Force -Path $mission | Out-Null
    Copy-Item -Path (Join-Path $baseline "*") -Destination $mission -Force
    foreach ($f in Get-ChildItem $fixture -File) {
        if ($f.Name -eq "tbtest.lua") { Copy-Item $f.FullName (Join-Path $mission "lcbench.lua") -Force }
        else { Copy-Item $f.FullName (Join-Path $mission $f.Name) -Force }
    }
    if ($ExuDll) { Copy-Item -LiteralPath $ExuDll -Destination (Join-Path $mission "exu.dll") -Force }
    foreach ($case in $Cases) {
        [System.IO.File]::WriteAllText((Join-Path $mission "rmtcfg.odf"), "[TB]`r`ncase = `"$case`"`r`npath = `"$ArmoryPath`"`r`n")
        $dllHash = (Get-FileHash -LiteralPath $dllLive).Hash
        $newHash = (Get-FileHash -LiteralPath $dllNew).Hash
        if ($dllHash -ne $newHash) { throw "deployed DLL differs from branch build" }
        $shimLog = Join-Path $logRoot "openshim.log"
        if (-not (Test-Path -LiteralPath $lockPath)) { throw "lock vanished" }
        Assert-BZRSafeToLaunch -AllowRunning
        $p = Start-BZRGameProcess -FilePath $exe -ArgumentList "lcbench.bzn" -WorkingDirectory $GameRoot -PassThru
        Write-Host "[$case] launched pid $($p.Id)"
        if ($case -eq "human" -or $case -eq "armory") {
            # Press the Factory's slot-3 key ('3') once per "KEYREQ <n>" the fixture logs.
            $deadline = (Get-Date).AddSeconds($RunSeconds)
            $sent = @{}
            $ok = $false
            while ((Get-Date) -lt $deadline) {
                if ($p.WaitForExit(500)) { $ok = $true; break }
                $bzNow = @((Join-Path $GameRoot "BZLogger.txt"), (Join-Path $logRoot "BZLogger.txt")) |
                    Where-Object { Test-Path $_ } | Sort-Object { (Get-Item $_).LastWriteTime } -Descending | Select-Object -First 1
                if (-not $bzNow) { continue }
                $fs = [System.IO.File]::Open($bzNow, 'Open', 'Read', 'ReadWrite')
                try { $text = (New-Object System.IO.StreamReader($fs)).ReadToEnd() } finally { $fs.Dispose() }
                foreach ($m in [regex]::Matches($text, '\[TBLIVE\] T\+[\d.]+ KEYREQ (\d+)(?: keys=([0-9,]+))?')) {
                    $n = $m.Groups[1].Value
                    if ($sent.ContainsKey($n)) { continue }
                    $sent[$n] = $true
                    # human case: the Factory's slot-3 key; armory case: the logged key path.
                    $keys = if ($m.Groups[2].Success) { $m.Groups[2].Value -split ',' } else { @("3") }
                    Start-Sleep -Milliseconds 700   # let the selection reach the command panel
                    foreach ($k in $keys) {
                        $before = if (Test-Path $shimLog) { (Get-Item $shimLog).Length } else { 0 }
                        Send-BZRClientKeyFocused -ProcessId $p.Id -VirtualKey ([int][char]$k) | Out-Null
                        Start-Sleep -Milliseconds 900
                        # Menu decision lines this key produced (shows which page holds a gated entry).
                        $menu = ""
                        if (Test-Path $shimLog) {
                            $fs2 = [System.IO.File]::Open($shimLog, 'Open', 'Read', 'ReadWrite')
                            try {
                                if ($fs2.Length -gt $before) { $fs2.Seek($before, 'Begin') | Out-Null } else { $fs2.Seek(0, 'End') | Out-Null }
                                $menu = ((New-Object System.IO.StreamReader($fs2)).ReadToEnd() -split "`n" |
                                    Where-Object { $_ -match 'menu slot|requires' }) -join ' | '
                            } finally { $fs2.Dispose() }
                        }
                        Write-Host "[$case] KEYREQ $n sent key '$k' -> $menu"
                    }
                }
            }
        } else {
            $ok = $p.WaitForExit($RunSeconds * 1000)
        }
        if (-not $ok) { Stop-BZRGame -Id $p.Id }
        $run = Join-Path $OutputRoot $case
        New-Item -ItemType Directory -Force -Path $run | Out-Null
        # Steam (old winmm) writes BZLogger in the game root, GOG under logs\: take the newer one.
        $bz = @((Join-Path $GameRoot "BZLogger.txt"), (Join-Path $logRoot "BZLogger.txt")) |
            Where-Object { Test-Path $_ } | Sort-Object { (Get-Item $_).LastWriteTime } -Descending | Select-Object -First 1
        if ($bz) { Copy-Item $bz (Join-Path $run "BZLogger.txt") -Force }
        $cr = Join-Path $logRoot "openshim_crash.log"
        if (Test-Path $cr) { Copy-Item $cr (Join-Path $run "openshim_crash.log") -Force }
        if (Test-Path $shimLog) {
            $fs = [System.IO.File]::Open($shimLog, 'Open', 'Read', 'ReadWrite')
            try {
                # The shim rotates openshim.log at launch, so the file now holds only this run.
                $fs.Seek(0, "Begin") | Out-Null
                $sr = New-Object System.IO.StreamReader($fs)
                [System.IO.File]::WriteAllText((Join-Path $run "openshim.log"), $sr.ReadToEnd())
            } finally { $fs.Dispose() }
        }
        $results += [pscustomobject]@{ Case = $case; ExitedBy = $(if ($ok) { "self" } else { "stopped" }); ExitCode = $(if ($ok) { $p.ExitCode } else { "n/a" }) }
    }
} finally {
    try {
        foreach ($r in $restore) {
            if (Test-Path -LiteralPath $r.Bk) { Copy-Item -LiteralPath $r.Bk -Destination $r.Live -Force }
        }
        # Put addon\lcbench back exactly as it was (or remove it if it did not exist).
        Remove-Item -LiteralPath $mission -Recurse -Force -ErrorAction SilentlyContinue
        if ($mission_existed) { Copy-Item -LiteralPath $missionBk -Destination $mission -Recurse -Force }
        foreach ($r in $restore) {
            if ($hashBefore.ContainsKey($r.Live)) {
                $h = (Get-FileHash -LiteralPath $r.Live).Hash
                Write-Host ("restore {0}: {1}" -f (Split-Path $r.Live -Leaf), $(if ($h -eq $hashBefore[$r.Live]) { "OK" } else { "MISMATCH" }))
            }
        }
    } catch { Write-Host "cleanup error: $($_.Exception.Message)" }
}
$results | Format-Table | Out-String | Write-Host
Write-Host "Output: $OutputRoot"
