-- DaywreckerDefence live test. Replaces addon\\lcbench\\lcbench.lua for the run (back it up first).
-- Prints [DWTEST]; pairs with [DWDEF] lines in openshim.log. Comets only: spawned in flight at a flat spot
-- held by team 2: D1-D4 idle and facing it, R facing away, U unarmed.
local t0, lastLog, h, dw = nil, -10, {}, {}
local function say(s) print(string.format("[DWTEST] t=%.1f %s", t0 and GetTime() - t0 or 0, s)) end
local function at(dx, dz) local p = GetPosition(GetPlayerHandle()); local x, z = p.x + dx, p.z + dz; return SetVector(x, GetTerrainHeightAndNormal(SetVector(x, 0, z)), z) end
local function flat(cx, cz, skip)
  local best, bp = 1e9, nil
  for dx = -150, 150, 15 do for dz = -150, 150, 15 do
    local c = at(cx + dx, cz + dz); local lo, hi = 1e9, -1e9
    for ax = -40, 40, 20 do for az = -40, 40, 20 do
      local y = GetTerrainHeightAndNormal(SetVector(c.x + ax, 0, c.z + az)); lo = math.min(lo, y); hi = math.max(hi, y) end end
    if hi - lo < best and not (skip and Distance3D(c, skip) < 90) then best = hi - lo; bp = c end end end
  return bp, best
end
local names = {"D1", "D2", "D3", "D4", "R", "U"}
local function off(x, z) local v = SetVector(h.P.x + x, 0, h.P.z + z); v.y = GetTerrainHeightAndNormal(v); return v end
local function unit(n, x, z, face)
  local v = off(x, z); local d = face and SetVector(-x, 0, -z) or SetVector(x, 0, z)
  local u = BuildObject("svtank", 2, BuildDirectionalMatrix(v, Normalize(d))); h[n] = u; Stop(u, 0); return u
end
local function cmds()
  local s = {}
  for _, n in ipairs(names) do local u = h[n]
    s[#s + 1] = (u and IsAlive(u)) and string.format("%s:c%s/%s/%.0fm", n, tostring(GetCurrentCommand(u)), h.bomb and GetCurrentWho(u) == h.bomb and "BOMB" or "-", GetDistance(u, h.P)) or (n .. ":dead") end
  return table.concat(s, " ")
end
local function setup() for _, n in ipairs(names) do if h[n] and IsValid(h[n]) then RemoveObject(h[n]) end end
  unit("D1", 50, 0, true); unit("D2", -50, 0, true); unit("D3", 0, 50, true); unit("D4", 0, -50, true); unit("R", 35, 45, false)
  for s = 0, 4 do GiveWeapon(unit("U", -35, 45, true), "", s) end end
function Start() end
function Update()
  if not t0 then
    if not IsValid(GetPlayerHandle()) then return end
    t0 = GetTime(); SetMaxScrap(1, 200); SetScrap(1, 200)
    local f, r = flat(0, 300); h.P = f; h.g = BuildObject("eggeizr1", 0, at(60, 60)); h.arm = BuildObject("avslf", 1, at(60, 60))
    h.mark = BuildObject("apdrop", 1, f); setup(); h.nextOrder = 10; h.launches = 0
    say(string.format("flat spot range %.1f m, %.0f m from the Armory", r, GetDistance(h.arm, f)))
  end
  local t = GetTime() - t0
  SetScrap(1, 200)
  if not h.live and t >= h.nextOrder and h.launches < 0 then h.nextOrder = t + 45; h.launches = h.launches + 1; setup(); BuildAt(h.arm, "apwrck", h.mark, 1); say("launch order " .. h.launches) end
  if not h.comet and t > 10 then h.comet = true; setup()
end
  if h.comet and not h.live and t >= (h.nextComet or 14) and (h.nc or 0) < 4 then h.nc = (h.nc or 0) + 1; h.nextComet = t + 5
    local v = off(0, -160); v.y = v.y + 15; local c = BuildObject("radarmsl", 1, BuildDirectionalMatrix(v, SetVector(0, 0, 1)))
    if c then SetVelocity(c, SetVector(0, 0, 15)); SetTarget(c, h.D4) end say("comet spawn " .. h.nc .. " " .. tostring(c)) end
  for u in AllObjects() do local o = string.gsub(string.lower(GetOdf(u) or ""), "%.odf.*", ""); o = string.gsub(o, "%z.*", "")
    if (o == "apwrck" or o == "radarmsl") and not dw[u] then dw[u] = {o = o, t = t, n = 0}; h.live = u; h.bomb = u; say("BOMB up " .. o .. " team " .. GetTeamNum(u)) end end
  for u, b in pairs(dw) do if not b.done then
    if IsValid(u) and IsAlive(u) then local p = GetPosition(u); b.y = p.y - GetTerrainHeightAndNormal(p); b.hp = GetCurHealth(u); b.d = Distance3D(p, h.P)
      if t - (b.l or 0) >= 1 then b.l = t; say(string.format("%s y%.0f hp%.0f tospot%.0f | %s", b.o, b.y, b.hp, b.d, cmds())) end
      if t - b.t > 60 then b.done = true; h.live = nil; say("bomb still there after 60 s") end
    else b.done = true; h.live = nil; h.nextOrder = t + 8; say(string.format("BOMB gone %s after %.1f s: last y%.1f hp%.0f tospot%.0f | %s", b.o, t - b.t, b.y or -1, b.hp or -1, b.d or -1, cmds())) end
  end end
  if t >= 150 and not h.fin then h.fin = true; say("DONE") end
end
