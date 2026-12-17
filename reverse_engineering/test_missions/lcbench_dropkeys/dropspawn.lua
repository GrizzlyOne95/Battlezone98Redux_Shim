-- When does a Lua-made Day Wrecker fall by itself? About 45 s. Uses dkfall.odf (fallOnSpawn = 1) and the stock bomb.
-- Each lane: made on the ground or 300 m up, then moved up with SetPosition in the same tick or not. Reports height each 5 s and when it ended.
local lanes = { { "stock, ground, moved up", "apwrck", false, true }, { "key, ground, moved up", "dkfall", false, true },
  { "stock, made in the air", "apwrck", true, false }, { "stock, left on the ground", "apwrck", false, false } }
local t0, last, home = nil, -1, nil
local function say(s) print(string.format("[SPAWNTEST] t=%.1f %s", GetTime() - t0, s)) end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then
    t0 = GetTime(); home = GetPosition(me)
    for i, l in ipairs(lanes) do
      local x, z = home.x - 1125 + i * 450, home.z + 350; local y = GetTerrainHeightAndNormal(SetVector(x, 0, z))
      l.h = BuildObject(l[2], 1, SetVector(x, l[3] and y + 300 or y, z)); if l[4] then SetPosition(l.h, SetVector(x, y + 300, z)) end
      l.p = GetPosition(l.h) or SetVector(x, y, z)
      say(string.format("%s: made, %.0f m up", l[1], l.p.y - y))
    end
    say("ready")
  end
  local t = math.floor(GetTime() - t0)
  for _, l in ipairs(lanes) do if not l.done then
    if IsValid(l.h) and IsAlive(l.h) then l.p = GetPosition(l.h) or l.p; if t ~= last and t % 5 == 0 then say(string.format("  %s: %.0f m", l[1], l.p.y - GetTerrainHeightAndNormal(l.p))) end
    else l.done = true; say(string.format("%s: gone, last seen %.0f m up", l[1], l.p.y - GetTerrainHeightAndNormal(l.p))) end
  end end
  if t ~= last and t == 45 then say("done") end; last = t
end
