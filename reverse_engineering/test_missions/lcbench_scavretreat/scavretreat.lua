-- Scavenger threat avoidance live test. Replace addon\lcbench\lcbench.lua for the run (back it up first) and set
-- ScavengerThreatAvoidance = 1 under [Gameplay]. Prints [SCAV] once a second.
--  t=0   team 1 has a Recycler 250 m away and a scavenger beside an enemy: it must drive towards the Recycler.
--  t=25  the Recycler is removed mid-retreat: no crash.
--  t=33  team 2 loses its APC, the only thing its scavengers could retreat to.
--  t=35  a team 2 scavenger appears near a team 1 tank. Builds before the fix crash here.
--  t=60  DONE
local t0, last, h = nil, -1, {}
local function say(s) print(string.format("[SCAV] t=%.0f %s", t0 and GetTime() - t0 or 0, s)) end
local function at(dx, dz)
  local p = GetPosition(GetPlayerHandle()); local x, z = p.x + dx, p.z + dz
  return SetVector(x, GetTerrainHeightAndNormal(SetVector(x, 0, z)), z)
end
function Update()
  if not IsValid(GetPlayerHandle()) then return end
  if not t0 then
    t0 = GetTime(); local f = GetFront(GetPlayerHandle())
    function h.rel(odf, team, ahead) return BuildObject(odf, team, at(-f.x * ahead, -f.z * ahead)) end
    h.recy = h.rel("avrecy", 1, 40); SetCommand(h.recy, AiCommand["STOP"], 1)
    h.scav = h.rel("avscav", 1, 290); h.bad = h.rel("svapc", 2, 340); SetCommand(h.bad, AiCommand["STOP"], 1)
    for i = 0, 5 do BuildObject("npscr1", 0, at(-f.x * 300 + i * 6, -f.z * 300)) end
  end
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  if t == 25 then say("removing the Recycler"); RemoveObject(h.recy) end
  if t == 33 then RemoveObject(h.bad) end
  if t == 35 then say("enemy scavenger with nowhere to go"); h.lone = h.rel("svscav", 2, 60); h.tank = h.rel("avtank", 1, 100); SetCommand(h.tank, AiCommand["STOP"], 1) end
  local function d(a, b) return IsValid(a) and IsValid(b) and string.format("%.0f", GetDistance(a, b)) or "-" end
  say(string.format("scav-recy=%s scav-enemy=%s lone=%s", d(h.scav, h.recy), d(h.scav, h.bad), d(h.lone, h.tank)))
  if t == 60 then say("DONE") end
end
