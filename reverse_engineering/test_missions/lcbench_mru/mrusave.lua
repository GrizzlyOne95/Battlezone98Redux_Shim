-- MRU steps 12 (save and load while deployed, destroy, rebuild) and 17 (OPENSHIM_DISABLE_MRU_CLASS=1: only look at the log and the menu).
-- Copy mrumenu.odf into addon\lcbench and replace lcbench.lua for the run (back it up first; saves too). MruGameplay = 1.
-- 3 then 1 selects the MRU, 9 deploys it, 7/8 drop pods. Ctrl+Home saves, Ctrl+End loads.
-- K = next stage: 1 destroy the MRU   2 build a new one. The tank next to it is damaged again every 20 s.
local S = { stage = 0, pods = 0 }
local last, loaded = -1, false
local function say(s) print(string.format("[MRUSAVE] t=%.0f %s", S.t0 and GetTime() - S.t0 or 0, s)) end
local function put(odf, dx, dz)
  local x, z = S.hx + dx, S.hz + dz
  local u = BuildObject(odf, 1, SetVector(x, GetTerrainHeightAndNormal(SetVector(x, 0, z)), z)); SetIndependence(u, 0); return u
end
function Save() say("saved"); return S end
function Load(a) S = a; loaded = true; last = -1; say("loaded") end
function AddObject(o) local odf = GetOdf(o) or ""; if odf:find("repamine") or odf:find("ammomine") then S.pods = S.pods + 1; say("pod " .. odf) end end
function GameKey(k)
  if k ~= "K" then return end
  S.stage = S.stage + 1; say("stage " .. S.stage)
  if S.stage == 1 then Damage(S.mru, 1000000) elseif S.stage == 2 then S.mru = put("mrumenu", 30, 60) end
end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not S.t0 then
    S.t0 = GetTime(); local p = GetPosition(me); S.hx, S.hz = p.x, p.z
    S.mru = put("mrumenu", 30, 60); S.tank = put("avtank", 45, 75); say("ready")
  end
  local t = math.floor(GetTime() - S.t0); if t == last then return end; last = t
  if t % 20 == 10 and IsValid(S.tank) then SetCurHealth(S.tank, 500); SetCurAmmo(S.tank, 100) end
  local function st(u) return IsAlive(u) and string.format("hp%.0f am%.0f dep=%s cmd%d%s", GetCurHealth(u), GetCurAmmo(u), tostring(IsDeployed(u)), GetCurrentCommand(u), IsSelected(u) and " SEL" or "") or "gone" end
  say((loaded and "(after load) " or "") .. "pods=" .. S.pods .. " | mru " .. st(S.mru) .. " | tank " .. st(S.tank))
end
