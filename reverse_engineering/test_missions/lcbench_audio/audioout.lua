-- Master Volume and Mono Audio: one voice clip loops on a silo 30 m to the player's right, nothing else happens.
-- Replace addon\lcbench\lcbench.lua for the run (back it up first). Read the game's own output level per channel from Windows.
local t0, last, src
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then
    t0 = GetTime(); local p, f = GetPosition(me), GetFront(me); local n = math.sqrt(f.x * f.x + f.z * f.z)
    src = BuildObject("absilo", 1, SetVector(p.x + f.z / n * 30, p.y, p.z - f.x / n * 30))
    StartSound("abetty5.wav", src, 100, true, 100)
  end
  local t = math.floor(GetTime() - t0); if t ~= last then last = t; print("[AUDIOOUT] t=" .. t) end
end
