-- Producer build badges on the Recycler, Armory, Constructor and an enemy Factory; a Scavenger must stay out of the auto-groups.
-- Replace addon\lcbench\lcbench.lua for the run (back it up first). AutoGroupNewUnits = 1, RtsProducerBadges = 1.
-- Runs by itself, about 70 s. Expected in openshim.log: [BADGES] badge on for avscav, apammo and abspow, none for svtank;
-- no [AUTOGROUP] line for avscav.
local t0, last, h, busy, ordered = nil, -1, {}, {}, {}
local function say(s) print(string.format("[BDGTEST] t=%.0f %s", GetTime() - t0, s)) end
local function at(dx, dz)
  local x, z = h.home.x + dx, h.home.z + dz
  return SetVector(x, GetTerrainHeightAndNormal(SetVector(x, 0, z)), z)
end
local function producer(odf, team, dx, dz)
  BuildObject("eggeizr1", 0, at(dx, dz)); return BuildObject(odf, team, at(dx, dz))
end
local function order(name, ready, f)
  if not ordered[name] and IsValid(h[name]) and ready(h[name]) then ordered[name] = true; f(h[name]); say("ordered " .. name) end
end
local function deployed(p) return IsDeployed(p) and not IsBusy(p) and CanBuild(p) end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then
    t0 = GetTime(); h.home = GetPosition(me)
    for team = 1, 2 do SetMaxScrap(team, 2000); SetScrap(team, 2000); SetMaxPilot(team, 200); SetPilot(team, 200) end
    h.recycler = producer("avrecy", 1, -50, 110); h.armory = producer("avslf", 1, 50, 110); h.enemy = producer("svmuf", 2, 0, 190)
    h.rig = BuildObject("avcnst", 1, at(0, 60)); SetPerceivedTeam(me, 2); return
  end
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  if t == 2 then for _, k in ipairs({ "recycler", "armory", "enemy" }) do SetCommand(h[k], AiCommand["GO_TO_GEYSER"], 1) end end
  if t > 12 then
    order("recycler", deployed, function(p) Build(p, "avscav", 0) end)
    order("armory", deployed, function(p) BuildAt(p, "apammo", at(20, 40), 1) end)
    order("enemy", deployed, function(p) Build(p, "svtank", 0) end)
    order("rig", function(p) return CanBuild(p) end, function(p) BuildAt(p, "abspow", at(0, 95), 1) end)
  end
  for _, k in ipairs({ "recycler", "armory", "enemy", "rig" }) do
    local b = IsValid(h[k]) and IsBusy(h[k]) or false
    if b ~= (busy[k] or false) then busy[k] = b; say(k .. (b and " busy" or " idle")) end
  end
  if t == 70 then say("done") end
end
