-- Stock bugs #1825-#1840 that a mission script can reach. Run with -MissionLua and the
-- plan "ia lcbench.bzn 25", "qsave 3", "qload 25"; prints [SBUG] lines to BZLogger.txt.
-- A leading line may set one of these (each ends or hangs a stock game, so one per run):
--   LONG_LABEL = true   save with a 48-character label (#1831)
--   OPEN_AIP = true     load an .aip that ends inside a comment (#1840)
-- Needs next to lcbench.lua: sbcmt.odf, sblongname1.odf, sbend.aip (see the README lines below).
--   sbcmt.odf        [T]\n/* speed in m/s, 2 * 20\nspeed = 40\n*/\nother = 7
--   sblongname1.odf  [T]\nvalue = 5
--   sbend.aip        any .aip text whose last line is "// end" without a line end
-- After the load every target has to be back on team 2 (#1826) and the objective
-- text still listed (#1827: [SAVESIDE] lines and a frame capture).
local PAIRS = 6
local S = { shooters = {}, targets = {}, loaded = false }
local t0, last, ended = nil, -1, false
local function say(s) print("[SBUG] " .. s) end
local function at(p, x, z)
  local q = SetVector(p.x + x, 0, p.z + z); q.y = GetTerrainHeightAndNormal(q); return q
end
local function teams()
  local out = {}
  for i = 1, PAIRS do local h = S.targets[i]; out[i] = IsValid(h) and GetTeamNum(h) or "-" end
  return table.concat(out, " ")
end
local function read(file, key)
  local odf = OpenODF(file)
  if not odf then return "no file" end
  return tostring((GetODFInt(odf, "T", key, -1)))
end
function Save() return S end
function Load(saved) S = saved; S.loaded = true; say("loaded; teams " .. teams()) end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then
    t0 = GetTime()
    if S.loaded then return end
    local p = GetPosition(me)
    for i = 1, PAIRS do
      S.targets[i] = BuildObject("avrecy", 2, at(p, i * 90 - 300, 160)); Stop(S.targets[i], 1)
      S.shooters[i] = BuildObject("avtank", 1, at(p, i * 90 - 300, 80)); GiveWeapon(S.shooters[i], "gmasgren", 0)
      GiveWeapon(S.shooters[i], "gmasgren", 1); GiveWeapon(S.shooters[i], "gmasgren", 2)
    end
    AddObjective("sbug1", "green", 8, "Script text one"); AddObjective("sbug2", "red", 8, "Script text two")
    AddObjective("sbug_name_over_15", "white", 8, "Long name, once only")
    say("comment odf: speed=" .. read("sbcmt.odf", "speed") .. " (want -1) other=" .. read("sbcmt.odf", "other") .. " (want 7)")
    say("long name odf: value=" .. read("sblongname1.odf", "value") .. " (want 5)")
    if LONG_LABEL then SetLabel(me, string.rep("a", 48)); say("48-character label set") end
    if OPEN_AIP then say("loading sbend.aip"); SetAIP("sbend.aip", 2); say("sbend.aip loaded") end
    return
  end
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  if S.loaded then
    for i = 1, PAIRS do if IsValid(S.shooters[i]) then RemoveObject(S.shooters[i]) end end
    if t == 3 then AddObjective("sbug_name_over_15", "white", 60, "Long name, once only") end
    if t % 4 == 0 then say("after load t=" .. t .. " teams " .. teams()) end
    if DEBRIEF and t == 14 and not ended then ended = true; FailMission(GetTime() + 1, "bd06lsed.des") end
  else
    for i = 1, PAIRS do
      if IsValid(S.targets[i]) and IsValid(S.shooters[i]) and GetTeamNum(S.targets[i]) == 2 then Attack(S.shooters[i], S.targets[i], 1) end
      if IsValid(S.targets[i]) then SetCurHealth(S.targets[i], GetMaxHealth(S.targets[i])) end
      if IsValid(S.shooters[i]) then SetCurAmmo(S.shooters[i], GetMaxAmmo(S.shooters[i])) end
    end
    if t % 2 == 0 then say("t=" .. t .. " teams " .. teams()) end
  end
end
