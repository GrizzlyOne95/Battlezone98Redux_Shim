-- [Gameplay] ProducerRallyPoints with a Recycler and a Factory selected together, then a save and load. About 170 s.
-- Replace addon\lcbench\lcbench.lua for the run (back it up first; saves too). EXU from Workshop item 3686673790 selects the producers.
-- t = 45: both are selected; press V, Space. t = 60: each builds one unit, which must drive to the rally.
-- After "result, rally set": Ctrl+Home, then Ctrl+End. Rallies are not saved, so the units built 10 s after the load must stay home.
package.cpath = package.cpath .. ";.\\mods\\3686673790\\?.dll"
local exu = require("exu")
local S = { names = { "rally set", "after load" }, phase = 1 }
local last, loadedAt, loaded = -1, nil, false
local function say(s) print(string.format("[RALLYFAC] t=%.0f %s", S.t0 and GetTime() - S.t0 or 0, s)) end
local function at(r, f) local x, z = S.hx + S.fz * r + S.fx * f, S.hz - S.fx * r + S.fz * f
  return SetVector(x, GetTerrainHeightAndNormal(SetVector(x, 0, z)), z) end
local function rel(h) local p = GetPosition(h); local dx, dz = p.x - S.hx, p.z - S.hz
  return string.format("%.0f right, %.0f ahead", dx * S.fz - dz * S.fx, dx * S.fx + dz * S.fz) end
local function where(h) return IsValid(h) and rel(h) or "none" end
function Save() say("saved"); return S end
function Load(a) S = a; loaded = true; last = -1; S.phase = 2; S.turr, S.tank = nil, nil; say("loaded") end
function CreateObject(h)
  if not S.t0 then return end
  local o = GetOdf(h):lower(); if o:find("avturr") then S.turr = h elseif o:find("avtank") then S.tank = h else return end
  say("built " .. o:sub(1, 6) .. " at " .. rel(h))
end
local function build() Build(S.recy, "avturr", 1); Build(S.fact, "avtank", 1)
  say("ordered, deployed: " .. tostring(IsDeployed(S.recy)) .. " " .. tostring(IsDeployed(S.fact))) end
local function result() say("result, " .. S.names[S.phase] .. ": turret " .. where(S.turr) .. " | tank " .. where(S.tank)) end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not S.t0 then
    S.t0 = GetTime(); local p, f = GetPosition(me), GetFront(me); local n = math.sqrt(f.x * f.x + f.z * f.z)
    S.hx, S.hz, S.fx, S.fz = p.x, p.z, f.x / n, f.z / n
    SetMaxScrap(1, 300); SetScrap(1, 300); SetMaxPilot(1, 200); SetPilot(1, 200)
    BuildObject("eggeizr1", 0, at(60, -60)); BuildObject("eggeizr1", 0, at(-60, -60))
    S.recy = BuildObject("avrecy", 1, at(60, -60)); S.fact = BuildObject("avmuf", 1, at(-60, -60)); say("ready")
  end
  if loaded and not loadedAt then loadedAt = GetTime() end -- GetTime() is still 0 inside Load
  local t = math.floor(GetTime() - (loadedAt or S.t0)); if t == last then return end; last = t
  if loadedAt then
    if t == 10 then build() elseif t == 50 then result(); say("done") end
    return
  end
  if t == 2 then SetCommand(S.recy, AiCommand["GO_TO_GEYSER"], 1); SetCommand(S.fact, AiCommand["GO_TO_GEYSER"], 1) end
  if t == 45 then exu.SelectNone(); exu.SelectAdd(S.recy); exu.SelectAdd(S.fact); say("both selected") end
  if t == 60 then build() elseif t == 110 then result() end
end
