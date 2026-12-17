-- Unit groups and units past the 10-slot cap across a save and load. AutoGroupNewUnits = 1, ExtendedUnitCap = 1.
-- Replace addon\lcbench\lcbench.lua for the run (back it up first; saves too). 13 rocket tanks appear; 1 then Y groups them.
-- Ctrl+Home saves, Ctrl+End loads. Prints the unit count every 5 s; "loaded" proves the load ran. The strip must read the same after it.
local t0, last, loaded = nil, -1, false
local function say(s) print(string.format("[GRPSAVE] t=%.0f %s", GetTime() - t0, s)) end
function Save() print("[GRPSAVE] saved"); return t0 end
function Load(a) t0 = a; loaded = true; print("[GRPSAVE] loaded") end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then
    t0 = GetTime(); local p = GetPosition(me); SetMaxPilot(1, 200); SetPilot(1, 200)
    for i = 0, 12 do local x, z = p.x - 60 + (i % 7) * 20, p.z + 60 + math.floor(i / 7) * 20
      BuildObject("avrckt", 1, SetVector(x, GetTerrainHeightAndNormal(SetVector(x, 0, z)), z)) end
    say("ready")
  end
  local t = math.floor((GetTime() - t0) / 5); if t == last then return end; last = t
  local n = 0; for u in AllCraft() do if GetTeamNum(u) == 1 and u ~= me then n = n + 1 end end
  say(n .. " units" .. (loaded and " (after load)" or ""))
end
