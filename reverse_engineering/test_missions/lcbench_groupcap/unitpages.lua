-- [Gameplay] ExtendedUnitCap: list page 2 (Alt) for Offense, Defense and Utility, and an 11th turret from the Recycler menu.
-- Replace addon\lcbench\lcbench.lua for the run (back it up first). 13 tanks, 12 turrets, 12 scavengers, a deployed Recycler.
-- 1, 2 or 3 opens a list, Alt shows page 2, a number selects there, Tab leaves. Prints counts and the selection every 2 s.
local t0, last, recy = nil, -1, nil
local kinds = { "avtank", "avturr", "avscav" }
local function say(s) print(string.format("[UNITPAGE] t=%.0f %s", GetTime() - t0, s)) end
local function put(odf, dx, dz)
  local p = GetPosition(GetPlayerHandle()); local x, z = p.x + dx, p.z + dz
  return BuildObject(odf, 1, SetVector(x, GetTerrainHeightAndNormal(SetVector(x, 0, z)), z))
end
function Update()
  if not IsValid(GetPlayerHandle()) then return end
  if not t0 then
    t0 = GetTime(); SetMaxScrap(1, 300); SetScrap(1, 300); SetMaxPilot(1, 200); SetPilot(1, 200)
    put("eggeizr1", 60, -60); recy = put("avrecy", 60, -60)
    for k, n in ipairs({ 13, 12, 12 }) do for i = 0, n - 1 do SetIndependence(put(kinds[k], -80 + (i % 7) * 18, 40 + k * 40 + math.floor(i / 7) * 18), 0) end end
    say("ready")
  end
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  if t == 2 then SetCommand(recy, AiCommand["GO_TO_GEYSER"], 1) end
  if t % 2 == 1 then return end
  local n, sel = { avtank = 0, avturr = 0, avscav = 0 }, {}
  for u in AllCraft() do
    local o = (GetOdf(u) or ""):lower():gsub("%.odf", "")
    if n[o] and u ~= GetPlayerHandle() then n[o] = n[o] + 1; if IsSelected(u) then sel[#sel + 1] = o end end
  end
  say(string.format("tanks %d turrets %d scavs %d recycler %s | selected: %s", n.avtank, n.avturr, n.avscav, tostring(IsDeployed(recy)), table.concat(sel, " ")))
end
