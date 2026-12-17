-- Two small checks in one run, about 60 s, runs by itself. Replace addon\lcbench\lcbench.lua for the run (back it up first).
--  [Fixes] PerceivedTeamTargeting: our turret disguised as team 2 stands 60 m from an enemy Recycler. 0: never fires. 1: damages it.
--    The disguise is set again every tick; use AttackRevealPerceivedTeam = 0. A plain turret is the control and fires in both.
--  [SinglePlayer] SmartScavengerPathing: distance of a new Scavenger from its birth point, each second for 12 s (stock coasts 5 s first).
local t0, last, h, hp, born = nil, -1, {}, {}, nil
local function say(s) print(string.format("[TSTEST] t=%.1f %s", GetTime() - t0, s)) end
local function at(dx, dz)
  local x, z = h.home.x + dx, h.home.z + dz
  return SetVector(x, GetTerrainHeightAndNormal(SetVector(x, 0, z)), z)
end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then
    t0 = GetTime(); h.home = GetPosition(me); SetMaxScrap(1, 2000); SetScrap(1, 2000); SetMaxPilot(1, 200); SetPilot(1, 200)
    h.spyT = BuildObject("svrecy", 2, at(-80, 160)); h.spy = BuildObject("avturr", 1, at(-80, 100)); SetPerceivedTeam(h.spy, 2)
    h.conT = BuildObject("svrecy", 2, at(80, 160)); h.con = BuildObject("avturr", 1, at(80, 100))
    for _, k in ipairs({ "spyT", "conT" }) do Stop(h[k], 1); SetIndependence(h[k], 0); hp[k] = GetCurHealth(h[k]) end
    BuildObject("eggeizr1", 0, at(0, -120)); h.recy = BuildObject("avrecy", 1, at(0, -120))
    for i = 1, 6 do BuildObject("npscr1", 0, at(-40 + i * 12, -280)) end
    return
  end
  local now = GetTime() - t0
  if not h.scav then
    for u in AllCraft() do if GetTeamNum(u) == 1 and GetOdf(u):gsub("%z.*", "") == "avscav" then h.scav = u; born = { t = now, p = GetPosition(u) }; say("scavenger built") end end
  elseif born and IsValid(h.scav) and now - born.t >= (born.n or 1) then
    born.n = (born.n or 1) + 1; born.s = (born.s or "") .. string.format(" %.0f", GetDistance(h.scav, born.p))
    if born.n > 12 then say("scavenger metres from birth, each second:" .. born.s); born = nil end
  end
  if IsValid(h.spy) then SetPerceivedTeam(h.spy, 2) end
  local t = math.floor(now); if t == last then return end; last = t
  if t == 2 then SetCommand(h.recy, AiCommand["GO_TO_GEYSER"], 1) end
  if t > 12 and not h.ordered and IsDeployed(h.recy) and CanBuild(h.recy) then h.ordered = true; Build(h.recy, "avscav", 0); say("ordered scavenger") end
  if t == 55 then
    for _, p in ipairs({ { "spyT", "spy", "disguised turret" }, { "conT", "con", "plain turret" } }) do
      say(string.format("%s: target lost %.0f of %.0f, turret %s, perceived team %d", p[3], hp[p[1]] - (IsValid(h[p[1]]) and GetCurHealth(h[p[1]]) or 0), hp[p[1]],
        IsValid(h[p[2]]) and (IsDeployed(h[p[2]]) and "deployed" or "not deployed") or "dead", IsValid(h[p[2]]) and GetPerceivedTeam(h[p[2]]) or -1))
    end
    say("done")
  end
end
