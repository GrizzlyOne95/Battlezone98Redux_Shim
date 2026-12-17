-- [Display] CameraShake: two earthquakes of 12 s with the player standing still, about 60 s, runs by itself.
-- Replace lcbench.lua (back it up first). Read [CAMSHAKE] in openshim.log, and compare pictures taken a few frames apart
-- during a quake: with Off the world outside should hold much steadier than with Stock.
-- tilt = how far the craft itself leaned, largest change in a tick; the setting must not change it.
local t0, last, quake, prev, worst = nil, -1, false, nil, 0
local function say(s) print(string.format("[SHAKETEST] t=%d %s", last, s)) end
function Update()
  local p = GetPlayerHandle(); if not p then return end
  if not t0 then t0 = GetTime(); last = 0; say("ready") end
  local f = GetFront(p)
  if prev then worst = math.max(worst, math.abs(f.y - prev)) end
  prev = f.y
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  if t == 15 or t == 35 then worst = 0; StartEarthquake(10.0); say("quake on") end
  if t == 27 or t == 47 then StopEarthquake(); say(string.format("quake off, tilt %.4f", worst)) end
  if t == 55 then say("done") end
end
