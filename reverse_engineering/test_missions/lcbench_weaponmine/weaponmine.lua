-- Arc Mine reach by direction ([Fixes] WeaponMineHeight, #1570). Runs by itself, about 45 s.
-- Replace addon\lcbench\lcbench.lua for the run (back it up first).
-- One enemy tank is held 85 m from one Arc Mine: along x, along z, straight up.
--   Stock (WeaponMineHeight = 0):  x HIT, z safe, up HIT
--   Fixed (WeaponMineHeight = 1):  x HIT, z HIT,  up safe
local REACH, HOLD = 85, 12
local dirs = { { "x", 1, 0, 0 }, { "z", 0, 0, 1 }, { "up", 0, 1, 0 } }
local t0, mine, foe, spot, i, started, startHp = nil, nil, nil, nil, 0, 0, 0
local function say(s) print(string.format("[WMINE] t=%.0f %s", GetTime() - t0, s)) end
local function target(d)
  local p = SetVector(spot.x + d[2] * REACH, 0, spot.z + d[4] * REACH)
  -- Same height as the mine for x and z, so terrain does not change the result.
  p.y = spot.y + d[3] * REACH + (d[3] == 0 and math.max(0, GetTerrainHeightAndNormal(p) + 2 - spot.y) or 0)
  return p
end
local function nextDir()
  if IsValid(foe) then RemoveObject(foe) end
  i = i + 1; local d = dirs[i]; if not d then say("done"); return end
  foe = BuildObject("svtank", 2, target(d)); SetIndependence(foe, 0)
  started, startHp = GetTime(), GetCurHealth(foe)
end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then
    t0 = GetTime(); local p = GetPosition(me); spot = SetVector(p.x + 250, 0, p.z); spot.y = GetTerrainHeightAndNormal(spot)
    mine = BuildObject("boltmine", 1, spot); say(IsValid(mine) and "mine built" or "FAIL no mine"); return
  end
  if i == 0 then if GetTime() - t0 > 4 then nextDir() end return end
  local d = dirs[i]; if not d then return end
  local alive = IsValid(foe)
  if alive then SetPosition(foe, target(d)); SetVelocity(foe, SetVector(0, 0, 0)) end
  local hp = alive and GetCurHealth(foe) or 0
  if hp < startHp or GetTime() - started > HOLD then
    local q = alive and GetPosition(foe) or target(d); local m = IsValid(mine) and GetPosition(mine)
    say(string.format("%s %s hp %.0f/%.0f offset %s mine %s", d[1], hp < startHp and "HIT" or "safe", hp, startHp,
      m and string.format("%.0f,%.0f,%.0f", q.x - m.x, q.y - m.y, q.z - m.z) or "?", m and "ok" or "GONE"))
    nextDir()
  end
end
