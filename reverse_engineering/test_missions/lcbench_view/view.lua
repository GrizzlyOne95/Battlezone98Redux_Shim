-- Kill flash, Player Paint and satellite follow live test. Replace addon\lcbench\lcbench.lua for the run (back it up
-- first). ini: HitMarkers = 1, RtsFollowCamera = 1, PlayerPaint = t2, t3 or t4. Prints [VIEW] once a second.
-- Keys (Send-BZRMissionKey): Numpad0 (96) fires; the map's "Insert" is that key, Shift+F4 outside view, Backspace satellite view (needs the powered comm
-- tower built here), J select an idle unit, Shift+C follow.
--  K weak target (dies on the next hit)  U tough target  G select and drive the tank away
--  N kill the driving tank (L is the game's own weapon link key)
local t0, last, h = nil, -1, {}
local function say(s) print(string.format("[VIEW] t=%.0f %s", t0 and GetTime() - t0 or 0, s)) end
local function at(dx, dz)
  local p = GetPosition(GetPlayerHandle()); local x, z = p.x + dx, p.z + dz
  return SetVector(x, GetTerrainHeightAndNormal(SetVector(x, 0, z)), z)
end
-- Puts the target where the line of fire passes 2 m above the ground, so a shot along the crosshair hits it.
local function target(health)
  if IsValid(h.enemy) then RemoveObject(h.enemy) end
  local p, f = GetPosition(GetPlayerHandle()), GetFront(GetPlayerHandle())
  local best, spot, off
  for d = 20, 120, 2 do
    local q = SetVector(p.x + f.x * d, p.y + f.y * d, p.z + f.z * d)
    local ground = GetTerrainHeightAndNormal(q)
    local miss = math.abs(q.y - ground - 2)
    if not best or miss < best then best, off, spot = miss, d, SetVector(q.x, ground, q.z) end
    if q.y < ground then break end
  end
  h.enemy = BuildObject("svapc", 2, spot); SetMaxHealth(h.enemy, 1000000); SetCurHealth(h.enemy, health)
  SetCommand(h.enemy, AiCommand["STOP"], 1)
  say(string.format("target at %d m, %.1f m off the line of fire", off, best))
end
-- The heading with the least rise or fall over 60 m, so shots do not end in the ground.
local function flattest(me)
  local p, best, dir = GetPosition(me), nil, nil
  local base = GetTerrainHeightAndNormal(p)
  for i = 0, 71 do
    local x, z, worst = math.sin(i * math.pi / 36), math.cos(i * math.pi / 36), 0
    for d = 4, 60, 4 do
      worst = math.max(worst, math.abs(GetTerrainHeightAndNormal(SetVector(p.x + x * d, 0, p.z + z * d)) - base))
    end
    if not best or worst < best then best, dir = worst, SetVector(x, 0, z) end
  end
  say(string.format("flattest heading varies %.1f m", best)); return dir
end
function GameKey(k)
  if k == "K" then target(1) elseif k == "U" then target(1000000)
  elseif k == "G" then local f = GetFront(GetPlayerHandle()); Goto(h.tank, at(f.x * 600, f.z * 600), 0)
  elseif k == "N" then Damage(h.tank, 1000000)
  else return end
  say("key " .. k)
end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then
    t0 = GetTime(); SetTransform(me, BuildDirectionalMatrix(GetPosition(me), flattest(me)))
    local f = GetFront(me); local rx, rz = f.z, -f.x
    local function rel(odf, ahead, right) return BuildObject(odf, 1, at(f.x * ahead + rx * right, f.z * ahead + rz * right)) end
    h.twin = rel(GetOdf(me) or "avtank", 12, 14); h.tank = rel("avtank", 30, -30)
    h.power = rel("abspow", -60, 60); h.comm = rel("abcomm", -60, 100)
    SetCommand(h.twin, AiCommand["STOP"], 1); SetCommand(h.tank, AiCommand["STOP"], 1)
    SetIndependence(h.twin, 0); SetIndependence(h.tank, 0); h.start = true -- allies must not shoot the target
  end
  if h.start and GetTime() > t0 + 5 then h.start = nil; target(1000000) end -- once the ship has settled
  -- Every shot and every hit, as it happens.
  local ammo, hp = math.floor(GetCurAmmo(me)), IsValid(h.enemy) and GetCurHealth(h.enemy) or -1
  if ammo ~= h.ammo or hp ~= h.hp then say(string.format("ammo=%d target=%.0f", ammo, hp)); h.ammo, h.hp = ammo, hp end
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  local p = IsValid(h.tank) and GetPosition(h.tank)
  say(string.format("me=%s enemy=%s tank=%s", tostring(GetOdf(me)), IsValid(h.enemy) and string.format("%.0f", GetCurHealth(h.enemy)) or "-", p and string.format("%.0f,%.0f sel=%s", p.x, p.z, tostring(IsSelected(h.tank))) or "-"))
end
