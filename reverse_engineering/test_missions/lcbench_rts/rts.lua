-- RTS overlay and quick-command live test. Replace addon\lcbench\lcbench.lua for the run (back it up first) and set
-- RtsWeaponRange, RtsRadarRange, RtsMineRange, RtsRangeLabels, RtsCommandPings, RtsRadarPings, RtsQuickCommands = 1
-- under [Gameplay]. Backspace opens the satellite view (a power plant and comm tower are built). Set FAR = true to put the enemy 700 m out.
-- Keys (Send-BZRMissionKey): J is OpenShim's own idle-unit
-- select, Y targets the enemy, L removes the mines. Prints [RTSTEST] once a second: selection, each unit's command and distance to the player.
local FAR = false
local t0, last, h, mines = nil, -1, {}, {}
local function say(s) print(string.format("[RTSTEST] t=%.0f %s", t0 and GetTime() - t0 or 0, s)) end
local function at(dx, dz)
  local p = GetPosition(GetPlayerHandle()); local x, z = p.x + dx, p.z + dz
  return SetVector(x, GetTerrainHeightAndNormal(SetVector(x, 0, z)), z)
end
function GameKey(k)
  if k == "Y" then SetUserTarget(h.enemy); say("TARGET enemy")
  elseif k == "L" then for _, m in ipairs(mines) do RemoveObject(m) end; mines = {}; say("MINES removed") end
end
function Update()
  if not IsValid(GetPlayerHandle()) then return end
  if not t0 then
    t0 = GetTime(); SetMaxScrap(1, 100); SetScrap(1, 50)
    -- Face the open ground behind the start.
    local me = GetPlayerHandle(); SetTransform(me, BuildDirectionalMatrix(GetPosition(me), -GetFront(me)))
    local f = GetFront(me); local rx, rz = f.z, -f.x
    local function rel(odf, team, ahead, right) return BuildObject(odf, team, at(f.x * ahead + rx * right, f.z * ahead + rz * right)) end
    h.tank = rel("avtank", 1, 70, 0); h.turr = rel("avturr", 1, 70, 25); h.scav = rel("avscav", 1, 70, -25)
    h.artl = rel("avartl", 1, 90, 40); h.recy = rel("avrecy", 1, 100, -50)
    h.enemy = rel("svapc", 2, FAR and 700 or 140, 10); rel("abspow", 1, -40, 40); rel("abcomm", 1, -70, 60); SetMaxHealth(h.enemy, 1000000); SetCurHealth(h.enemy, 1000000)
    for i = 0, 3 do mines[#mines + 1] = rel("proxmine", 1, 45, -24 + i * 16) end
    for _, u in pairs(h) do SetCommand(u, AiCommand["STOP"], 1) end
  end
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  local s = {}
  for _, n in ipairs({ "tank", "turr", "artl" }) do
    local u = h[n]
    if IsValid(u) then s[#s + 1] = string.format("%s sel=%s cmd=%s who=%s d=%.0f", n, tostring(IsSelected(u)), tostring(GetCurrentCommand(u)),
      tostring(GetCurrentWho(u) == h.enemy), GetDistance(u, GetPlayerHandle())) end
  end
  say(table.concat(s, " | "))
end
