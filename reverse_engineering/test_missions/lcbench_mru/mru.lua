-- MruGameplay live test. Copy the .odf files into addon\lcbench and replace lcbench.lua for the run (back it up first).
-- Prints [MRUTEST]; pairs with [MRU] lines in openshim.log. One cluster per MRU type, 300 m apart: "near" 25 m,
-- "far" 80 m (outside the 60 m service radius), "foe" an enemy at 35 m. All start at 40% hull and 40% ammo.
local t0, last, c, st = nil, -10, {}, {}
local function say(s) print(string.format("[MRUTEST] t=%.1f %s", t0 and GetTime() - t0 or 0, s)) end
local function at(dx, dz) local p = GetPosition(GetPlayerHandle()); local x, z = p.x + dx, p.z + dz; return SetVector(x, GetTerrainHeightAndNormal(SetVector(x, 0, z)), z) end
local function hurt(u) SetCurHealth(u, GetMaxHealth(u) * 0.4); SetCurAmmo(u, GetMaxAmmo(u) * 0.4); SetIndependence(u, 0) end
local function pct(u) if not u or not IsAlive(u) then return "dead" end return string.format("hp%.0f am%.0f", GetHealth(u) * 100, GetAmmo(u) * 100) end
local types = {{"mruserv", 1}, {"mrufree", 1}, {"mruidle", 1}, {"mrubare", 1}, {"mruserv", 2}}
local function build()
  for i, d in ipairs(types) do
    local x, z = (i - 3) * 300, 300; local k = {name = d[1] .. "/T" .. d[2]}; c[i] = k
    k.mru = BuildObject(d[1], d[2], at(x, z)); local own, foe = "avtank", "svtank"; if d[2] == 2 then own, foe = foe, own end
    k.near = BuildObject(own, d[2], at(x + 25, z)); k.far = BuildObject(own, d[2], at(x - 80, z)); k.foe = BuildObject(foe, 3 - d[2], at(x, z + 35))
    for _, n in ipairs({"near", "far", "foe"}) do hurt(k[n]) end
    if k.mru then SetIndependence(k.mru, 0) else say("FAIL could not build " .. d[1]) end
  end
end
local steps = {
  {45, function() SetCurAmmo(c[1].mru, GetMaxAmmo(c[1].mru)); hurt(c[1].near); say("gauge of 1 refilled, its near tank hurt again") end},
  {70, function() say("1 MRU ordered to Attack its foe, then Hunt at t=80"); Attack(c[1].mru, c[1].foe) end},
  {80, function() Hunt(c[1].mru) end},
  {90, function() SetIndependence(c[5].mru, 1); Goto(c[2].mru, at(-300, 420)); hurt(c[2].near); say("2 MRU moves 120 m off: service while moving") end},
  {110, function() Damage(c[2].mru, 100000); c[2].mru = BuildObject("mrufree", 1, at(-300, 300)); hurt(c[2].near); say("2 MRU destroyed, a new one built") end},
  {135, function() say("DONE") end},
}
function Start() end
function Update()
  if not t0 then if not IsValid(GetPlayerHandle()) then return end t0 = GetTime(); build() end
  local t = GetTime() - t0
  if t - last >= 5 then last = t
    for i, k in ipairs(c) do say(string.format("%d %s gauge %s cmd%s tgt %s | near %s | far %s | foe %s", i, k.name, k.mru and IsValid(k.mru) and string.format("%.0f", GetCurAmmo(k.mru)) or "gone",
      k.mru and IsValid(k.mru) and tostring(GetCurrentCommand(k.mru)) or "-", k.mru and IsValid(k.mru) and tostring(GetTarget(k.mru)) or "-", pct(k.near), pct(k.far), pct(k.foe))) end end
  local s = steps[(st.n or 0) + 1]
  if s and t >= s[1] then st.n = (st.n or 0) + 1; local ok, e = pcall(s[2]); if not ok then say("ERROR " .. tostring(e)) end end
end
