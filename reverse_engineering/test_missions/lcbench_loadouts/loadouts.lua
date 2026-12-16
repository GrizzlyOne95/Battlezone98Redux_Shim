-- UnitLoadouts live test ([Gameplay] UnitLoadouts = 1, [ProducerBuildMenus] Enabled = 1). Replace addon\lcbench\lcbench.lua
-- for the run (back it up first) and drive the menu with Send-BZRMissionKey. Prints [LOTEST] once a second: scrap, the
-- selected producer and every tank built, with its weapons. Recycler, Factory and Armory each stand on their own geyser.
local t0, last, h, seen = nil, -1, {}, {}
local function say(s) print(string.format("[LOTEST] t=%.0f %s", t0 and GetTime() - t0 or 0, s)) end
local function at(dx, dz)
  local p = GetPosition(GetPlayerHandle()); local x, z = p.x + dx, p.z + dz
  return SetVector(x, GetTerrainHeightAndNormal(SetVector(x, 0, z)), z)
end
local FACTORY = "pgmuf" -- "avmuf" for the stock flat list; pgmuf has category pages: copy the stock avmuf.odf to
                        -- addon/lcbench/pgmuf.odf, add baseName = "avmuf" under [GameObjectClass]
                        -- (without it the game crashes on the missing pgmuf model) and buildMenuRoot = pgroot under [ProducerClass],
                        -- then copy pgroot.odf, pgtank.odf and pgsub.odf there too
local function producer(odf, dx, dz)
  BuildObject("eggeizr1", 0, at(dx, dz)); return BuildObject(odf, 1, at(dx, dz))
end
local function weapons(u)
  local w = {}; for i = 0, 4 do local c = GetWeaponClass(u, i); w[#w + 1] = tostring(c) end; return table.concat(w, ",")
end
-- K removes the Armory, J adds it back.
function GameKey(k)
  say("key " .. tostring(k))
  if k == "K" then RemoveObject(h.slf) elseif k == "J" then h.slf = producer("avslf", 160, 160); SetCommand(h.slf, AiCommand["GO_TO_GEYSER"], 1) end
end
function Update()
  if not IsValid(GetPlayerHandle()) then return end
  if not t0 then
    t0 = GetTime(); SetMaxScrap(1, 200); SetScrap(1, 150); SetMaxPilot(1, 50); SetPilot(1, 40)
    h.recy = producer("avrecy", -60, 120); h.muf = producer(FACTORY, 60, 120); h.slf = producer("avslf", 160, 160)
  end
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  -- One at a time, so they do not pick the same geyser.
  local go = ({[3] = h.muf, [12] = h.slf, [21] = h.recy})[t]; if go then SetCommand(go, AiCommand["GO_TO_GEYSER"], 1) end
  if t == 30 then say("READY") end
  for u in AllCraft() do
    if GetTeamNum(u) == 1 and u ~= GetPlayerHandle() and not seen[u] and u ~= h.recy and u ~= h.muf and u ~= h.slf then
      seen[u] = true; say("BUILT " .. tostring(GetOdf(u)) .. " weapons=" .. weapons(u))
    end
  end
  say(string.format("scrap=%d pilots=%d sel recy=%s muf=%s", GetScrap(1), GetPilot(1), tostring(IsSelected(h.recy)), tostring(IsSelected(h.muf))))
end
