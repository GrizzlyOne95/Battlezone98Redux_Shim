-- lcbench overlay for [Gameplay] NearestArmoryPods. Teams 1 and 2 each get two
-- armories: A, built first (the team's armory slot), 260 m from a damaged tank,
-- and B, 60 m from it. The tank is sent for repair, then for ammo, one at a
-- time, then a Scavenger and a Tug for repair (they have a task of their own),
-- then one unit of every other order-list class is added, A is removed and B must still serve. The clock starts when all
-- four armories are deployed.
-- Every pod built is printed with the armory nearest to where it appeared.
-- Stock: every pod from A, none after A is gone. Option on: from B.
local T = {}; local built, t0; local last = -1; local base
local function say(m) print("[ARMTEST] " .. m) end
local function at(dx, dz) local v = SetVector(base.x + dx, 0, base.z + dz); v.y = GetTerrainHeightAndNormal(v); return v end
local function armory(team, dx, dz)
  BuildObject("eggeizr1", 0, at(dx, dz)); return BuildObject("avslf", team, at(dx, dz))
end
local pods = {}
function AddObject(h) CreateObject(h) end
function CreateObject(h)
  local odf = GetOdf(h); odf = odf and tostring(odf):gsub("%z.*", "") or ""
  if odf:find("^aprepa") or odf:find("^apammo") then pods[#pods + 1] = { h = h, odf = odf } end
end
local function report()
  for _, p in ipairs(pods) do
    if IsValid(p.h) then
      local best, d = "none", 1e9
      for team, s in pairs(T) do for _, n in ipairs({ "A", "B" }) do
        if IsValid(s[n]) then local x = GetDistance(p.h, s[n]); if x < d then best, d = "team" .. team .. " " .. n, x end end
      end end
      say(string.format("%s near %s (%.0f m)", p.odf, best, d))
    end
  end
  pods = {}
end
local function extra(odf, team, order)
  local s = T[team]; local u = BuildObject(odf, team, s.home); s.more = (s.more or 0) + 1
  SetPosition(u, at(60 + s.more * 9, team == 1 and 100 or 500)); SetCurHealth(u, GetMaxHealth(u) * 0.4)
  if order then say(odf .. " team " .. team .. " repair order"); SetCommand(u, AiCommand.GET_REPAIR, 1) end
end
local function hurt(repair)
  for _, s in pairs(T) do
    local u = s.unit; local where = s.home
    if not IsValid(u) then u = BuildObject("avtank", s.team, where); s.unit = u end
    SetPosition(u, where)
    SetCurHealth(u, GetMaxHealth(u) * (repair and 0.4 or 1)); SetCurAmmo(u, GetMaxAmmo(u) * (repair and 1 or 0.2))
    SetCommand(u, AiCommand[repair and "GET_REPAIR" or "GET_RELOAD"], 1)
  end
end
function Start() end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not built then
    built = GetTime(); base = GetPosition(me)
    for team = 1, 2 do
      local z = team == 1 and 80 or 480
      SetScrap(team, 100); SetPilot(team, 50)
      local s = { team = team }; T[team] = s
      s.A = armory(team, -200, z); s.B = armory(team, 120, z); s.home = at(60, z)
      say("team " .. team .. " slot 3 is A: " .. tostring(GetArmoryHandle(team) == s.A))
    end
    return
  end
  if not t0 then
    local s = math.floor(GetTime() - built); if s == last then return end; last = s
    local ready = true
    for _, x in pairs(T) do for _, n in ipairs({ "A", "B" }) do
      if not IsDeployed(x[n]) then ready = false; if s % 15 == 1 then Deploy(x[n]) end end
    end end
    if ready then t0 = GetTime(); last = -1; say("all deployed after " .. s .. " s") end
    return
  end
  local t = math.floor(GetTime() - t0); report()
  if t == last then return end; last = t
  for team, s in pairs(T) do
    SetScrap(team, 100)
    if t % 10 == 0 then
      say(string.format("t=%d team %d A=%s B=%s unit hp=%s ammo=%s cmd=%s", t, team, tostring(IsValid(s.A) and IsDeployed(s.A)),
        tostring(IsValid(s.B) and IsDeployed(s.B)), tostring(IsValid(s.unit) and GetCurHealth(s.unit)),
        tostring(IsValid(s.unit) and GetCurAmmo(s.unit)), tostring(IsValid(s.unit) and GetCurrentCommand(s.unit))))
    end
  end
  if t == 2 then say("repair order"); hurt(true) end
  if t == 22 then say("reload order"); hurt(false) end
  if t == 32 then extra("avscav", 1, true); extra("avscav", 2, true) end
  if t == 42 then extra("avhaul", 1, true); extra("avhaul", 2, true) end
  if t == 50 then for _, o in ipairs({ "avmine", "avapc", "avartl", "avturr" }) do extra(o, 1) end end
  if t == 52 then say("A removed"); for _, s in pairs(T) do RemoveObject(s.A) end end
  if t == 60 then say("repair order, only B left"); hurt(true) end
end
