# Co-op teammate markers: the guest stands in front of the host, 60 m and then 500 m away, and the
# newest rendered frames of both clients are copied to the run folder for a look. Start the run with
# OPENSHIM_FRAME_CAPTURE set to a list of frame numbers (DX11); the checks themselves only cover the
# Lua state, whether the marker is drawn is judged from the pictures.
param([int]$HostClient = 0, [int]$GuestClient = 1)
$H, $G = $HostClient, $GuestClient
$script:CRFlowSkipParity = $true
$shots = $script:CRFlowRun.shots
function Copy-Frames([string]$Label, [int]$Count = 4) {
    Start-Sleep -Seconds 6
    foreach ($c in $H, $G) {
        $n = 0
        Get-ChildItem (Join-Path (Get-CRFlowClient $c).dir 'logs\openshim_frame_*.png') | Sort-Object LastWriteTime -Descending |
            Select-Object -Skip 1 -First $Count | ForEach-Object { Copy-Item -LiteralPath $_.FullName (Join-Path $shots "$Label-c$c-$n.png"); $n++ }
    }
}
function Move-GuestAhead([double]$Meters) {
    $p = Invoke-CRFlow $H 'local p, f = GetPosition(me()), GetFront(me()); local n = math.sqrt(f.x*f.x + f.z*f.z); return { x = p.x, z = p.z, fx = f.x/n, fz = f.z/n }'
    $x, $z = ($p.x + $p.fx * $Meters), ($p.z + $p.fz * $Meters)
    Invoke-CRFlow $G ("local x, z = $x, $z; local y = GetTerrainHeightAndNormal(SetVector(x, 0, z)); SetPosition(me(), SetVector(x, y + 4, z)); SetVelocity(me(), SetVector(0, 0, 0)); return true") | Out-Null
}
Invoke-CRFlowStep 'both clients are in the mission' {
    foreach ($c in $H, $G) { Wait-CRFlowEvent $c attach -TimeoutSeconds 120 | Out-Null }
    Wait-CRFlow $H 'return M.coopMissionStarted and role().ready' -TimeoutSeconds 120 | Out-Null
    Start-Sleep -Seconds 5
    $true
}
Invoke-CRFlowStep 'overlay state with the guest 60 m ahead' {
    Move-GuestAhead 60
    Invoke-CRFlow $H @'
_G.arrowTrace = { pos = 0, show = 0, hide = 0 }
for fn, key in pairs({ SetOverlayPosition = "pos", ShowOverlayElement = "show", HideOverlayElement = "hide", HideOverlay = "hideAll", ShowOverlay = "showAll" }) do
    local old = exu[fn]
    exu[fn] = function(n, a, b)
        local ok = old(n, a, b)
        if tostring(n):find("PlayerArrows") then local t = _G.arrowTrace; t[key] = (t[key] or 0) + 1; if fn == "SetOverlayPosition" and not n:find("Root") then t.last = n .. " " .. a .. "," .. b .. " " .. tostring(ok) end end
        return ok
    end
end
return true
'@ | Out-Null
    Start-Sleep -Seconds 3
    $s = Invoke-CRFlow $H @'
local PC = require("PersistentConfig"); local g
for id, p in pairs(CRCoop.GetPlayers()) do if id ~= CRCoop.GetLocalPlayerId() then g = p.handle end end
local x, y, d = exu.WorldToScreen(g); local p = GetPosition(g); local x2, y2, d2 = exu.WorldToScreen({ x = p.x, y = p.y, z = p.z })
local w, h = exu.GetGameResolution(); local t = _G.arrowTrace
return { hx = x, hy = y, hd = d, tx = x2, ty = y2, td = d2, w = w, h = h, ptype = type(p), pause = exu.IsPauseMenuOpen(), esc = exu.GetGameKey("ESCAPE"),
  arrows = PC.CoopPlayerArrows.IsShown(), bars = PC.CoopPartnerBars.IsShown(), root = exu.HasOverlayElement("CR/PlayerArrows/Root"),
  pos = t.pos, show = t.show, hide = t.hide, hideAll = t.hideAll, showAll = t.showAll, last = t.last }
'@
    $s
}
foreach ($m in 60, 500) {
    Invoke-CRFlowStep "guest $m m ahead of the host: marker pictures" {
        Move-GuestAhead $m
        Copy-Frames "at$m"
        $s = Invoke-CRFlow $H 'local c = CRCoop.GetComms(); return { arrows = c.PlayerArrowsOn(), bars = c.PartnerBarsOn() }'
        if (-not $s.arrows) { throw 'player arrows are off' }
        $s
    }
}
Invoke-CRFlowStep 'PDA rows: stock markers on, then player arrows off' {
    Move-GuestAhead 60
    Invoke-CRFlow $H 'CRCoop.GetComms().SetMarkers(true); return true' | Out-Null
    Copy-Frames 'stock-and-arrow' 2
    Invoke-CRFlow $H 'CRCoop.GetComms().SetPlayerArrows(false); return true' | Out-Null
    Copy-Frames 'arrows-off' 2
    $true
}
