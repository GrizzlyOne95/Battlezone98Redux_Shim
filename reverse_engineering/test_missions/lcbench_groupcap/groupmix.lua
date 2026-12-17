-- Auto-group new units: other unit types, a hand-made mixed group, 1 then Y, a death; producer build badges on the factory.
-- Replace addon\lcbench\lcbench.lua for the run (back it up first). AutoGroupNewUnits = 1, RtsProducerBadges = 1.
-- The factory builds tank, tank, scout, turret. Then K = next stage:
--  1 select the first tank and the scout (Ctrl+F5 = mixed group)   2 build a tank and a scout
--  3 two Lua-spawned rocket tanks without a group (1 then Y)       4 a tank dies
package.cpath = package.cpath .. ";.\\mods\\3686673790\\?.dll;..\\..\\workshop\\content\\301650\\3686673790\\?.dll" -- GOG; Steam
local exu = require("exu")
local t0, last, h, seen, units, queue, stage = nil, -1, {}, {}, {}, { "avtank", "avtank", "avfigh", "avturr" }, 0
local function say(s) print(string.format("[GRPMIX] t=%.0f %s", t0 and GetTime() - t0 or 0, s)) end
local function at(dx, dz)
  local x, z = h.home.x + dx, h.home.z + dz
  return SetVector(x, GetTerrainHeightAndNormal(SetVector(x, 0, z)), z)
end
local function nth(odf, n) for _, u in ipairs(units) do if IsValid(u) and GetOdf(u):gsub("%z.*", "") == odf then n = n - 1; if n == 0 then return u end end end end
local stages = {
  function() exu.SelectOne(nth("avtank", 1)); exu.SelectAdd(nth("avfigh", 1)) end,
  function() exu.SelectNone(); queue = { "avtank", "avfigh" } end,
  function() exu.SelectNone(); units[#units + 1] = BuildObject("avrckt", 1, at(-20, 40)); units[#units + 1] = BuildObject("avrckt", 1, at(-35, 40)) end,
  function() exu.SelectNone(); local u = nth("avtank", 2); if u then Damage(u, 100000) end end,
}
function GameKey(k) if k == "K" and stages[stage + 1] then stage = stage + 1; say("stage " .. stage); stages[stage]() end end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then
    t0 = GetTime(); h.home = GetPosition(me); SetMaxScrap(1, 2000); SetScrap(1, 2000); SetMaxPilot(1, 200); SetPilot(1, 200)
    BuildObject("eggeizr1", 0, at(25, 70)); h.muf = BuildObject("avmuf", 1, at(25, 70))
  end
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  if t == 2 then SetCommand(h.muf, AiCommand["GO_TO_GEYSER"], 1) end
  if t > 12 and queue[1] and IsDeployed(h.muf) and not IsBusy(h.muf) and CanBuild(h.muf) then Build(h.muf, table.remove(queue, 1), 0) end
  for u in AllCraft() do
    if GetTeamNum(u) == 1 and u ~= me and u ~= h.muf and not seen[u] then
      seen[u] = true; local known = false; for _, v in ipairs(units) do known = known or v == u end
      if not known then units[#units + 1] = u; say("BUILT " .. GetOdf(u) .. " left=" .. #queue) end
    end
  end
  if #queue == 0 and not IsBusy(h.muf) and t > 14 then say("idle") end
end
