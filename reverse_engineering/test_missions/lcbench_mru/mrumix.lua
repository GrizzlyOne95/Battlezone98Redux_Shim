-- MRU steps 14 (mixed selection) and 19 (group attack), and quick commands on a mixed selection.
-- Copy mrumenu.odf into addon\lcbench and replace lcbench.lua for the run (back it up first). MruGameplay = 1, RtsQuickCommands = 1.
-- The mixed selections are made by script (exu.SelectOne/SelectAdd, the stock functions); the orders are given by key.
--  K = next stage: 1 select MRU + tank   2 an enemy under the crosshair, MRU selected first (Space = attack)
--  3 all stopped, MRU selected last (Space = attack)   4 enemy gone, MRU + tank + howitzer + turret selected (quick commands)
--  5 a new enemy off to the side, tank + MRU selected (7 = Hunt: the tank hunts, the MRU must not)
package.cpath = package.cpath .. ";.\\mods\\3686673790\\?.dll"
local exu = require("exu")
local t0, last, h, stage = nil, -1, {}, 0
local function say(s) print(string.format("[MRUMIX] t=%.0f %s", t0 and GetTime() - t0 or 0, s)) end
local function at(ahead, side)
  local p = SetVector(h.home.x + h.f.x * ahead + h.f.z * side, 0, h.home.z + h.f.z * ahead - h.f.x * side)
  p.y = GetTerrainHeightAndNormal(p); return p
end
local function own(odf, a, s) local u = BuildObject(odf, 1, at(a, s)); SetIndependence(u, 0); return u end
local function pick(...) exu.SelectNone(); for _, n in ipairs({ ... }) do exu.SelectAdd(h[n]) end end
local function reset()
  local spot = { mru = { 45, 30 }, tank = { 30, -20 }, tank2 = { 30, 20 } }
  for n, c in pairs(spot) do Stop(h[n], 0); SetPosition(h[n], at(c[1], c[2])); SetVelocity(h[n], SetVector(0, 0, 0)) end
end
local stages = {
  function() pick("mru", "tank") end,
  function()
    h.foe = BuildObject("svtank", 2, at(25, 0)); SetIndependence(h.foe, 0); SetMaxHealth(h.foe, 60000); SetCurHealth(h.foe, 60000)
    reset(); pick("mru", "tank", "tank2")
  end,
  function() reset(); pick("tank", "tank2", "mru") end,
  function() if IsValid(h.foe) then RemoveObject(h.foe) end; h.how = own("avartl", 40, -40); h.tur = own("avturr", 45, -15); pick("mru", "tank", "how", "tur") end,
  function() reset(); h.foe = BuildObject("svtank", 2, at(60, 60)); SetIndependence(h.foe, 0); pick("tank", "mru") end,
}
function GameKey(k) if k == "K" and stages[stage + 1] then stage = stage + 1; say("stage " .. stage); stages[stage]() end end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then
    t0 = GetTime(); h.home = GetPosition(me); local f = GetFront(me); local n = math.sqrt(f.x * f.x + f.z * f.z); h.f = { x = f.x / n, z = f.z / n }
    h.mru = own("mrumenu", 45, 30); h.tank = own("avtank", 30, -20); h.tank2 = own("avtank", 30, 20)
  end
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  local s = ""
  for _, n in ipairs({ "mru", "tank", "tank2", "foe", "how", "tur" }) do
    local u = h[n]
    if u then
      local p = IsValid(u) and GetPosition(u)
      s = s .. " | " .. n .. " " .. (p and string.format("%.0f,%.0f hp%.0f am%.0f cmd%d%s", p.x - h.home.x, p.z - h.home.z, GetCurHealth(u), GetCurAmmo(u), GetCurrentCommand(u), IsSelected(u) and " SEL" or "") or "gone")
    end
  end
  say(s)
end
