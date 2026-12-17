-- [Gameplay] ExtendedBuildingCap: 11th gun tower and 6th barracks, about 150 s, runs by itself.
-- Replace addon\lcbench\lcbench.lua for the run (back it up first).
-- 10 gun towers and 5 barracks are placed with full slots. Order the 11th tower from the menu: 8, 4, then Space at the aim point (green preview).
-- A second Constructor is ordered by script to build the 6th barracks.
-- Reports, for each, how many stand and how many of them hold a team slot. Key 8 opens the Constructor's build list.
-- Expected with 1: 11 towers (10 slotted), 6 barracks (5 slotted). With 0 compare the build list and the result.
local t0, last, cons, rig = nil, -1, nil, nil
local home
local function say(s) print(string.format("[BCTEST] t=%.0f %s", GetTime() - t0, s)) end
local function at(dx, dz) local x, z = home.x - dx, home.z - dz; -- the player is turned to the flat ground behind the start
  return SetVector(x, GetTerrainHeightAndNormal(SetVector(x, 0, z)), z) end
local function count(odf, lo, hi)
  local n, s = 0, 0
  for o in AllObjects() do if IsOdf(o, odf) and GetTeamNum(o) == 1 and IsAlive(o) then n = n + 1 end end
  for i = lo, hi do local h = GetTeamSlot(i, 1); if IsValid(h) and IsOdf(h, odf) then s = s + 1 end end
  return n, s
end
local function report(tag)
  local a, b = count("abtowe", 0, 90); local c, d = count("abbarr", 0, 90)
  say(string.format("%s: gun towers %d (%d slotted), barracks %d (%d slotted), constructor %s", tag, a, b, c, d,
    IsValid(cons) and tostring(GetCurrentCommand(cons)) or "gone"))
end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then
    t0 = GetTime(); home = GetPosition(me); SetTransform(me, BuildDirectionalMatrix(home, SetVector(0, 0, -1))); SetMaxScrap(1, 300); SetScrap(1, 300); SetMaxPilot(1, 200); SetPilot(1, 200)
    for i = 0, 2 do BuildObject("abspow", 1, at(-160 + i * 40, -60)) end
    BuildObject("abspow", 1, at(50, 45)) -- power at the aim point: RtsStrictPowerPlacement refuses a tower without it
    for i = 0, 9 do BuildObject("abtowe", 1, at(-180 + i * 40, -110)) end
    for i = 0, 4 do BuildObject("abbarr", 1, at(-160 + i * 60, -180)) end
    cons = BuildObject("avcnst", 1, at(-70, 40)); rig = BuildObject("avcnst", 1, at(120, 50)); report("start"); say("ready")
  end
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  if t == 30 then BuildAt(rig, "abbarr", at(120, 110), 1); say("6th barracks ordered") end
  if t == 85 then report("half way") end
  if t % 15 == 0 then SetScrap(1, 300) end
  if t == 150 then report("end"); say("done") end
end
