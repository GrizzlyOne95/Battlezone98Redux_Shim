-- Scavenger instant start ([SinglePlayer] SmartScavengerPathing), about 40 s. Six Scavengers are placed at t=10 with scrap 60 m ahead of each.
-- Reports seconds until each has moved 3 m. Stock coasts 5 s after birth; with the option on they should set off at once.
local t0, last, home, s = nil, -1, nil, {}
local function say(m) print(string.format("[SCAVSTART] t=%.1f %s", GetTime() - t0, m)) end
local function at(dx, dz) local x, z = home.x + dx, home.z + dz; return SetVector(x, GetTerrainHeightAndNormal(SetVector(x, 0, z)), z) end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then t0 = GetTime(); home = GetPosition(me); SetMaxScrap(1, 100); SetScrap(1, 0); say("ready")
    for i = 1, 6 do for j = -1, 1 do BuildObject("npscr1", 0, at(-280 + i * 80 + j * 4, 120)) end end end
  local t = GetTime() - t0
  if t >= 10 and not s[1] then for i = 1, 6 do local h = BuildObject("avscav", 1, at(-280 + i * 80, 60)); s[i] = { h = h, t = GetTime(), p = GetPosition(h) } end say("six scavengers placed") end
  for i, v in ipairs(s) do if not v.done and IsValid(v.h) and GetDistance(v.h, v.p) > 3 then v.done = GetTime() - v.t end end
  if math.floor(t) == 35 and last ~= 35 then last = 35
    local o = ""; for _, v in ipairs(s) do o = o .. (v.done and string.format(" %.1f", v.done) or " never") end say("seconds until moving:" .. o); say("done") end
end
