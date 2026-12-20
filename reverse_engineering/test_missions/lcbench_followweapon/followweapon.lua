-- FollowTask null-weapon crash (#1648). Deployed as addon\lcbench\lcbench.lua by
-- reverse_engineering/run_lcfollowweapon.ps1. Prints [FWPN] once a second.
--  t=0   two team-1 avtanks 40 m from the player, each told to follow the player:
--        "mask" gets SetWeaponMask(h, 0), "nil" loses slot 0 to GiveWeapon(h, nil, 0)
--        (the avtank's only mask slot), so neither has a weapon in its mask slots.
--  t=3   an enemy tank 150 m away, held, so the fire block has something to look at.
--  Builds without the fix crash once a follower settles into close follow.
--  t=45  DONE
local t0, last, h = nil, -1, {}
local function say(s) print(string.format("[FWPN] t=%.0f %s", t0 and GetTime() - t0 or 0, s)) end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then
    t0 = GetTime(); h.home = GetPosition(me)
    local function at(x, z) local p = SetVector(h.home.x + x, 0, h.home.z + z); p.y = GetTerrainHeightAndNormal(p); return p end
    h.at = at
    h.mask = BuildObject("avtank", 1, at(40, 40)); SetWeaponMask(h.mask, 0)
    h.nilw = BuildObject("avtank", 1, at(-40, 40)); GiveWeapon(h.nilw, nil, 0)
    Follow(h.mask, me, 1); Follow(h.nilw, me, 1)
  end
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  if t == 3 then h.bad = BuildObject("svtank", 2, h.at(0, 150)); SetCommand(h.bad, AiCommand["STOP"], 1); SetIndependence(h.bad, 0) end
  local function d(u) return IsValid(u) and string.format("%.0f", GetDistance(u, me)) or "gone" end
  say(string.format("mask=%s nil=%s", d(h.mask), d(h.nilw)))
  if t == 45 then say("DONE") end
end
