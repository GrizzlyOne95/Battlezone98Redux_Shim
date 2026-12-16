-- PodWaitFix and RtsAutoResupply live test. Replaces addon\lcbench\lcbench.lua for the run (back it up first).
-- Prints [PODTEST] in BZLogger.txt, next to [PODWAIT] and [RTS] lines in openshim.log. Run once with
-- RtsAutoResupply = 3 and once with 0: idle hurt units are also serviced by it, which can call D back.
local t0, step, lastLog, h = nil, 0, -10, {}
local function say(s) print(string.format("[PODTEST] t=%.1f %s", t0 and GetTime() - t0 or 0, s)) end
local function at(dx, dz) local p = GetPosition(GetPlayerHandle()); local x, z = p.x + dx, p.z + dz; return SetVector(x, GetTerrainHeightAndNormal(SetVector(x, 0, z)), z) end
local function st(n)
  local u = h[n]; if not u or not IsValid(u) then return n .. " gone" end
  local f, p = GetFront(u), GetPosition(u)
  return string.format("%s hp%.0f am%.0f cmd%s hdg%.0f d%.0f", n, GetHealth(u) * 100, GetAmmo(u) * 100, tostring(GetCurrentCommand(u)),
    math.deg(math.atan2(f.x, f.z)), GetDistance(u, h.arm))
end
local function hurt(u, frac) SetCurHealth(u, GetMaxHealth(u) * frac) end
local function flat(cx, cz, skip)
  local best, bp = 1e9, nil
  for dx = -150, 150, 15 do for dz = -150, 150, 15 do
    local c = at(cx + dx, cz + dz); local lo, hi = 1e9, -1e9
    for ax = -40, 40, 20 do for az = -40, 40, 20 do
      local y = GetTerrainHeightAndNormal(SetVector(c.x + ax, 0, c.z + az)); lo = math.min(lo, y); hi = math.max(hi, y) end end
    if hi - lo < best and not (skip and Distance3D(c, skip) < 90) then best = hi - lo; bp = c end end end
  return bp, best
end
function Start() end
local steps = {
  {12, function() SetCommand(h.D, AiCommand.GET_REPAIR); say("D ordered Get Repair (Armory idle)") end},
  {90, function() hurt(h.D, 0.3); SetCommand(h.D, AiCommand.GET_REPAIR); say("D hurt again, Get Repair") end},
  {94, function() h.Q = SetVector(h.P.x + 30, h.P.y, h.P.z + 10); Goto(h.D, h.Q); say("D given a new Goto mid-flight: EXPECT it goes there and stays") end},
  {170, function() say("DONE") end},
}
function Update()
  if not t0 then
    if not IsValid(GetPlayerHandle()) then return end
    t0 = GetTime(); SetMaxScrap(1, 100); SetScrap(1, 100); SetPilot(1, 10)
    h.g = BuildObject("eggeizr1", 0, at(120, 120)); h.arm = BuildObject("avslf", 1, at(120, 120))
    h.A = BuildObject("avtank", 1, at(25, 25)); h.B = BuildObject("avtank", 1, at(60, 30)); h.C = BuildObject("avtank", 1, at(90, 0)); local f, r = flat(0, 0); h.D = BuildObject("avtank", 1, f); h.P = f; say(string.format("flat spot range %.1f m", r))
    hurt(h.A, 0.3); Follow(h.A, GetPlayerHandle(), 0); SetCurAmmo(h.B, GetMaxAmmo(h.B) * 0.1); hurt(h.D, 0.3)
    say("A hurt+Follow, B low ammo idle, C healthy control, D hurt")
  end
  local t = GetTime() - t0
  if t - lastLog >= 4 then lastLog = t
    say(string.format("scrap %d armDep=%s busy=%s | %s | %s | %s | %s", GetScrap(1), tostring(IsDeployed(h.arm)), tostring(IsBusy(h.arm)), st("A"), st("B"), st("C"), st("D"))) end
  for u in AllObjects() do
    local o = string.lower(GetOdf(u) or "")
    if string.find(GetClassLabel(u) or "", "repairkit") or string.find(o, "aprepa") or string.find(o, "kit") then
      h.k = h.k or {}; local p = GetPosition(u); local k = tostring(u)
      if not h.k[k] or GetTime() - h.k[k] > 3 then h.k[k] = GetTime(); say(string.format("POD %s %s y%.0f ground%.0f toD %.0f toA %.0f", o, k, p.y, (GetTerrainHeightAndNormal(p)), GetDistance(u, h.D), GetDistance(u, h.A))) end
    end
  end
  if not h.ld or t - h.ld > 1.9 then h.ld = t
    say(string.format("DPOS hp%.0f cmd%s fromspot %.0f fromgoto %.0f", GetHealth(h.D) * 100, tostring(GetCurrentCommand(h.D)), Distance3D(GetPosition(h.D), h.P), h.Q and Distance3D(GetPosition(h.D), h.Q) or -1)) end
  local s = steps[step + 1]
  if s and t >= s[1] then step = step + 1; local ok, e = pcall(s[2]); if not ok then say("ERROR " .. tostring(e)) end end
end
