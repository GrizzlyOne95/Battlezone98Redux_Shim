# [Fixes] LuaApiGuards, the parts that need a network game (#1288):
#   * Cockpit timer: the MultSTMission match clock must not replace a timer the
#     mission script started or stopped, and must still run once the script
#     hides its timer.
#   * Send: a function must be refused with a Lua error; 200 values or a table keyed by an object the receiver
#     lacks must arrive in order and must not crash the receiver.
# Any CR co-op mission. -ScenarioArgs @{ Expect = 'Stock' } with
# OPENSHIM_DISABLE_LUA_API_GUARDS=1 in the environment shows the stock defects; a
# stock receiver crashes, so give it one message: Send = 'many'. For an unpatched
# host and a patched guest, set BZRCOOP_INI_SET_C0=Fixes.LuaApiGuards=0 and pass
# SkipTimer = $true.
param([ValidateSet('Stock', 'Fixed')][string]$Expect = 'Fixed', [int]$HostClient = 0,
    [string[]]$Send = @('function', 'many', 'handlekey'), [switch]$SkipTimer)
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

foreach ($i in @($C | Where-Object { -not $SkipTimer })) {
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

# Each message once crashed a stock receiver or shifted its values.
$messages = [ordered]@{
    function  = @{ Lua = 'return Send(0, "~", 1, print, "after", { a = print, x = 2 }, 3)'; Want = '5|1|false|after|x=2|3' }
    many      = @{ Lua = 'local t = {} for i = 1, 200 do t[i] = i % 100 + 1 end return Send(0, "~", unpack(t))'; Want = '200|2|3|4|x=-|1' }
    # Map objects have no network id and resolve by label, so one relabelled on the
    # host alone does not exist for the guest: its key arrives as nil.
    handlekey = @{ Lua = 'local h for o in AllObjects() do if GetClassLabel(o) == "geyser" then h = o break end end local old = GetLabel(h) SetLabel(h, "luaguard_hostonly") local ok = Send(0, "~", 1, 2, "after", { [h] = 1, x = 2 }, 3) SetLabel(h, old or "") return ok'; Want = '5|1|2|after|x=2|3' }
    # Needs a host with Fixes.LuaSendLengthUnsigned=0 too. The length wraps to 44; the
    # bytes after it read as nested tables that run past the message. Dropped whole.
    # Stock gets nothing either, but the guest then hangs on exit (so does handlekey).
    wrapped   = @{ Lua = 'return Send(0, "~", string.rep("x", 44) .. "\191\255" .. string.rep("\33\191\255", 84) .. "!!")'; Want = 'nothing' }
}
if ($fixed) {
    # Since #1383 a function is refused with a Lua error, nothing is sent, and the next message is intact.
    $messages['function'].Lua = 'if pcall(Send, 0, "~", 1, print) or pcall(Send, 0, "~", 1, { a = print }) then error("Send accepted a function") end return Send(0, "~", 1, false, "after", { x = 2 }, 3)'
}
foreach ($name in $Send) {
    $message = $messages[$name]
    Invoke-CRFlowStep "Send: $name" {
        foreach ($g in $guests) {
            [void](Invoke-CRFlow $g @'
_G.LuaGuardGot = nil
if not _G.LuaGuardOld then
    _G.LuaGuardOld = _G.Receive or function() end
    _G.Receive = function(from, kind, ...)
        if kind ~= "~" then return _G.LuaGuardOld(from, kind, ...) end
        local n = select("#", ...)
        local a, b, c, t = ...
        _G.LuaGuardGot = table.concat({ n, tostring(a), tostring(b), tostring(c),
            "x=" .. (type(t) == "table" and tostring(t.x) or "-"), tostring((select(n, ...))) }, "|")
    end
end
return true
'@)
        }
        $sent = Invoke-CRFlow $H $message.Lua
        Start-Sleep -Seconds 3
        $out = @{ sent = $sent }
        foreach ($g in $guests) {
            $got = Invoke-CRFlow $g 'return _G.LuaGuardGot or "nothing"'
            if ($fixed) { Add-CRFlowCheck "c$g ${name}: every value in order" ($got -eq $message.Want) @{ got = $got; want = $message.Want } }
            elseif ($name -ne 'wrapped') { Add-CRFlowCheck "c$g ${name}: stock gets it wrong" ($got -ne $message.Want) @{ got = $got; want = $message.Want } }
            $out["c$g"] = $got
        }
        $out
    }
}
