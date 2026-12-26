-- The dash and the target camera's inset: a friend 14 m ahead facing the player is the target, from 8 s an enemy 14 m ahead.
local t0, step, a, b = nil, 0
local function say(...) print("FILMTEST", ...) end
function Start() SetScrap(1, 48) end
function Update()
    local h = GetPlayerHandle(); if not IsValid(h) then return end
    t0 = t0 or GetTime(); local t = GetTime() - t0; local p, f = GetPosition(h), GetFront(h)
    if step == 0 then
        step = 1; local q = SetVector(p.x + f.x * 14, p.y, p.z + f.z * 14); a = BuildObject("avtank", 1, BuildDirectionalMatrix(q, SetVector(-f.x, 0, -f.z))); Stop(a, 1); SetUserTarget(a); say("friend", a)
    elseif step == 1 and t > 8 then
        step = 2; RemoveObject(a); local q = SetVector(p.x + f.x * 14, p.y, p.z + f.z * 14); b = BuildObject("svfigh", 2, BuildDirectionalMatrix(q, SetVector(-f.x, 0, -f.z))); Stop(b, 1); SetIndependence(b, 0); SetUserTarget(b); say("enemy", b)
    end
end
