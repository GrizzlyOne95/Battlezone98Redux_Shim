-- [Gameplay] ProducerRallyPoints, about 145 s. Replace addon\lcbench\lcbench.lua for the run (back it up first).
-- A deployed Recycler builds three turrets: one before a rally is set, one after (5, V, Space at about t=40),
-- one after the rally is cleared (5, Shift+V at about t=90). Reports where each turret ends up, as metres right/ahead of the player.
local t0, last, recy, home, front, right, n, cur = nil, -1, nil, nil, nil, nil, 0, nil
local names = { "no rally", "rally set", "rally cleared" }
local function say(s) print(string.format("[RALLYTEST] t=%.0f %s", GetTime() - t0, s)) end
local function at(r, f) local x, z = home.x + right.x * r + front.x * f, home.z + right.z * r + front.z * f
  return SetVector(x, GetTerrainHeightAndNormal(SetVector(x, 0, z)), z) end
local function rel(h) local p = GetPosition(h); local dx, dz = p.x - home.x, p.z - home.z
  return string.format("%.0f right, %.0f ahead", dx * right.x + dz * right.z, dx * front.x + dz * front.z) end
function CreateObject(h) if t0 and GetOdf(h):lower():find("avturr") then cur = h; say("turret built (" .. names[n] .. ") at " .. rel(h)) end end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then
    t0 = GetTime(); home = GetPosition(me); front = GetFront(me); front.y = 0; front = Normalize(front); right = SetVector(front.z, 0, -front.x)
    SetMaxScrap(1, 300); SetScrap(1, 300); SetMaxPilot(1, 200); SetPilot(1, 200)
    BuildObject("eggeizr1", 0, at(60, -60)); recy = BuildObject("avrecy", 1, at(60, -60)); say("ready")
  end
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  if t == 2 then SetCommand(recy, AiCommand["GO_TO_GEYSER"], 1) end
  for i, s in ipairs({ 12, 50, 100 }) do if t == s then n = i; Build(recy, "avturr", 1); say("turret ordered, " .. names[i] .. ", recycler deployed: " .. tostring(IsDeployed(recy))) end end
  for i, s in ipairs({ 38, 88, 140 }) do if t == s then say("result, " .. names[i] .. ": " .. (IsValid(cur) and rel(cur) or "no turret")); cur = nil end end
  if t == 142 then say("done") end
end
