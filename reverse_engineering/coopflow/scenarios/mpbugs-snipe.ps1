# Sniper kill credit (mpbugs map, Run-BZRMpBugs.ps1 -Case Snipe).
#
# Stock: SniperShell::Hit only reports a snipe when the victim is remote, so
# sniping a craft the shooter's own machine owns (AI on the host) counts no
# kill and shows no message. [Fixes] SniperKillCredit credits it.
#
# Four shots at crewed AI tanks: each peer snipes one it owns, then one the
# other peer owns (credited by stock, so it must stay at exactly one). Every
# snipe is followed by rounds into the empty hull, which must add nothing.
# The rounds are built with exu.BuildOrdnance on the shooter's machine only;
# the weapon's own fire path and its replicated shell are not exercised.
param([ValidateSet('Stock','Fixed')][string]$Expect = 'Stock',
      [int]$HostClient = 0,
      [int]$ExtraShots = 4)

$guest = @(Get-CRFlowClientIndices | Where-Object { $_ -ne $HostClient })[0]
$C = @($HostClient, $guest)
$script:CRFlowSkipParity = $true # Not a presentation-stream case.

# The scoreboard's kill count, read from the game (GOG 2.2.301, fixed base).
# netPlayerByTeam is 0x009180E8. The scoreboard reads synced player property 15
# from the player's std::map at +0x10 (key +0x10 in the node, byte vector +0x14).
# NetPlayer +0x70 is not it: that tally stays on the machine that handled the kill.
Add-Type -ErrorAction SilentlyContinue -TypeDefinition @"
using System; using System.Runtime.InteropServices;
public static class CRFlowSnipeMem {
  [DllImport("kernel32.dll", SetLastError=true)] static extern IntPtr OpenProcess(int a, bool i, int pid);
  [DllImport("kernel32.dll", SetLastError=true)] static extern bool ReadProcessMemory(IntPtr h, IntPtr addr, byte[] buf, int n, out int read);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
  public static long ReadU32(int pid, long addr) {
    IntPtr h = OpenProcess(0x10, false, pid); if (h == IntPtr.Zero) return -2;
    try { byte[] b = new byte[4]; int r; if (!ReadProcessMemory(h, (IntPtr)addr, b, 4, out r) || r != 4) return -1;
      return (long)BitConverter.ToUInt32(b, 0); } finally { CloseHandle(h); }
  }
}
"@
function Get-Kills([int]$Client, [int]$Team) {
    $id = (Get-CRFlowClient $Client).pid
    $read = { param([long]$Address) $v = [CRFlowSnipeMem]::ReadU32($id, $Address)
              if ($v -lt 0) { throw "c${Client}: read failed at 0x$($Address.ToString('X'))" }; $v }
    $player = & $read (0x9180E8 + 4 * $Team)
    if ($player -eq 0) { throw "c${Client}: no NetPlayer for team $Team" }
    $head = & $read ($player + 0x10)
    if (((& $read ($head + 0xC)) -shr 8 -band 0xFF) -ne 1) { throw "c${Client}: property map head not recognised" }
    $node = & $read ($head + 4)
    for ($depth = 0; $depth -lt 32 -and $node -ne $head; $depth++) {
        $key = & $read ($node + 0x10)
        if ($key -eq 15) {
            $begin = & $read ($node + 0x14)
            if ((& $read ($node + 0x18)) - $begin -ne 4) { return 0 }
            $kills = & $read $begin
            if ($kills -gt 1000) { throw "c${Client}: implausible kill count $kills" }
            return $kills
        }
        $node = & $read ($node + $(if ($key -lt 15) { 8 } else { 0 }))
    }
    0 # No kill scored yet: the property does not exist.
}
$gameLog, $shimLog = @{}, @{}
foreach ($i in $C) {
    $gameLog[$i] = Get-CRFlowLogPath (Get-CRFlowClient $i)
    $shimLog[$i] = Join-Path (Get-CRFlowClient $i).dir 'logs\openshim.log'
}
# Both write their logs with a delay at times, so callers wait before reading.
function Get-Lines([string]$Path, [long]$Mark, [string]$Pattern) {
    @([regex]::Matches((Read-CRFlowShared $Path $Mark).Text, $Pattern) | ForEach-Object { $_.Value.Trim() })
}

