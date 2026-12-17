-- [DayWreckerClass] fallOnSpawn and dropRate, about 200 s, runs by itself.
-- Replace addon\lcbench\lcbench.lua for the run (back it up first) and copy the .odf files next to it.
-- Part 1: four bombs placed 300 m up by Lua, each over its own tank: stock (explodes at once), fallOnSpawn, plus dropRate 2 and 0.5.
-- Part 2: an Armory throws the stock bomb, dropRate 2 and dropRate 0.5 at the same spot. Reports seconds in flight and where each ended.
local t0, last, home, arm = nil, -1, nil, nil
local bombs, fly = {}, { { "stock", "apwrck", 35 }, { "dropRate 2", "dkrate2", 85 }, { "dropRate 0.5", "dkrate5", 130 } }
local air = { { "stock", "apwrck", -900 }, { "fallOnSpawn", "dkfall", -450 }, { "fall + rate 2", "dkfast", 450 }, { "fall + rate 0.5", "dkslow", 900 } }
local target
local function say(s) print(string.format("[DROPTEST] t=%.1f %s", GetTime() - t0, s)) end
local function at(dx, dz) local x, z = home.x + dx, home.z + dz; return SetVector(x, GetTerrainHeightAndNormal(SetVector(x, 0, z)), z) end
function CreateObject(h)
  if not t0 then return end
  local o = GetOdf(h):lower():gsub("%z.*", ""):gsub("%.odf", "")
  for _, f in ipairs(fly) do if o == f[2] and GetTime() - t0 > 20 then
    bombs[#bombs + 1] = { h = h, n = "armory " .. f[1], t = GetTime(), p = GetPosition(h), arm = true }; say("armory threw " .. f[1]) end end
end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then
    t0 = GetTime(); home = GetPosition(me); target = at(0, -350)
    SetMaxScrap(1, 300); SetScrap(1, 300); SetMaxPilot(1, 200); SetPilot(1, 200)
    BuildObject("eggeizr1", 0, at(0, -60)); arm = BuildObject("avslf", 1, at(0, -60))
    for _, a in ipairs(air) do a.tank = BuildObject("svtank", 2, at(a[3], 350)); Stop(a.tank, 1); a.hp = GetCurHealth(a.tank) end
    say("ready")
  end
  for _, b in ipairs(bombs) do if not b.done then
    if IsValid(b.h) and IsAlive(b.h) then b.p = GetPosition(b.h) or b.p
    else b.done = true
      say(string.format("%s: %.1f s, ended %.0f m above ground%s", b.n, GetTime() - b.t, b.p.y - GetTerrainHeightAndNormal(b.p),
        b.arm and string.format(", %.0f m from the target", Distance2D(b.p, target)) or ""))
    end
  end end
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  if t == 2 then SetCommand(arm, AiCommand["GO_TO_GEYSER"], 1) end
  if t <= 12 or t % 10 == 0 then for _, b in ipairs(bombs) do if not b.done then say(string.format("  %s at %.0f m, health %.0f", b.n, b.p.y - GetTerrainHeightAndNormal(b.p), GetCurHealth(b.h))) end end end
  if t == 5 then for _, a in ipairs(air) do local p = GetPosition(a.tank); p.y = p.y + 300
    local h = BuildObject(a[2], 1, p); SetPosition(h, p); bombs[#bombs + 1] = { h = h, n = a[1], t = GetTime(), p = p } end say("four bombs placed 300 m up") end
  if t == 34 or t == 125 then for _, a in ipairs(air) do say(a[1] .. ": tank " .. (IsAlive(a.tank) and string.format("lost %.0f of %.0f", a.hp - GetCurHealth(a.tank), a.hp) or "destroyed")) end say("armory deployed: " .. tostring(IsDeployed(arm))) end
  for _, f in ipairs(fly) do if t == f[3] then SetScrap(1, 300); BuildAt(arm, f[2], target, 1); say("armory ordered " .. f[1]) end end
  if t == 200 then say("done") end
end
