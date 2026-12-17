-- ODF weapon keys, about 75 s, runs by itself. Copy the .odf files here and this file (as lcbench.lua) into addon\lcbench (back it up first).
--  [SeismicWaveClass] walkerVelocityScale: three tanks with a Thumper each fire at their own idle enemy walker, 60 m away:
--    no key (stock launch), 0 (walker stays down), 2 (higher launch). Reports each walker's highest rise and top speed.
--  shotAlternate = 1 on a machinegun pair: log says "fires as a cannon" for wkmga, wkmgt (= true) and wkmgv (with salvoCount = 2), not for the stock pair.
local lanes = { { "none", "wktnkn", "avwalk", -240 }, { "0", "wktnk0", "avwalk", -80 }, { "2", "wktnk2", "avwalk", 80 },
  { "alternate", "wktnkm", "svrecy", 240 }, { "stock pair", "wktnks", "svrecy", 400 },
  { "alternate true", "wktnkt", "svrecy", 560 }, { "alternate + salvo", "wktnkv", "svrecy", -400 } }
local t0, last, home = nil, -1, nil
local function say(s) print(string.format("[WKTEST] t=%.0f %s", GetTime() - t0, s)) end
local function at(dx, dz) local x, z = home.x + dx, home.z + dz; return SetVector(x, GetTerrainHeightAndNormal(SetVector(x, 0, z)), z) end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then
    t0 = GetTime(); home = GetPosition(me)
    for _, l in ipairs(lanes) do
      l.gun = BuildObject(l[2], 1, at(l[4], 100)); l.foe = BuildObject(l[3], 2, at(l[4], 160))
      say(l[1] .. (IsValid(l.gun) and "" or " FAIL no tank") .. (IsValid(l.foe) and "" or " FAIL no target"))
      SetIndependence(l.foe, 0); Stop(l.foe, 1); SetPerceivedTeam(l.gun, 2); l.hp = GetCurHealth(l.foe); l.rise, l.speed = 0, 0
    end
    return
  end
  for _, l in ipairs(lanes) do
    if IsValid(l.foe) and GetTime() - t0 > 4 then
      local p = GetPosition(l.foe); l.ref = l.ref or p.y - GetTerrainHeightAndNormal(p)
      l.rise = math.max(l.rise, p.y - GetTerrainHeightAndNormal(p) - l.ref); l.speed = math.max(l.speed, Length(GetVelocity(l.foe)))
    end
  end
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  if t == 5 then for _, l in ipairs(lanes) do Attack(l.gun, l.foe, 1) end say("attack ordered") end
  if t == 70 then
    for _, l in ipairs(lanes) do
      say(string.format("%s: rise %.1f m, top speed %.1f, target lost %.0f, tank ammo %.0f", l[1], l.rise, l.speed,
        l.hp - (IsValid(l.foe) and GetCurHealth(l.foe) or 0), IsValid(l.gun) and GetCurAmmo(l.gun) or -1))
    end
    say("done")
  end
end