$teams = @{}
Invoke-CRFlowStep 'teams, score table and fix state' {
    $state = @{}
    foreach ($i in $C) {
        $teams[$i] = [int](Invoke-CRFlow $i 'return GetTeamNum(GetPlayerHandle())')
        # CRCoop turns the stock kill messages off.
        if (-not (Invoke-CRFlow $i 'return BugShowKillMessages()')) { throw "c${i}: kill messages stayed off" }
    }
    foreach ($i in $C) {
        $installed = @(Get-Lines $shimLog[$i] 0 '\[SNIPECREDIT\][^\r\n]*')
        $state["c$i"] = @{ team = $teams[$i]; snipecredit = $installed
                           kills = @($C | ForEach-Object { Get-Kills $i $teams[$_] }) }
    }
    $state
} | Out-Null

$cases = @(
    @{ name = 'host snipes a host-owned tank'; shooter = $HostClient; owner = $HostClient; x = 2480; z = 2700 },
    @{ name = 'guest snipes a guest-owned tank'; shooter = $guest; owner = $guest; x = 2560; z = 2700 },
    @{ name = 'guest snipes a host-owned tank'; shooter = $guest; owner = $HostClient; x = 2640; z = 2700 },
    @{ name = 'host snipes a guest-owned tank'; shooter = $HostClient; owner = $guest; x = 2720; z = 2700 }
)
foreach ($case in $cases) {
    $local = $case.shooter -eq $case.owner
    $outcome = Invoke-CRFlowStep $case.name {
        $placed = Invoke-CRFlow $case.owner "return BugPlaceSnipeVictim($($case.x), $($case.z))"
        Start-Sleep -Seconds 5
        $before, $gameMark, $shimMark = @{}, @{}, @{}
        foreach ($i in $C) {
            $before[$i] = Get-Kills $i $teams[$case.shooter]
            $gameMark[$i] = (Get-Item -LiteralPath $gameLog[$i]).Length
            $shimMark[$i] = (Get-Item -LiteralPath $shimLog[$i]).Length
        }
        $aimed = Invoke-CRFlow $case.shooter "return BugSnipe($($case.x), $($case.z), $ExtraShots)"
        if ([bool]$aimed.localHere -ne $local) { throw "victim ownership is wrong on the shooter: $($aimed | ConvertTo-Json -Compress)" }
        $end = Wait-CRFlow $case.shooter 'local s = BugSnipeState(); return not s.firing and s' -TimeoutSeconds 40
        if (-not $end.pilotGone) { throw "no round reached the pilot: $($end | ConvertTo-Json -Compress)" }
        Start-Sleep -Seconds 6
        $peers = @{}
        foreach ($i in $C) {
            $peers["c$i"] = @{
                killsAdded = (Get-Kills $i $teams[$case.shooter]) - $before[$i]
                messages = @(Get-Lines $gameLog[$i] $gameMark[$i] '(?i)Chat Message:[^\r\n]*sniped[^\r\n]*')
                snipecredit = @(Get-Lines $shimLog[$i] $shimMark[$i] '\[SNIPECREDIT\][^\r\n]*')
            }
        }
        @{ placed = $placed; aimed = $aimed; state = $end; peers = $peers }
    }
    $mine = $outcome.peers["c$($case.shooter)"]
    $theirs = $outcome.peers["c$(@($C | Where-Object { $_ -ne $case.shooter })[0])"]
    $want = if ($local -and $Expect -eq 'Stock') { 0 } else { 1 }
    Add-CRFlowCheck "$($case.name): shooter's score +$want on the shooter" ($mine.killsAdded -eq $want) $outcome.peers
    Add-CRFlowCheck "$($case.name): shooter's score +$want on the other peer" ($theirs.killsAdded -eq $want) $theirs
    Add-CRFlowCheck "$($case.name): $want kill message on the shooter" ($mine.messages.Count -eq $want) $mine.messages
    Add-CRFlowCheck "$($case.name): $want kill message on the other peer" ($theirs.messages.Count -eq $want) $theirs.messages
    if ($local) {
        $credits = @($mine.snipecredit | Where-Object { $_ -match '-> credit' }).Count
        Add-CRFlowCheck "$($case.name): $want OpenShim credit line" ($credits -eq $want) $mine.snipecredit
    }
}
