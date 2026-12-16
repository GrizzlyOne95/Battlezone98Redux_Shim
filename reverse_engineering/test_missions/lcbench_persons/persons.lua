-- Person and gun tower orders (RtsPersonOrders = 1, RtsGunTowerOrders = 1; Docs/RTS_COMMANDS.md 11e, 11f).
-- Replace addon\lcbench\lcbench.lua for the run (back it up first). Space is the reticle's action: select, go to, attack.
--  K = next stage: 1 clear the soldier away so the reticle is on open ground   2 an empty tank 25 m from the soldiers
--   3 a powered gun tower ahead   4 an enemy in front of the tower   5 remove that enemy, another one 120 m off to the side
local t0, last, h, stage = nil, -1, {}, 0
local function say(s) print(string.format("[PERSONS] t=%.0f %s", t0 and GetTime() - t0 or 0, s)) end
local function at(ahead, side)
  local p = SetVector(h.home.x + h.f.x * ahead + h.f.z * side, 0, h.home.z + h.f.z * ahead - h.f.x * side)
  p.y = GetTerrainHeightAndNormal(p); return p
end
local function own(odf, a, s) local u = BuildObject(odf, 1, at(a, s)); if u then SetIndependence(u, 0) else say("FAIL could not build " .. odf) end; return u end
local stages = {
  function() h.hold = false; SetPosition(h.sol1, at(20, 12)) end,
  function() h.empty = BuildObject("avtank", 1, at(20, 35)); RemovePilot(h.empty) end,
  function() for _, n in ipairs({ "sol1", "sol2", "empty" }) do if IsValid(h[n]) then RemoveObject(h[n]) end end
    h.power = own("abspow", 40, 50); h.tower = own("abtowe", 34, 0) end,
  function() h.foe = BuildObject("svtank", 2, at(17, 0)); SetIndependence(h.foe, 0) end,
  function() if IsValid(h.foe) then RemoveObject(h.foe) end; h.foe2 = BuildObject("svtank", 2, at(60, 110)); SetIndependence(h.foe2, 0) end,
}
function GameKey(k) if k == "K" and stages[stage + 1] then stage = stage + 1; say("stage " .. stage); stages[stage]() end end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then
    t0 = GetTime(); h.home = GetPosition(me); local f = GetFront(me); local n = math.sqrt(f.x * f.x + f.z * f.z); h.f = { x = f.x / n, z = f.z / n }
    h.sol1 = own("assold", 25, 0); h.hold = true; h.sol2 = own("assold", 20, 18)
  end
  if h.hold then local p = at(25, 0); p.y = p.y + 1.3; SetPosition(h.sol1, p); SetVelocity(h.sol1, SetVector(0, 0, 0)) end -- up into the crosshair
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  local s = ""
  for _, n in ipairs({ "sol1", "sol2", "empty", "tower", "foe", "foe2" }) do
    local u = h[n]
    if u then
      local p = IsValid(u) and GetPosition(u)
      s = s .. " | " .. n .. " " .. (p and string.format("%.0f,%.0f hp%.0f am%.0f cmd%d%s%s", p.x - h.home.x, p.z - h.home.z, GetCurHealth(u), GetCurAmmo(u), GetCurrentCommand(u),
        IsSelected(u) and " SEL" or "", n == "empty" and (IsAliveAndPilot and IsAliveAndPilot(u) and " manned" or " empty") or "") or "gone")
    end
  end
  say(s)
end
