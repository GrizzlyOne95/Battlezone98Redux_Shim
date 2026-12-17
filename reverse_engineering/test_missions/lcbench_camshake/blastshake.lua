-- [Display] CameraShake: Day Wrecker blasts and collisions, about 75 s, runs by itself.
-- Replace lcbench.lua (back it up first). Read [CAMSHAKE] in openshim.log: sources, frames steadied, collision scale.
-- t = 15 and 25: a Day Wrecker blast 150 m away. t = 40, 50 and 60: the player is thrown into a silo at 45 m/s.
-- tilt = largest lean of the craft in a tick during each event; the setting must not change the blast's.
local t0, last, prev, worst, home, silo = nil, -1, nil, 0, nil, nil
local function say(s) print(string.format("[BLASTTEST] t=%d %s", last, s)) end
local function at(x, z) return SetVector(home.x + x, GetTerrainHeightAndNormal(SetVector(home.x + x, 0, home.z + z)), home.z + z) end
function Update()
  local p = GetPlayerHandle(); if not IsValid(p) then return end
  SetCurHealth(p, 100000)
  if not t0 then
    t0 = GetTime(); last = 0; home = GetPosition(p); SetMaxHealth(p, 100000)
    SetTransform(p, BuildDirectionalMatrix(home, SetVector(0, 0, -1)))
    silo = BuildObject("absilo", 1, at(0, -60)); SetMaxHealth(silo, 1000000); SetCurHealth(silo, 1000000); say("ready")
  end
  local f = GetFront(p); if prev then worst = math.max(worst, math.abs(f.y - prev)) end; prev = f.y
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  if t == 15 or t == 25 then worst = 0; MakeExplosion("xbmbxpl", at(150, 0)); say("blast") end
  if t == 40 or t == 50 or t == 60 then
    worst = 0; SetPosition(p, at(0, -15)); SetVelocity(p, SetVector(0, 0, -45)); say("thrown at the silo") end
  if t == 20 or t == 30 or t == 45 or t == 55 or t == 65 then say(string.format("tilt %.4f, %.0f m from the silo", worst, GetDistance(p, silo))) end
  if t == 70 then say("done") end
end
