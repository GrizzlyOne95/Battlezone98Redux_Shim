-- Arc Mine reach by direction ([Fixes] WeaponMineHeight, #1570). Runs by itself, about 45 s.
-- Replace addon\lcbench\lcbench.lua for the run (back it up first).
-- One enemy tank is held 85 m from one Arc Mine for 8 s: along x, along z, straight up.
-- The mine also needs a clear line over the terrain, so the spot is searched for
-- one where both lines are clear. "control" holds the tank with no mine: 0 lost.
--   Stock (WeaponMineHeight = 0):  x HIT, z safe, up HIT
--   Fixed (WeaponMineHeight = 1):  x HIT, z HIT,  up safe
local REACH, HOLD, LIFT, MIN_LOSS = 85, 8, 3, 5
local dirs = { { "control", 1, 0, 0 }, { "x", 1, 0, 0 }, { "z", 0, 0, 1 }, { "up", 0, 1, 0 } }
local t0, mine, foe, spot, i, started, startHp, minHp = nil, nil, nil, nil, 0, 0, 0, 0
local function say(s) print(string.format("[WMINE] t=%.0f %s", GetTime() - t0, s)) end
local function ground(x, z) return (GetTerrainHeightAndNormal(SetVector(x, 0, z))) end
-- Clear when the ground never rises above the line from the mine to the tank.
local function clear(x, y, z, dx, dz)
  for s = 5, REACH + 5, 5 do
    if ground(x + dx * s, z + dz * s) > y + LIFT * math.min(s, REACH) / REACH - (s >= 20 and 0.5 or 0) then return false end
  end
  return true
end
local function findSpot(p)
  for r = 120, 900, 20 do
    for a = 0, 350, 10 do
      local x, z = p.x + r * math.cos(math.rad(a)), p.z + r * math.sin(math.rad(a))
      local y = ground(x, z)
      for _, sx in ipairs({ 1, -1 }) do
        if clear(x, y, z, sx, 0) then
          for _, sz in ipairs({ 1, -1 }) do
            if clear(x, y, z, 0, sz) then
              dirs[1][2], dirs[2][2], dirs[3][4] = sx, sx, sz
              return SetVector(x, y, z)
            end
          end
        end
      end
    end
  end
end
local function target(d)
  return SetVector(spot.x + d[2] * REACH, spot.y + d[3] * REACH + (d[3] == 0 and LIFT or 0), spot.z + d[4] * REACH)
end
local function nextDir()
  if IsValid(foe) then RemoveObject(foe) end
  i = i + 1; local d = dirs[i]; if not d then say("done"); return end
  if i == 2 then mine = BuildObject("boltmine", 1, spot); say(IsValid(mine) and "mine built" or "FAIL no mine") end
  foe = BuildObject("svtank", 2, target(d)); SetIndependence(foe, 0)
  started, startHp = GetTime(), GetCurHealth(foe); minHp = startHp
end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then
    t0 = GetTime(); spot = findSpot(GetPosition(me))
    say(spot and string.format("clear spot %.0f,%.0f,%.0f", spot.x, spot.y, spot.z) or "FAIL no clear spot"); return
  end
  if not spot then return end
  if i == 0 then if GetTime() - t0 > 4 then nextDir() end return end
  local d = dirs[i]; if not d then return end
  local alive = IsValid(foe)
  if alive then SetPosition(foe, target(d)); SetVelocity(foe, SetVector(0, 0, 0)) end
  minHp = math.min(minHp, alive and GetCurHealth(foe) or 0)
  if not alive or GetTime() - started > HOLD then
    local q = alive and GetPosition(foe) or target(d); local m = IsValid(mine) and GetPosition(mine) or spot
    say(string.format("%s %s lost %.1f of %.0f offset %.0f,%.0f,%.0f mine %s", d[1], startHp - minHp >= MIN_LOSS and "HIT" or "safe",
      startHp - minHp, startHp, q.x - m.x, q.y - m.y, q.z - m.z, i == 1 and "none" or IsValid(mine) and "ok" or "GONE"))
    nextDir()
  end
end
