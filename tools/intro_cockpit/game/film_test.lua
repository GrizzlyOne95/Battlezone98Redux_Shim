-- Live check of the 1998 intro cockpit: known hull, ammo and scrap, contacts on the radar, then other values at 15 s.
local t0, step = nil, 0
local function set(h) SetCurHealth(h, GetMaxHealth(h) * .7); SetCurAmmo(h, GetMaxAmmo(h) * .5) end
local function say(...) print("FILMTEST", ...) end
function Start() SetScrap(1, 48) end
function Update()
    local h = GetPlayerHandle(); if not IsValid(h) then return end
    t0 = t0 or GetTime(); local t = GetTime() - t0
    if step == 0 then
        step = 1; set(h); SetScrap(1, 48); local p = GetPosition(h)
        for i, d in ipairs({ { 60, 90 }, { -80, 40 }, { 20, 140 } }) do local e = BuildObject("svfigh", 2, SetVector(p.x + d[1], p.y, p.z + d[2])); Stop(e, 1); SetIndependence(e, 0); end
        BuildObject("avtank", 1, SetVector(p.x - 40, p.y, p.z - 30)); say("ready", GetOdf(h), GetCurHealth(h), GetCurAmmo(h), GetScrap(1))
    end
    if step == 1 and t > 15 then
        step = 2; SetCurHealth(h, GetMaxHealth(h) * .25); SetCurAmmo(h, GetMaxAmmo(h)); SetScrap(1, 7); say("changed", GetCurHealth(h), GetCurAmmo(h), GetScrap(1))
    end
end
