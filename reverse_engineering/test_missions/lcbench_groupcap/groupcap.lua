-- Live test: AutoGroupNewUnits, ExtendedUnitCap, the ObjectiveObjects() iterator and GiveWeapon(h, nil, slot).
-- Replace addon\lcbench\lcbench.lua for the run (back it up first). Prints [GCTEST]; needs no key presses.
local t0, last, h, seen, built = nil, -1, {}, {}, 0
local function say(s) print(string.format("[GCTEST] t=%.0f %s", t0 and GetTime() - t0 or 0, s)) end
local function at(dx, dz)
  local p = GetPosition(GetPlayerHandle()); local x, z = p.x + dx, p.z + dz
  return SetVector(x, GetTerrainHeightAndNormal(SetVector(x, 0, z)), z)
end
local function objectives(label)
  local n, distinct, set = 0, 0, {}
  for o in ObjectiveObjects() do
    n = n + 1; if not set[o] then set[o] = true; distinct = distinct + 1 end
    if n >= 20 then break end -- stock returns the first one forever
  end
  say(string.format("OBJECTIVES %s returned=%d distinct=%d", label, n, distinct))
end
local function slots(label)
  local w = {}; for i = 0, 4 do local ok = { GetWeaponClass(h.gun, i) }; w[#w + 1] = tostring(ok[1]) end
  say("WEAPONS " .. label .. ": " .. table.concat(w, ",") .. " mask=" .. tostring(GetWeaponMask and GetWeaponMask(h.gun) or "n/a"))
end
local function selectedWeapon()
  slots("start"); GiveWeapon(h.gun, "ghornet", h.slot); if SetWeaponMask then SetWeaponMask(h.gun, 2 ^ h.slot) end; slots("hornet selected")
end
function Update()
  if not IsValid(GetPlayerHandle()) then return end
  if not t0 then
    t0 = GetTime(); SetMaxScrap(1, 2000); SetScrap(1, 2000); SetMaxPilot(1, 200); SetPilot(1, 200)
    BuildObject("eggeizr1", 0, at(60, 120)); h.muf = BuildObject("avmuf", 1, at(60, 120))
    h.gun = BuildObject("avrckt", 2, at(-80, 60)); h.slot = 1; Stop(h.gun, 1); SetIndependence(h.gun, 0); SetIndependence(GetPlayerHandle(), 0)
    h.o = { BuildObject("avscav", 0, at(-40, 100)), BuildObject("avscav", 0, at(-60, 100)), BuildObject("avscav", 0, at(-80, 100)) }
  end
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  if t == 3 then SetCommand(h.muf, AiCommand["GO_TO_GEYSER"], 1) end
  if t == 4 then for _, o in ipairs(h.o) do SetObjectiveOn(o) end; objectives("three on") end
  if t == 5 then for o in ObjectiveObjects() do SetObjectiveOff(o); h.off = (h.off or 0) + 1; if h.off > 20 then break end end; objectives("after all off") end
  if t == 6 then selectedWeapon() end
  if t == 8 then GiveWeapon(h.gun, nil, h.slot); slots("slot cleared") end
  if t == 10 then say("gun alive " .. tostring(IsAlive(h.gun))) end
  if t >= 18 and built < 13 and IsDeployed(h.muf) and not IsBusy(h.muf) and CanBuild(h.muf) then
    Build(h.muf, built == 12 and "avhraz" or "avtank", 0); h.asked = t
  end
  for u in AllCraft() do
    if GetTeamNum(u) == 1 and u ~= GetPlayerHandle() and u ~= h.muf and not seen[u] then
      seen[u] = true; built = built + 1; say("BUILT " .. built .. " " .. GetOdf(u))
    end
  end
  if t % 20 == 0 then say(string.format("muf deployed=%s busy=%s built=%d scrap=%d", tostring(IsDeployed(h.muf)), tostring(IsBusy(h.muf)), built, GetScrap(1))) end
end
