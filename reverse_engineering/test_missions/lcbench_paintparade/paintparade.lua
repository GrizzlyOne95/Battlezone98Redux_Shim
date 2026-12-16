-- Player Paint on every craft and pilot suit. Replace addon\lcbench\lcbench.lua for the run (back it up first).
-- ini: PlayerPaint = any paint, RenderProfile Enhanced High, Direct3D 11. K boards the next one; press Shift+F4 for the
-- outside view. Every [PARADE] line must have a matching "[PAINT] <material> -> <material>@ospaint_<paint>" in openshim.log.
package.cpath = package.cpath .. ";.\\mods\\3686673790\\?.dll"
local ok, exu = pcall(require, "exu")
local list = {}
for _, f in ipairs({ "av", "sv", "bv", "cv" }) do
  for _, u in ipairs({ "figh", "ltnk", "tank", "hraz", "rckt", "walk", "apc", "artl", "turr", "scav", "haul", "mine", "cnst", "recy", "muf", "slf" }) do
    list[#list + 1] = f .. u
  end
end
for _, odf in ipairs({ "svsav", "bvraz", "cvtnk", "cvhtnk", "bvmru", "bvrdev", "aspilo", "sspilo", "bspilo", "cspilo" }) do list[#list + 1] = odf end
local index, home, current = 0, nil, nil
local function say(s) print("[PARADE] " .. s) end
local function board()
  index = index + 1; local odf = list[index]
  if not odf then say("done"); return end
  local built, h = pcall(BuildObject, odf, 1, home)
  if not built or not IsValid(h) then say(index .. " " .. odf .. " no such object"); return board() end
  local old = current or GetPlayerHandle()
  SetIndependence(h, 0); exu.SetAsUser(h); current = h
  if IsValid(old) and old ~= h then RemoveObject(old) end
  say(index .. " " .. odf .. " material=" .. tostring(exu.GetSubEntityMaterial(h, 0)))
end
function GameKey(k) if k == "K" then local good, err = pcall(board); if not good then say("ERROR " .. tostring(err)) end end end
function Update()
  if home or not IsValid(GetPlayerHandle()) then return end
  home = GetPosition(GetPlayerHandle()); home.y = home.y + 2; say("ready exu=" .. tostring(ok) .. " count=" .. #list)
end
