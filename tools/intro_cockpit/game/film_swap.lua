-- Live check of the 1998 intro cockpit across craft: EXU puts the player in one craft after another, each with its own values.
local t0, n, exu = nil, 0, nil
local odfs = { "svtank", "avwalk", "bvraz", "avscav" }
local function say(...) print("FILMTEST", ...) end
function Start()
    local f, err = package.loadlib([[C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux\addon\ISDF Chronicles\exu.dll]], "luaopen_exu")
    if not f then say("no exu", err) return end
    local ok, m = pcall(f, "exu"); exu = ok and (type(m) == "table" and m or package.loaded.exu); say("exu", ok, type(exu), exu and type(exu.SetAsUser))
end
function Update()
    local h = GetPlayerHandle(); if not IsValid(h) or not exu then return end
    t0 = t0 or GetTime()
    if n < #odfs and GetTime() - t0 > 8 * (n + 1) then
        n = n + 1; local p = GetPosition(h); local c = BuildObject(odfs[n], 1, SetVector(p.x + 25, p.y, p.z))
        SetCurHealth(c, GetMaxHealth(c) * (1 - .2 * n)); SetCurAmmo(c, GetMaxAmmo(c) * .2 * n); SetScrap(1, 5 * n)
        exu.SetAsUser(c); say("swap", odfs[n], GetPlayerHandle() == c, GetCurHealth(c), GetMaxHealth(c), GetCurAmmo(c), GetMaxAmmo(c))
    end
end
