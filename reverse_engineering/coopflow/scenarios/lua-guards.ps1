# [Fixes] LuaApiGuards, the parts that need a network game (#1288):
#   * Cockpit timer: the MultSTMission match clock must not replace a timer the
#     mission script started or stopped, and must still run once the script
#     hides its timer.
#   * Send: a function argument must not shift the values after it.
# Any CR co-op mission. -ScenarioArgs @{ Expect = 'Stock' } with
# OPENSHIM_DISABLE_LUA_API_GUARDS=1 in the environment shows the stock defects.
param([ValidateSet('Stock', 'Fixed')][string]$Expect = 'Fixed', [int]$HostClient = 0)
$H = $HostClient
$C = @(Get-CRFlowClientIndices)
$guests = @($C | Where-Object { $_ -ne $H })
$fixed = $Expect -eq 'Fixed'
$script:CRFlowSkipParity = $true   # timers are started by hand on each client

if (-not ('LuaGuardPoke' -as [type])) {
    Add-Type 'using System;using System.Runtime.InteropServices;public static class LuaGuardPoke{[DllImport("kernel32.dll")]public static extern bool WriteProcessMemory(IntPtr h,IntPtr a,byte[] b,int n,out IntPtr w);}'
}
# CockpitTimer::shown, what the player's clock key toggles (2.2.301).
function Show-Clock([int]$Client, [byte]$On) {
    $p = Get-Process -Id (Get-CRFlowClient $Client).pid
    $n = [IntPtr]::Zero
    if (-not [LuaGuardPoke]::WriteProcessMemory($p.Handle, [IntPtr]0x978372, [byte[]]@($On), 1, [ref]$n)) { throw "c$Client clock flag write failed" }
}

Invoke-CRFlowStep 'mission running on every client' {
    foreach ($i in $C) {
        [void](Wait-CRFlowEvent $i attach -TimeoutSeconds 120)
        [void](Wait-CRFlow $i 'return role().ready and M.coopMissionStarted' -TimeoutSeconds 120)
    }
    'ready'
}

foreach ($i in $C) {
    Invoke-CRFlowStep "c${i}: script timer" {
        [void](Invoke-CRFlow $i 'StartCockpitTimer(5000) return true')
        Start-Sleep -Seconds 5
        $run = Invoke-CRFlow $i 'return { timer = GetCockpitTimer(), time = GetTime() }'
        [void](Invoke-CRFlow $i 'StartCockpitTimer(5000) StopCockpitTimer() return true')
        Start-Sleep -Seconds 4
        $stop = Invoke-CRFlow $i 'return { timer = GetCockpitTimer(), time = GetTime() }'
        Add-CRFlowCheck "c$i countdown kept by the script = $fixed" (($run.timer -gt 4900 -and $run.timer -lt 5000) -eq $fixed) $run
        Add-CRFlowCheck "c$i stopped timer holds = $fixed" (($stop.timer -ge 4999) -eq $fixed) $stop
        [void](Invoke-CRFlow $i 'HideCockpitTimer() return true')
        Show-Clock $i 1
        Start-Sleep -Seconds 3
        $clock = Invoke-CRFlow $i 'return { timer = GetCockpitTimer() }'
        Start-Sleep -Seconds 3
        $later = Invoke-CRFlow $i 'return { timer = GetCockpitTimer() }'
        Show-Clock $i 0
        Add-CRFlowCheck "c$i match clock runs after the script hides its timer" ($clock.timer -lt 4000 -and $later.timer -gt $clock.timer) @{ first = $clock; later = $later }
        @{ run = $run; stop = $stop; clock = $clock; later = $later }
    }
}

Invoke-CRFlowStep 'Send with a function, top level and inside a table' {
    foreach ($g in $guests) {
        [void](Invoke-CRFlow $g @'
local old = _G.Receive
_G.Receive = function(from, kind, ...)
    if kind ~= "~" then if old then return old(from, kind, ...) end return end
    local a, b, c, t, e = ...
    local isTable = type(t) == "table"
    _G.LuaGuardGot = { n = select("#", ...), a = tostring(a), b = tostring(b), c = tostring(c), e = tostring(e),
        ta = isTable and tostring(t.a) or "-", tb = isTable and tostring(t.b) or "-" }
end
return true
'@)
    }
    [void](Invoke-CRFlow $H 'return Send(0, "~", 1, print, "after", { a = print, b = 2 }, 3)')
    Start-Sleep -Seconds 3
    $out = @{}
    foreach ($g in $guests) {
        $got = Invoke-CRFlow $g 'return _G.LuaGuardGot or { n = -1 }'
        $inOrder = $got.n -eq 5 -and $got.a -eq '1' -and $got.b -eq 'false' -and $got.c -eq 'after' -and $got.ta -eq 'false' -and $got.tb -eq '2' -and $got.e -eq '3'
        if ($fixed) { Add-CRFlowCheck "c$g received every value in order" $inOrder $got }
        else { Add-CRFlowCheck "c$g shows the stock shift" (-not $inOrder) $got }
        $out["c$g"] = $got
    }
    $out
}
