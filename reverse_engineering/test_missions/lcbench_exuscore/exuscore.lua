-- EXU AiTargetScore (ExtraUtilities #231) and ObjectiveObjects() (#232).
-- Deployed as addon\lcbench\lcbench.lua by reverse_engineering/run_lcexuscore.ps1
-- together with the exu.dll under test. Prints [XSCORE].
--  t=0   2 objectives set before exu loads (EXU never saw them), then 4 after.
--        List them, then clear them all inside the loop.
--  t=1   two independent svtanks, 400 m apart. Each has a near avtank and a far one.
--        ruled: the scorer returns false for the near one, so the far one is the target.
--        ranked: the scorer returns 900 m for both; the tank must still pick one.
--  t=10  DONE with the result.
package.cpath = ".\\addon\\lcbench\\?.dll;" .. package.cpath
local before = {}
local exu
local t0, last, h, calls = nil, -1, {}, {}
local function say(s) print("[XSCORE] " .. s) end

local function objectives()
  local list, n = {}, 0
  for o in ObjectiveObjects() do
    n = n + 1; list[o] = true
    if n > 50 then return list, "endless" end
  end
  return list, n
end

local function objectiveTest(at)
  local own = {}
  for i = 1, 2 do before[i] = BuildObject("apcamr", 1, at(-60 + i * 10, -60)); SetObjectiveOn(before[i]) end
  exu = require("exu")
  say("exu version=" .. tostring(exu.VERSION))
  for i = 1, 4 do own[i] = BuildObject("apcamr", 1, at(i * 10, -60)); SetObjectiveOn(own[i]) end
  local list, n = objectives()
  local seen = 0
  for _, group in ipairs({ before, own }) do for _, o in ipairs(group) do if list[o] then seen = seen + 1 end end end
  say(string.format("OBJ listed=%s mine=%d/6", tostring(n), seen))
  local visits = 0
  for o in ObjectiveObjects() do SetObjectiveOff(o); visits = visits + 1; if visits > 50 then break end end
  local _, left = objectives()
  say(string.format("OBJ cleared visits=%d left=%s", visits, tostring(left)))
end

local function track(name)
  local u, target = h[name], nil
  if IsValid(u) then target = GetTarget(u) end
  local kind = "none"
  if target and target == h[name .. "Near"] then kind = "near" elseif target and target == h[name .. "Far"] then kind = "far" elseif target then kind = "other" end
  h[name .. "Seen"] = h[name .. "Seen"] or {}
  h[name .. "Seen"][kind] = (h[name .. "Seen"][kind] or 0) + 1
  return kind
end

function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then
    t0 = GetTime(); h.home = GetPosition(me)
    local function at(x, z) local p = SetVector(h.home.x + x, 0, h.home.z + z); p.y = GetTerrainHeightAndNormal(p); return p end
    h.at = at
    Ally(1, 1)
    objectiveTest(at)
    exu.AiTargetScore = function(unit, candidate, distance, lane)
      local name = unit == h.ruled and "ruled" or unit == h.ranked and "ranked" or "other"
      calls[name] = (calls[name] or 0) + 1
      if name == "ruled" and candidate == h.ruledNear then return false end
      if name == "ranked" then return 900 end
      return distance
    end
    say("scoring on=" .. tostring(exu.SetAiTargetScoringEnabled(true)))
  end
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  if t == 1 then
    for name, x in pairs({ ruled = 300, ranked = -300 }) do
      h[name .. "Near"] = BuildObject("avtank", 1, h.at(x, 240))
      h[name .. "Far"] = BuildObject("avtank", 1, h.at(x + 30, 265))
      h[name] = BuildObject("svtank", 2, h.at(x, 200))
      for _, u in ipairs({ h[name], h[name .. "Near"], h[name .. "Far"] }) do SetMaxHealth(u, 90000); SetCurHealth(u, 90000) end
      for _, u in ipairs({ h[name .. "Near"], h[name .. "Far"] }) do SetIndependence(u, 0); Stop(u, 1); SetPerceivedTeam(u, 1) end
      SetIndependence(h[name], 1); Stop(h[name], 0)
    end
  end
  if t >= 4 then
    say(string.format("t=%d ruled=%s ranked=%s calls=%d/%d", t, track("ruled"), track("ranked"), calls.ruled or 0, calls.ranked or 0))
  end
  if t == 10 then
    local a, b = h.ruledSeen, h.rankedSeen
    say(string.format("RESULT ruled near=%d far=%d none=%d | ranked near=%d far=%d none=%d | calls=%d/%d",
      a.near or 0, a.far or 0, a.none or 0, b.near or 0, b.far or 0, b.none or 0, calls.ruled or 0, calls.ranked or 0))
    say("DONE")
  end
end
