<#
.SYNOPSIS
Live A/B for #1609: the pause-menu Restart button keeps the active campaign.

.DESCRIPTION
Run in Windows PowerShell 5.1 (BZRWindowInput.ps1 needs it). Launches the game
to the main menu (windowed, background), drives Single Player > Custom
Campaign > first picker row > Launch > briefing Launch with posted clicks,
waits in the mission, then presses Esc and clicks Restart. Reads the active
campaign key (std::string at 0x0094FEE0) and OldMissionMode (0x00918314)
from game memory before and after the restart.

-Arm Fix deploys this worktree's plugins\openshim.dll and scripts\patches.json
(backed up and hash-restored). -Arm Control leaves the installed build in
place (it carries the old restart handler). Save\ is backed up and restored.

.EXAMPLE
powershell -NoProfile -File reverse_engineering\run_restart_campaign.ps1 -Arm Fix
#>
param(
    [ValidateSet('Fix', 'Control')][string]$Arm = 'Fix',
    [string]$GameRoot = 'C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux',
    [int]$PickerRow = 0,
    # Us = stock US campaign; Custom = Custom Campaign picker (archive-style replay, OldMissionMode 1).
    [ValidateSet('Us', 'Custom')][string]$Path = 'Us'
)
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$out = Join-Path $env:TEMP ('bzr-restart1609-{0}-{1}' -f $Arm, (Get-Date -Format 'yyyyMMdd_HHmmss'))
New-Item -ItemType Directory -Force -Path $out | Out-Null
$results = Join-Path $out 'results.txt'
function Note([string]$m) { $line = '{0} {1}' -f (Get-Date -Format 'HH:mm:ss'), $m; Write-Host $line; Add-Content -LiteralPath $results -Value $line }
Note "START arm=$Arm path=$Path out=$out"

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class RestartProbe {
    [DllImport("kernel32.dll")] static extern IntPtr OpenProcess(int a, bool i, int pid);
    [DllImport("kernel32.dll")] static extern bool ReadProcessMemory(IntPtr h, IntPtr addr, byte[] buf, int n, out int read);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
    [DllImport("user32.dll")] static extern bool GetClientRect(IntPtr h, out RECT r);
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    public static byte[] Read(int pid, uint addr, int n) {
        IntPtr h = OpenProcess(0x0410, false, pid);
        if (h == IntPtr.Zero) return null;
        try { var b = new byte[n]; int r; return ReadProcessMemory(h, new IntPtr(addr), b, n, out r) && r == n ? b : null; }
        finally { CloseHandle(h); }
    }
    public static uint U32(int pid, uint addr) { var b = Read(pid, addr, 4); return b == null ? 0xFFFFFFFF : BitConverter.ToUInt32(b, 0); }
    public static string StdString(int pid, uint addr) {
        var b = Read(pid, addr, 24);
        if (b == null) return "<unreadable>";
        uint size = BitConverter.ToUInt32(b, 16), cap = BitConverter.ToUInt32(b, 20);
        if (size > 260) return "<bad size " + size + ">";
        byte[] data = b;
        if (cap > 15) { data = Read(pid, BitConverter.ToUInt32(b, 0), (int)size); if (data == null) return "<unreadable heap>"; }
        return System.Text.Encoding.ASCII.GetString(data, 0, (int)size);
    }
    public static int[] Client(IntPtr hwnd) { RECT r; GetClientRect(hwnd, out r); return new[] { r.R - r.L, r.B - r.T }; }
}
'@

$gameExe = Join-Path $GameRoot 'battlezone98redux.exe'
$files = @()
if ($Arm -eq 'Fix') {
    $files = @(
        @{ Src = (Join-Path $repoRoot 'bin\Release\plugins\openshim.dll'); Dst = (Join-Path $GameRoot 'plugins\openshim.dll') },
        @{ Src = (Join-Path $repoRoot 'scripts\patches.json'); Dst = (Join-Path $GameRoot 'openshim\patches.json') }
    )
}
$iniPath = Join-Path $GameRoot 'openshim\openshim.ini'
$bak = Join-Path $out 'bak'; New-Item -ItemType Directory -Force -Path $bak | Out-Null
$lock = Join-Path $GameRoot 'bzr_livetest.lock'
$lockTaken = $false; $deployed = @(); $gamePid = 0; $iniHash = $null
$bzLogger = Join-Path $GameRoot 'logs\BZLogger.txt'
$shimLog = Join-Path $GameRoot 'logs\openshim.log'

