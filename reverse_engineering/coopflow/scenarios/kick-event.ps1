# Does a kicked player reach the host script's DeletePlayer? (#1288)
# -Mode Leave closes the guest as a player would: the control, which must fire.
# -Mode Kick drops the host's auto-kick limits in memory, so the stock ping check
# kicks the guest. Set OPENSHIM_AUTOKICK_RELAX=0 in the environment, or OpenShim's
# network tuning writes its own limits back. Any CR co-op mission, two clients (GOG Redux 2.2.301).
# -Expect Stock: the kick fires no event. Fixed: exactly one, with the team.
param([ValidateSet('Kick', 'Leave')][string]$Mode = 'Kick', [ValidateSet('Stock', 'Fixed')][string]$Expect = 'Stock',
    [int]$HostClient = 0, [int]$WatchSeconds = 60)
$H = $HostClient
$C = @(Get-CRFlowClientIndices)
$guest = @($C | Where-Object { $_ -ne $H })[0]
$script:CRFlowSkipParity = $true # the guest leaves

if (-not ('KickPoke' -as [type])) {
    Add-Type 'using System;using System.Runtime.InteropServices;public static class KickPoke{[DllImport("kernel32.dll")]public static extern bool WriteProcessMemory(IntPtr h,IntPtr a,byte[] b,int n,out IntPtr w);[DllImport("kernel32.dll")]public static extern bool ReadProcessMemory(IntPtr h,IntPtr a,byte[] b,int n,out IntPtr r);}'
}

# Size of the engine's map of players, this one included.
function Read-Int($Process, [uint32]$Address) {
    $b = New-Object byte[] 4; $n = [IntPtr]::Zero
    if (-not [KickPoke]::ReadProcessMemory($Process.Handle, [IntPtr][int64]$Address, $b, 4, [ref]$n)) { return -1 }
    [BitConverter]::ToUInt32($b, 0)
}
function Get-PlayerCount($Process) { [int](Read-Int $Process 0x9C8FBC) }
# What the auto-kick check compares, for both ends of the player map.
function Get-KickInputs($Process) {
    $out = "hosting=$((Read-Int $Process 0x917F78) -band 0xFF) limits=$((0x8E8D0C, 0x8E8CF8, 0x8E8BFC, 0x8E8CE4 | ForEach-Object { Read-Int $Process $_ }) -join '/')"
    $map = Read-Int $Process 0x9C8FB8
    foreach ($end in 0, 8) {
        $player = Read-Int $Process ((Read-Int $Process ($map + $end)) + 0x14)
        $out += " [id=$((Read-Int $Process ($player + 0x28)) -band 0xFFFF) start=$(Read-Int $Process ($player + 0x40)) over=$(Read-Int $Process ($player + 0x44)) pings=$(Read-Int $Process ($player + 0x94)) ping0=$(Read-Int $Process ($player + 0x9C)) replies=$((Read-Int $Process ($player + 0x1B0)) -band 0x3FF)]"
    }
    $out
}

Invoke-CRFlowStep 'mission running on every client' {
    foreach ($i in $C) {
        [void](Wait-CRFlowEvent $i attach -TimeoutSeconds 120)
        [void](Wait-CRFlow $i 'return role().ready and M.coopMissionStarted' -TimeoutSeconds 120)
    }
    Invoke-CRFlow $H @'
_G.KickSeen = {}
local old = _G.DeletePlayer
_G.DeletePlayer = function(id, name, team)
    _G.KickSeen[#_G.KickSeen + 1] = tostring(id) .. ":" .. tostring(team)
    if old then return old(id, name, team) end
end
return true
'@
}

Invoke-CRFlowStep "guest goes: $Mode" {
    $log = Join-Path (Get-CRFlowClient $H).dir 'logs\BZLogger.txt'
    $mark = (Get-Item -LiteralPath $log).Length
    $hostProcess = Get-Process -Id (Get-CRFlowClient $H).pid
    $script:CRFlowExpectedExit += (Get-CRFlowClient $guest).pid
    $before = Get-PlayerCount $hostProcess
    $inputs = @()
    if ($Mode -eq 'Leave') { Stop-BZRGame -Id (Get-CRFlowClient $guest).pid -NoForce }
    $seen = ''; $lines = @(); $goneAt = $null
    $deadline = (Get-Date).AddSeconds($WatchSeconds)
    while ((Get-Date) -lt $deadline) {
        if ($Mode -eq 'Kick') {
            # AutoKickStart, AutoKickPing, AutoKickLoss, AutoKickTime.
            foreach ($a in 0x8E8D0C, 0x8E8CF8, 0x8E8BFC, 0x8E8CE4) {
                $n = [IntPtr]::Zero
                if (-not [KickPoke]::WriteProcessMemory($hostProcess.Handle, [IntPtr]$a, [byte[]]@(0, 0, 0, 0), 4, [ref]$n)) { throw 'auto-kick limit write failed' }
            }
        }
        Start-Sleep -Seconds 2
        $fs = [IO.File]::Open($log, 'Open', 'Read', 'ReadWrite')
        try { [void]$fs.Seek($mark, 'Begin'); $text = (New-Object IO.StreamReader($fs)).ReadToEnd() } finally { $fs.Dispose() }
        $lines = @($text -split "`n" | Where-Object { $_ -match 'kick|left the game|has left|DeletePlayer|removed' } | Select-Object -First 12)
        $seen = Invoke-CRFlow $H 'return table.concat(_G.KickSeen, ",")'
        if ($inputs.Count -lt 5) { $inputs += Get-KickInputs $hostProcess }
        $after = Get-PlayerCount $hostProcess
        if (-not $goneAt -and $after -lt $before) { $goneAt = Get-Date }
        if ($goneAt -and ((Get-Date) - $goneAt).TotalSeconds -gt 15) { break }
    }
    $count = @("$seen" -split ',' | Where-Object { $_ }).Count
    $want = if ($Mode -eq 'Kick' -and $Expect -eq 'Stock') { 0 } else { 1 }
    Add-CRFlowCheck "the host dropped the guest ($before players, then $after)" ($before -eq 2 -and $after -eq 1) @{ log = $lines; inputs = $inputs }
    Add-CRFlowCheck "host DeletePlayer events: $want" ($count -eq $want) @{ seen = $seen }
    @{ seen = $seen; log = $lines }
}
