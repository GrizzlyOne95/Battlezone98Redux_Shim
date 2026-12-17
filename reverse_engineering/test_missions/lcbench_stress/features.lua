-- Feature stress mission for Run-BZRModeStress.ps1 -MissionLua (mode_stress_features.plan), no input needed.
-- Boards every craft and pilot suit in turn with Player Paint on, while 14 tanks, 12 turrets, 40 objective
-- markers and a running fight are in the mission. Prints "[FEATSTRESS] ... PASS" when every one was boarded and,
-- on DX11, every one drew a paint material (the runner prepends STRESS_RENDERER). Takes about 100 s.
package.cpath = package.cpath .. ";.\\mods\\3686673790\\?.dll;..\\..\\workshop\\content\\301650\\3686673790\\?.dll"
local ok, exu = pcall(require, "exu")
local list = {}
for _, f in ipairs({ "av", "sv", "bv", "cv" }) do
  for _, u in ipairs({ "figh", "ltnk", "tank", "hraz", "rckt", "walk", "apc", "artl", "turr", "scav", "haul", "mine", "cnst", "recy", "muf", "slf" }) do
    list[#list + 1] = f .. u
  end
end
for _, odf in ipairs({ "svsav", "bvraz", "cvtnk", "cvhtnk", "bvmru", "bvrdev", "aspilo", "sspilo", "bspilo", "cspilo" }) do list[#list + 1] = odf end
local index, home, current, t0, nextAt, checkAt = 0, nil, nil, 0, 0, nil
local boarded, painted, missing, bare, waves, finished = 0, 0, {}, {}, 0, false
local friends = {}
local function say(s) print(string.format("[FEATSTRESS] t=%.0f %s", GetTime() - t0, s)) end
local function at(dx, dz) local p = SetVector(home.x + dx, 0, home.z + dz); p.y = GetTerrainHeightAndNormal(p); return p end
local function setup()
  home = GetPosition(GetPlayerHandle()); home.y = home.y + 2; t0 = GetTime(); nextAt = t0 + 3
  for i = 1, 14 do friends[#friends + 1] = BuildObject("avtank", 1, at(150 + (i % 7) * 15, 60 + math.floor(i / 7) * 15)) end
  for i = 1, 12 do friends[#friends + 1] = BuildObject("avturr", 1, at(150 + (i % 6) * 15, 110 + math.floor(i / 6) * 15)) end
  for i = 1, 40 do SetObjectiveOn(BuildObject("apcamr", 1, at(-150 + (i % 8) * 12, 60 + math.floor(i / 8) * 12))) end
  say("ready exu=" .. tostring(ok) .. " craft=" .. #list .. " renderer=" .. tostring(STRESS_RENDERER))
end
local function wave()
  waves = waves + 1
  for i = 1, 6 do
    local e = BuildObject(i % 2 == 0 and "svfigh" or "svtank", 2, at(190 + i * 15, 330))
    for _, f in ipairs(friends) do if IsValid(f) then Attack(e, f); break end end
  end
end
local function check()
  checkAt = nil
  -- The hull is not always the first material (bvtank, cvapc).
  for part = 0, 7 do
    local good, name = pcall(exu.GetSubEntityMaterial, current, part)
    if not good then break end
    if string.find(string.lower(tostring(name)), "ospaint", 1, true) then painted = painted + 1; return end
  end
  bare[#bare + 1] = list[index]
end
local function board()
  index = index + 1; local odf = list[index]
  local built, h = pcall(BuildObject, odf, 1, home)
  if not built or not IsValid(h) then missing[#missing + 1] = odf; return end
  local old = GetPlayerHandle()
  SetIndependence(h, 0); SetMaxHealth(h, 100000); SetCurHealth(h, 100000); exu.SetAsUser(h); current = h
  if IsValid(old) and old ~= h then RemoveObject(old) end
  boarded = boarded + 1; checkAt = GetTime() + 0.8
end
local function finish()
  finished = true
  say("no such object: " .. (#missing > 0 and table.concat(missing, " ") or "none") .. " | without paint: " .. (#bare > 0 and table.concat(bare, " ") or "none"))
  local paintOk = STRESS_RENDERER ~= "DX11" or (painted == boarded)
  local good = ok and paintOk and boarded >= 70
  say(string.format("boarded=%d painted=%d waves=%d %s", boarded, painted, waves, good and "PASS" or "FAIL"))
end
function Update()
  if not IsValid(GetPlayerHandle()) then return end
  if not home then setup(); return end
  local now = GetTime()
  if waves < 4 and now - t0 > 8 + waves * 22 then wave() end
  if checkAt and now >= checkAt then check() end
  if finished or not ok then if not finished then finish() end return end
  if now >= nextAt and not checkAt then
    if index >= #list then finish() else nextAt = now + 1; board() end
  end
end