function Get-Probe([int]$id) {
    # 0x0091831C: the campaign mission index the .bzn load looks up from the
    # campaign key (-1 = not a stock campaign mission); 0x009173B7: missionSave.
    $idx = [int64][RestartProbe]::U32($id, 0x0091831C); if ($idx -gt 0x7FFFFFFF) { $idx -= 4294967296 }
    $ms = ([RestartProbe]::U32($id, 0x009173B4) -shr 24) -band 0xFF
    'campaign="{0}" missionIndex={1} oldMissionMode={2} missionSave={3}' -f [RestartProbe]::StdString($id, 0x0094FEE0), $idx, [RestartProbe]::U32($id, 0x00918314), $ms
}
function Get-ScreenType([int]$id) { [RestartProbe]::U32($id, 0x00918328) }
function LogHas([string]$pattern, [long]$from) {
    if (-not (Test-Path -LiteralPath $bzLogger)) { return $false }
    $fs = [IO.File]::Open($bzLogger, 'Open', 'Read', 'ReadWrite')
    try { if ($fs.Length -le $from) { return $false }; $fs.Position = $from; $t = (New-Object IO.StreamReader($fs)).ReadToEnd() } finally { $fs.Dispose() }
    return $t -match $pattern
}
function LogLen { if (Test-Path -LiteralPath $bzLogger) { (Get-Item -LiteralPath $bzLogger).Length } else { 0 } }
# Shell controls authored at 1280x720, scaled by h/720, anchored C(entre)/R(ight)/L(eft).
function ShellClick([int]$id, $hwnd, [int]$x, [int]$y, [string]$anchor) {
    $wh = [RestartProbe]::Client($hwnd); $w = $wh[0]; $h = $wh[1]; $s = $h / 720.0
    $px = switch ($anchor) { 'C' { ($x - 640) * $s + $w / 2 } 'R' { $w - (1280 - $x) * $s } default { $x * $s } }
    Send-BZRClientClick $id ([int]$px) ([int]($y * $s))
}
# Advance a shell step: click, then wait up to $waitS for $pattern in
# BZLogger.txt (written after this step began); click again up to $clicks times.
# An unfocused shell builds widgets 10-45 s after the screen is created, and a
# repeated click on the next screen would land on whatever is there, so each
# click waits for its own result.
function Step([int]$id, $hwnd, [string]$name, [int]$x, [int]$y, [string]$anchor, [string]$pattern, [int]$waitS, [int]$clicks) {
    $from = LogLen
    for ($c = 0; $c -lt $clicks; $c++) {
        ShellClick $id $hwnd $x $y $anchor
        $deadline = (Get-Date).AddSeconds($waitS)
        while ((Get-Date) -lt $deadline) {
            Start-Sleep -Seconds 2
            if (-not (Get-Process -Id $id -ErrorAction SilentlyContinue)) { throw 'game exited' }
            if (LogHas $pattern $from) { Note "step $name ok after $($c + 1) click(s)"; return $true }
        }
    }
    Note "FAIL-FIXTURE step ${name}: no '$pattern' after $clicks click(s)"
    return $false
}

