-- Satellite follow camera (RtsFollowCamera = 1): switching units, toggling off, nothing selected, re-entry.
-- Replace addon\lcbench\lcbench.lua for the run (back it up first). Keys: Backspace satellite view, J select an idle unit,
-- Shift+C follow, C centre on the player.
--  K sends the selected tank 400 m away   U sends the other one
local t0, last, h = nil, -1, {}
local function say(s) print(string.format("[FOLLOW] t=%.0f %s", t0 and GetTime() - t0 or 0, s)) end
local function go(u, sign) Goto(u, SetVector(h.home.x + 400 * sign, h.home.y, h.home.z + 100), 0) end
function GameKey(k)
  if k == "K" then for i, u in ipairs(h.units) do if IsValid(u) and IsSelected(u) then go(u, i == 1 and 1 or -1); say("sent " .. i) end end
  elseif k == "U" then for i, u in ipairs(h.units) do if IsValid(u) and not IsSelected(u) then go(u, i == 1 and 1 or -1); say("sent " .. i) end end end
end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then
    t0 = GetTime(); h.home = GetPosition(me); h.units = {}
    local function at(x, z) local p = SetVector(h.home.x + x, 0, h.home.z + z); p.y = GetTerrainHeightAndNormal(p); return p end
    BuildObject("abspow", 1, at(-60, 60)); BuildObject("abcomm", 1, at(-60, 100))
    for i, x in ipairs({ 40, -40 }) do h.units[i] = BuildObject("avtank", 1, at(x, 40)); SetCommand(h.units[i], AiCommand["STOP"], 1); SetIndependence(h.units[i], 0) end
  end
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  local s = ""
  for i, u in ipairs(h.units) do
    local p = IsValid(u) and GetPosition(u)
    s = s .. string.format(" unit%d=%s %s", i, p and string.format("%.0f,%.0f", p.x - h.home.x, p.z - h.home.z) or "gone", p and tostring(IsSelected(u)) or "")
  end
  say(s)
end
