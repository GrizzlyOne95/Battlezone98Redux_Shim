-- [Gameplay] ExtendedBuildingCap: does a power plant without a team slot power a gun tower? About 100 s, runs by itself.
-- Replace addon\lcbench\lcbench.lua for the run (back it up first).
-- Ten solar plants far off fill the power slots. Tower A stands by an 11th plant (no slot), tower B by no plant,
-- tower C by one of the ten (control).
-- A target sits 60 m from each. Expected: A's target loses health, C's too, B's does not. (The targets shoot back and kill A and C within a minute.)
local t0, last, home, h = nil, -1, nil, {}
local function say(s) print(string.format("[SLPOWER] t=%.0f %s", GetTime() - t0, s)) end
local function put(odf, team, dx, dz) local x, z = home.x - dx, home.z - dz
  return BuildObject(odf, team, SetVector(x, GetTerrainHeightAndNormal(SetVector(x, 0, z)), z)) end
local function slot(o) for i = 0, 90 do if GetTeamSlot(i, 1) == o then return i end end return "none" end
local function target(dx, dz) local u = put("svturr", 2, dx, dz); SetIndependence(u, 0); SetCommand(u, AiCommand["STOP"], 1); SetMaxHealth(u, 100000); SetCurHealth(u, 100000); return u end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then
    t0 = GetTime(); home = GetPosition(me); SetMaxPilot(1, 200); SetPilot(1, 200)
    for i = 0, 8 do h.p1 = put("abspow", 1, -200 + i * 40, -400) end
    h.pc = put("abspow", 1, 40, -260); h.c = put("abtowe", 1, 0, -260); h.tc = target(0, -200)
    h.p11 = put("abspow", 1, 150, 30); h.a = put("abtowe", 1, 110, 30); h.b = put("abtowe", 1, -150, 30)
    h.ta = target(110, 90); h.tb = target(-150, 90)
    say(string.format("slots: plant 10 %s, control plant %s, plant 11 %s", slot(h.p1), slot(h.pc), slot(h.p11))); say("ready")
  end
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  if t % 10 == 0 then
    local r = ""
    for _, n in ipairs({ "a", "b", "c" }) do local w, u = h[n], h["t" .. n]
      r = r .. string.format(" | %s hp %.0f ammo %.0f, target lost %.0f at %.0f m", n:upper(), GetCurHealth(w) or -1, GetCurAmmo(w) or -1, 100000 - (GetCurHealth(u) or 0), GetDistance(w, u)) end
    say(r)
  end
  if t == 100 then say("done") end
end
