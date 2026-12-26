-- Live check of the static, the warning lights and the round contacts: a heavy hit at 8 s leaves hull and ammo low.
local function say(...) print("FILMTEST", ...) end
local t0, step, boarded = nil, 0, false
-- On foot (some maps): board a tank first, through EXU.
local function board(h)
    boarded = true; if not IsPerson(h) then return end
    local f, err = package.loadlib([[C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux\addon\ISDF Chronicles\exu.dll]], "luaopen_exu")
    if not f then say("no exu", err) return end
    local ok, m = pcall(f, "exu"); local exu = ok and (type(m) == "table" and m or package.loaded.exu); if not exu then say("no exu", m) return end
    local p = GetPosition(h); local c = BuildObject("avtank", 1, SetVector(p.x + 15, p.y + 2, p.z)); exu.SetAsUser(c); say("boarded")
end
function Update()
    local h = GetPlayerHandle(); if not IsValid(h) then return end
    if not boarded then board(h) return end
    t0 = t0 or GetTime(); local t = GetTime() - t0
    if step == 0 then
        step = 1; SetCurHealth(h, GetMaxHealth(h) * .7); SetCurAmmo(h, GetMaxAmmo(h) * .5); SetScrap(1, 48); local p = GetPosition(h)
        for i, d in ipairs({ { 60, 90 }, { -80, 40 }, { 20, 140 } }) do local e = BuildObject("svfigh", 2, SetVector(p.x + d[1], p.y, p.z + d[2])); Stop(e, 1); SetIndependence(e, 0); end
        BuildObject("avtank", 1, SetVector(p.x - 40, p.y, p.z - 30)); local f = GetFront(h); say("ready", GetOdf(h), "front", f.x, f.z)
    elseif step == 1 and t > 8 then
        step = 2; SetCurHealth(h, GetMaxHealth(h) * .2); SetCurAmmo(h, GetMaxAmmo(h) * .1); say("hit", GetCurHealth(h), GetCurAmmo(h))
    end
end
