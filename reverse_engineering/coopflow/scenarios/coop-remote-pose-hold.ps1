# Guest pins the host's craft 30 m up with exu.HoldRemotePose every frame for 8 s.
param([int]$HostClient = 0)
$H = $HostClient
$C = @(Get-CRFlowClientIndices)
$G = @($C | Where-Object { $_ -ne $H })[0]
Invoke-CRFlowStep 'mission running' {
    foreach ($c in $C) { Wait-CRFlowEvent $c attach -TimeoutSeconds 120 | Out-Null }
    Wait-CRFlow $H 'return role().ready and M.coopMissionStarted' -TimeoutSeconds 120 | Out-Null
    Wait-CRFlow $G 'return role().ready and M.coopMissionStarted' -TimeoutSeconds 90 | Out-Null
    Start-Sleep -Seconds 15; 'ready'
}
$hostTeam = Invoke-CRFlow $H 'return GetTeamNum(GetPlayerHandle())'
$find = "local t; for h in AllObjects() do if IsValid(h) and IsCraft(h) and GetTeamNum(h)==$hostTeam and h~=GetPlayerHandle() and GetOdf(h):find('tank') then t=h break end end"
$alt = "$find; if not t then return 'no host craft' end local p=GetPosition(t); return {odf=GetOdf(t), above=p.y-GetTerrainHeightAndNormal(p)}"
function Show($tag) { $r = Invoke-CRFlow $G $alt; Write-Host "== $tag guest: $($r | ConvertTo-Json -Compress)"; $r }
Invoke-CRFlowStep 'before' { Show before | Out-Null; 'ok' }
Invoke-CRFlowStep 'arm hold on guest' {
    $lua = @"
local exu = require('exu')
$find
if not t then return 'no host craft' end
local m = GetTransform(t); m.posit_y = m.posit_y + 30
PH = { n = 0, ok = 0, left = 8 }
local old = _G.Update
_G.Update = function(dt, ...)
  if PH.left > 0 then PH.left = PH.left - (dt or 0.05); PH.n = PH.n + 1; if exu.HoldRemotePose(t, m) then PH.ok = PH.ok + 1 end end
  if old then return old(dt, ...) end
end
return 'armed ' .. GetOdf(t)
"@
    $r = Invoke-CRFlow $G $lua; Write-Host $r; $r
}
Invoke-CRFlowStep 'held' { Start-Sleep -Seconds 3; Show held | Out-Null; 'ok' }
Invoke-CRFlowStep 'released' { Start-Sleep -Seconds 12; Show released | Out-Null; $s = Invoke-CRFlow $G 'return PH'; Write-Host "== calls $($s | ConvertTo-Json -Compress)"; 'ok' }
Invoke-CRFlowStep 'host is unaffected for an own craft' {
    $r = Invoke-CRFlow $H "local exu=require('exu'); local me=GetPlayerHandle(); return tostring(exu.HoldRemotePose(me, GetTransform(me)))"
    Write-Host "== host hold on own craft returns $r"; 'ok'
}
