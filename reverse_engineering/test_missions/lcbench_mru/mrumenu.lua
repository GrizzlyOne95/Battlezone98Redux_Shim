-- MruGameplay menu steps (Docs/MRU_CLASS.md live checklist 4-8, 13, 14, 19, 20, 22). Copy the .odf files into
-- addon\lcbench and replace lcbench.lua for the run (back it up first). Prints [MRUMENU] once a second.
--  3 then 1 selects the MRU (Utility), 7/8/9 are the MRU menu entries.  K = next stage:
--   1 MRU follows the player's tank   2 MRU Go To 120 m east   3 add a scout, a minelayer and a howitzer
--   4 an enemy tank attacks the MRU   5 the MRU follows a tank that fights the enemy
local t0, last, h, stage, pods = nil, -1, {}, 0, 0
local function say(s) print(string.format("[MRUMENU] t=%.0f %s", t0 and GetTime() - t0 or 0, s)) end
local function at(x, z) local p = SetVector(h.home.x + x, 0, h.home.z + z); p.y = GetTerrainHeightAndNormal(p); return p end
local function own(odf, x, z) local u = BuildObject(odf, 1, at(x, z)); SetIndependence(u, 0); return u end
local stages = {
  function() Follow(h.mru, GetPlayerHandle(), 0) end,
  function() Goto(h.mru, at(120, 60), 0) end,
  function() h.scout = own("avfigh", -20, 70); h.mine = own("avmine", -50, 70); h.how = own("avartl", -80, 70) end,
  function() Stop(h.mru, 0); local p = GetPosition(h.mru); h.foe = BuildObject("svfigh", 2, SetVector(p.x, p.y, p.z + 90)); Attack(h.foe, h.mru) end,
  function() h.tank = own("avtank", 60, 60); SetIndependence(h.tank, 1); Follow(h.mru, h.tank, 0); local p = GetPosition(h.tank)
    h.foe2 = BuildObject("svtank", 2, SetVector(p.x, p.y, p.z + 120)); Attack(h.foe2, h.tank); Attack(h.tank, h.foe2) end,
}
function GameKey(k) if k == "K" and stages[stage + 1] then stage = stage + 1; say("stage " .. stage); stages[stage]() end end
function AddObject(o) local odf = GetOdf(o) or ""; if odf:find("repamine") or odf:find("ammomine") then pods = pods + 1; say("pod " .. odf .. " team " .. GetTeamNum(o)) end end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then t0 = GetTime(); h.home = GetPosition(me); h.mru = own("mrumenu", 30, 60) end
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  local s = "pods=" .. pods
  for _, n in ipairs({ "mru", "scout", "mine", "how", "tank", "foe", "foe2" }) do
    local u = h[n]
    if u then
      local p = IsAlive(u) and GetPosition(u)
      s = s .. " | " .. n .. " " .. (p and string.format("%.0f,%.0f am%.0f hp%.0f cmd%d%s", p.x - h.home.x, p.z - h.home.z, GetCurAmmo(u), GetCurHealth(u), GetCurrentCommand(u), IsSelected(u) and " SEL" or "") or "gone")
    end
  end
  say(s)
end
