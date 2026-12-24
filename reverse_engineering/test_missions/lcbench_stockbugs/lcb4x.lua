-- Win and lose rules of an Inst4XMission map after a load (#1821).
-- Setup: copy addon\lcbench to addon\lcb4x with the files renamed to lcb4x.*, write
-- "name = Inst4XMission" for "name = LuaMission" in the .bzn, and put this file next to it.
-- Plan: "ia lcb4x.bzn 20", "qsave 3", "qload 25". 10 s after the load the enemy
-- Recycler is removed: the mission has to be won.
local S, t0, last = {}, nil, -1
local function say(s) print("[S4X] " .. s) end
local function at(p, z) local q = SetVector(p.x, 0, p.z + z); q.y = GetTerrainHeightAndNormal(q); return q end
function Save() return S end
function Load(saved) S = saved or {}; S.loaded = true; say("loaded") end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then
    t0 = GetTime()
    if not S.built then
      S.built = true; local p = GetPosition(me)
      S.own = BuildObject("avrecy", 1, at(p, 60)); S.enemy = BuildObject("svrecy", 2, at(p, 200)); Stop(S.enemy, 1)
    end
  end
  local n = 0; for _ in AllObjects() do n = n + 1 end
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  if t % 4 == 1 then say("t=" .. t .. " objects=" .. n .. " scrap=" .. GetScrap(1)) end
  if S.loaded and t == 10 and IsValid(S.enemy) then say("removing the enemy Recycler"); RemoveObject(S.enemy) end
end