try {
    if (Get-Process battlezone98redux -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($GameRoot, [StringComparison]::OrdinalIgnoreCase) }) { throw 'a game from this install is already running' }
    try { $fs = [IO.File]::Open($lock, 'CreateNew', 'Write', 'None') } catch { throw "live-test lock held: $(Get-Content -LiteralPath $lock -Raw -ErrorAction SilentlyContinue)" }
    $lockTaken = $true
    try { $b = [Text.Encoding]::UTF8.GetBytes("task: #1609 pause Restart keeps the campaign A/B arm $Arm (custom campaign via menus) | started: $(Get-Date -Format s) | session: OpenShim bug sweep 2026-12-19 pid=$PID"); $fs.Write($b, 0, $b.Length) } finally { $fs.Dispose() }

    $env:BZR_FORCE_WINDOWED = '1'
    $env:OPENSHIM_DISABLE_RAW_MOUSE_INPUT = '1'
    . (Join-Path $repoRoot 'reverse_engineering\BZRHarness.ps1')
    . (Join-Path $repoRoot 'reverse_engineering\BZRWindowInput.ps1')
    Assert-BZRSafeToLaunch

    $saveDir = Join-Path $GameRoot 'Save'; $saveBak = Join-Path $bak 'Save'
    if (Test-Path -LiteralPath $saveDir) { New-Item -ItemType Directory -Force -Path $saveBak | Out-Null; Get-ChildItem -LiteralPath $saveDir -File | ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $saveBak $_.Name) -Force } }

    # Menu driving needs RawMouseInput=0 (posted clicks); restored by hash.
    Copy-Item -LiteralPath $iniPath -Destination (Join-Path $bak 'openshim.ini.orig') -Force
    $iniHash = (Get-FileHash -LiteralPath $iniPath).Hash
    $iniText = [IO.File]::ReadAllText($iniPath)
    $iniText = [Text.RegularExpressions.Regex]::Replace($iniText, '(?m)^(\s*RawMouseInput\s*=\s*)\d+', '${1}0')
    [IO.File]::WriteAllText($iniPath, $iniText)

    foreach ($f in $files) {
        $f.Bak = Join-Path $bak ((Split-Path $f.Dst -Leaf) + '.orig')
        $f.Had = Test-Path -LiteralPath $f.Dst
        if ($f.Had) { Copy-Item -LiteralPath $f.Dst -Destination $f.Bak -Force; $f.Hash = (Get-FileHash -LiteralPath $f.Dst).Hash }
        Copy-Item -LiteralPath $f.Src -Destination $f.Dst -Force
        $deployed += $f
    }
    Note ("arm=$Arm plugins\openshim.dll sha256=" + (Get-FileHash -LiteralPath (Join-Path $GameRoot 'plugins\openshim.dll')).Hash)

    $p = Start-BZRGameProcess -FilePath $gameExe -ArgumentList '' -WorkingDirectory $GameRoot -PassThru
    $gamePid = $p.Id
    Note "launched pid $gamePid"
    $hwnd = [IntPtr]::Zero
    $launchTime = Get-Date
    $deadline = $launchTime.AddSeconds(240)
    # The log is rewritten at start: only trust it once it is newer than the launch.
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Seconds 2
        # Steam can hand the launch to a second process; adopt the game from
        # this install that started after the launch.
        $real = Get-Process battlezone98redux -ErrorAction SilentlyContinue | Where-Object {
            $_.Path -and $_.Path.StartsWith($GameRoot, [StringComparison]::OrdinalIgnoreCase) -and $_.StartTime -ge $launchTime.AddSeconds(-2) } |
            Sort-Object StartTime | Select-Object -Last 1
        if ($real -and $real.Id -ne $gamePid) { $p = $real; $gamePid = $real.Id; Note "game process is pid $gamePid" }
        $p.Refresh(); $hwnd = $p.MainWindowHandle
        if ($hwnd -ne [IntPtr]::Zero -and (Test-Path -LiteralPath $bzLogger) -and
            (Get-Item -LiteralPath $bzLogger).LastWriteTime -gt $launchTime -and (LogHas 'Creating screen of type 1\b' 0)) { break }
    }
    $client = [RestartProbe]::Client($hwnd)
    if ($hwnd -eq [IntPtr]::Zero -or $client[1] -lt 200) { Note "FAIL-FIXTURE no game window (hwnd=$hwnd client=$($client -join 'x'))"; return }
    Note ("main menu reached client=" + ($client -join 'x'))
    Start-Sleep -Seconds 10

    # Main menu > Single Player (screen 2) > the stock US campaign (screen 7,
    # same spot on the Single Player screen) > Launch until the mission plays.
    if (-not (Step $gamePid $hwnd 'SinglePlayer' 415 163 'C' 'Creating screen of type 2\b' 40 3)) { return }
    Start-Sleep -Seconds 8
    if ($Path -eq 'Us') {
        if (-not (Step $gamePid $hwnd 'UsCampaign' 415 163 'C' 'Creating screen of type 7\b' 40 3)) { return }
    } else {
        # Custom Campaign picker (32): first row, then Launch to the briefing (37).
        if (-not (Step $gamePid $hwnd 'CustomCampaign' 1138 25 'R' 'Creating screen of type 32\b' 40 3)) { return }
        Start-Sleep -Seconds 10
        ShellClick $gamePid $hwnd 400 (179 + 12 * $PickerRow) 'C'
        Start-Sleep -Seconds 3
        if (-not (Step $gamePid $hwnd 'PickerLaunch' 1138 25 'R' 'Creating screen of type 37\b' 40 3)) { return }
    }
    Start-Sleep -Seconds 8
    $before = LogLen
    if (-not (Step $gamePid $hwnd 'Launch' 1138 25 'R' 'Creating screen of type|Playing' 40 3)) { return }
    # The loading screen (23) comes first; give the load its time.
    $deadline = (Get-Date).AddSeconds(90)
    while ((Get-Date) -lt $deadline -and -not (LogHas 'Playing' $before)) { Start-Sleep -Seconds 2 }
    if (-not (LogHas 'Playing' $before)) {
        Start-Sleep -Seconds 8
        if (-not (Step $gamePid $hwnd 'Launch2' 1138 25 'R' 'Playing' 60 3)) { return }
    }
    Start-Sleep -Seconds 15
    Note ('PRE  ' + (Get-Probe $gamePid))

    $restartFrom = LogLen
    $wh = [RestartProbe]::Client($hwnd); $s = $wh[1] / 1080.0
    $rx = [int]($wh[0] / 2 + (719 - 720) * $s); $ry = [int](629 * $s)
    $done = $false
    for ($i = 0; $i -lt 4 -and -not $done; $i++) {
        Send-BZRMissionKey -ProcessId $gamePid -VirtualKey 27 -HoldMs 250
        Start-Sleep -Seconds 4
        Note "pause screen=$(Get-ScreenType $gamePid); clicking Restart at $rx,$ry"
        Send-BZRClientClick $gamePid $rx $ry
        Start-Sleep -Seconds 4
        $done = LogHas 'stopped due to restart button|Creating screen of type 23' $restartFrom
    }
    if (-not $done) { Note 'FAIL-FIXTURE restart button not reached'; return }
    Note 'restart clicked'
    Start-Sleep -Seconds 2
    Note ('MID  ' + (Get-Probe $gamePid))
    $deadline = (Get-Date).AddSeconds(120)
    $replayFrom = $restartFrom
    while ((Get-Date) -lt $deadline -and -not (LogHas 'Playing' $replayFrom)) { Start-Sleep -Seconds 2 }
    Start-Sleep -Seconds 15
    Note ('POST ' + (Get-Probe $gamePid))
    Note ("alive=" + [bool](Get-Process -Id $gamePid -ErrorAction SilentlyContinue))
}
finally {
    if ($gamePid -and (Get-Process -Id $gamePid -ErrorAction SilentlyContinue)) { try { Stop-BZRGame -Id $gamePid } catch { Write-Warning "Stop-BZRGame: $_" } }
    foreach ($log in 'BZLogger.txt', 'openshim.log') { $s2 = Join-Path $GameRoot "logs\$log"; if (Test-Path -LiteralPath $s2) { try { Copy-Item -LiteralPath $s2 -Destination (Join-Path $out $log) -Force } catch { } } }
    foreach ($f in $deployed) {
        try {
            if ($f.Had) { Copy-Item -LiteralPath $f.Bak -Destination $f.Dst -Force; Note "restored $(Split-Path $f.Dst -Leaf) hashOk=$((Get-FileHash -LiteralPath $f.Dst).Hash -eq $f.Hash)" }
            else { Remove-Item -LiteralPath $f.Dst -Force }
        } catch { Write-Warning "restore $($f.Dst): $_" }
    }
    if ($iniHash) { try { Copy-Item -LiteralPath (Join-Path $bak 'openshim.ini.orig') -Destination $iniPath -Force; Note "restored openshim.ini hashOk=$((Get-FileHash -LiteralPath $iniPath).Hash -eq $iniHash)" } catch { Write-Warning "ini restore: $_" } }
    try {
        $saveDir2 = Join-Path $GameRoot 'Save'; $saveBak2 = Join-Path $bak 'Save'
        if ((Test-Path -LiteralPath $saveDir2) -and (Test-Path -LiteralPath $saveBak2)) {
            Get-ChildItem -LiteralPath $saveDir2 -File | ForEach-Object { $sv = Join-Path $saveBak2 $_.Name; if (Test-Path -LiteralPath $sv) { Copy-Item -LiteralPath $sv -Destination $_.FullName -Force } else { Remove-Item -LiteralPath $_.FullName -Force } }
            Get-ChildItem -LiteralPath $saveBak2 -File | ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $saveDir2 $_.Name) -Force }
            Note 'Save restored'
        }
    } catch { Write-Warning "save restore: $_" }
    try { $null = Restore-BZROgreConfig -GameRoot $GameRoot } catch { Write-Warning "ogre restore: $_" }
    if ($lockTaken) { try { Remove-Item -LiteralPath $lock -Force -ErrorAction SilentlyContinue } catch { } }
    $shim = Join-Path $out 'openshim.log'
    if (Test-Path -LiteralPath $shim) { Select-String -LiteralPath $shim -Pattern '\[RESTART\]' | ForEach-Object { Note ('LOG ' + $_.Line.Trim()) } }
    $bzl = Join-Path $out 'BZLogger.txt'
    if (Test-Path -LiteralPath $bzl) { Select-String -LiteralPath $bzl -Pattern 'restart button|Loading mission|buildSingleIAResource' | Select-Object -Last 8 | ForEach-Object { Note ('BZL ' + $_.Line.Trim()) } }
    Note 'END'
}
