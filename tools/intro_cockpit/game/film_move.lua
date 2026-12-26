-- Live check of the 1998 intro cockpit's ball and pilots: EXU drives the player; every phase logs heading, slope and speed.
local t0, exu, last, tick = nil, nil, "", 0
local plan = { {4, "stand", {}}, {10, "ahead", {throttle = 1}}, {16, "stop", {}}, {20, "steer-1", {steer = -1}}, {24, "stop2", {}}, {28, "steer+1", {steer = 1}}, {32, "stop3", {}}, {38, "strafe+1", {strafe = 1}}, {999, "rest", {}} }
function Start()
    local f, err = package.loadlib([[C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux\addon\ISDF Chronicles\exu.dll]], "luaopen_exu")
    if not f then print("FILMTEST", "no exu", err) return end
    local ok, m = pcall(f, "exu"); exu = ok and (type(m) == "table" and m or package.loaded.exu)
    SetMaxScrap(1, 60); SetScrap(1, 40); SetMaxPilot(1, 20); SetPilot(1, 12)
end
function Update()
    local h = GetPlayerHandle(); if not IsValid(h) or not exu then return end
    t0 = t0 or GetTime(); local t = GetTime() - t0
    for _, p in ipairs(plan) do
        if t < p[1] then
            exu.SetPlayerInputs(p[3])
            if p[2] ~= last or t > tick then
                last = p[2]; tick = t + 1; local v, m = GetVelocity(h), GetTransform(h); local s = v.x * m.front_x + v.y * m.front_y + v.z * m.front_z; local r = v.x * m.right_x + v.y * m.right_y + v.z * m.right_z
                print(string.format("FILMTEST %.1f %s head=%.0f noseup=%.3f rightup=%.3f ahead=%.1f right=%.1f", t, last, math.deg(math.atan2(m.front_x, m.front_z)), m.front_y, m.right_y, s, r))
            end
            return
        end
    end
end
