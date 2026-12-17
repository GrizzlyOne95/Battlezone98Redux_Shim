-- [Gameplay] GroupStrip: groups made by hand, units dying, a long name. AutoGroupNewUnits = 0. About 70 s.
-- Copy gslong.odf next to lcbench.lua and replace lcbench.lua (back it up first).
-- Press Ctrl+1, Ctrl+F5 (four rocket tanks) and Ctrl+2, Ctrl+F6 (two long-named turrets) before t = 30.
-- t = 30: two tanks are removed; t = 40: the other two; t = 50: one turret. The strip must follow each time.
local t0, last, tanks, turrets = nil, -1, {}, {}
local function say(s) print(string.format("[GRPSTRIP] t=%d %s", last, s)) end
local function put(odf, dx, dz)
  local p = GetPosition(GetPlayerHandle()); local x, z = p.x + dx, p.z + dz
  return BuildObject(odf, 1, SetVector(x, GetTerrainHeightAndNormal(SetVector(x, 0, z)), z))
end
function Update()
  if not IsValid(GetPlayerHandle()) then return end
  if not t0 then
    t0 = GetTime(); last = 0; SetMaxPilot(1, 100); SetPilot(1, 100)
    for i = 1, 4 do tanks[i] = put("avrckt", -60 + i * 20, 70) end
    for i = 1, 2 do turrets[i] = put("gslong", -60 + i * 30, 100) end
    say("ready")
  end
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  if t == 30 then RemoveObject(tanks[1]); RemoveObject(tanks[2]); say("two tanks gone") end
  if t == 40 then RemoveObject(tanks[3]); RemoveObject(tanks[4]); say("all tanks gone") end
  if t == 50 then RemoveObject(turrets[1]); say("one turret gone") end
  if t == 60 then say("done") end
end
