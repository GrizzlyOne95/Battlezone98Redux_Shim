-- SSR terrain fixture (#1601). Stands in for an lcbworld map's Lua while the
-- capture script runs, then is restored. Finds the steepest terrain near the
-- player, parks a tank and an ammo pickup at the foot of that wall, and holds a
-- fixed camera on them, so screen-space reflections of the objects on the wall
-- (the bug) and on the tank's hull (must stay) can be compared between builds.
-- Uses only stock globals.

local elapsed = 0.0
local player, aim, tank, ammo
local cameraOn = false

local function trace(message)
    print(string.format("[SSRWALL] t=%.2f %s", elapsed, message))
end

local function ground(x, z)
    local h, n = GetTerrainHeightAndNormal(SetVector(x, 0.0, z))
    return h, n
end

-- Steepest sample on a 10 m grid within 600 m of the player that is not a
-- one-cell spike (its neighbours 10 m out along the slope are steep too).
local function findWall(origin)
    local best, bestNy
    for dz = -600, 600, 10 do
        for dx = -600, 600, 10 do
            local x, z = origin.x + dx, origin.z + dz
            local _, n = ground(x, z)
            if n and n.y > 0.05 and (not bestNy or n.y < bestNy) then
                local len = math.sqrt(n.x * n.x + n.z * n.z)
                if len > 0.01 then
                    local _, n2 = ground(x + n.x / len * 10.0, z + n.z / len * 10.0)
                    if n2 and n2.y < 0.6 then
                        best, bestNy = { x = x, z = z, n = n }, n.y
                    end
                end
            end
        end
    end
    return best, bestNy
end

local function setup()
    player = GetPlayerHandle()
    if not IsValid(player) then
        trace("ERROR no player")
        return
    end
    SetIndependence(player, 0)
    Stop(player, 1)
    local origin = GetPosition(player)
    local wall, ny = findWall(origin)
    if not wall then
        trace("ERROR no steep terrain found")
        return
    end
    local len = math.sqrt(wall.n.x * wall.n.x + wall.n.z * wall.n.z)
    local ox, oz = wall.n.x / len, wall.n.z / len -- out of the wall, downhill
    -- Walk downhill to the wall's foot (first sample flatter than 0.85).
    local fx, fz = wall.x, wall.z
    for step = 1, 30 do
        local x, z = wall.x + ox * step * 3.0, wall.z + oz * step * 3.0
        fx, fz = x, z
        local _, n = ground(x, z)
        if n and n.y > 0.85 then
            break
        end
    end
    local fy = ground(fx, fz)
    local wallTop = ground(wall.x, wall.z)
    -- Objects a few metres out from the foot; viewer 45 m out, facing the wall.
    local ax, az = fx + ox * 4.0, fz + oz * 4.0
    ammo = BuildObject("apammo", 0, SetVector(ax, ground(ax, az) + 0.5, az))
    local tx, tz = fx + ox * 9.0 - oz * 6.0, fz + oz * 9.0 + ox * 6.0
    local tpos = SetVector(tx, ground(tx, tz) + 1.5, tz)
    tank = BuildObject("avtank", 1, tpos)
    if IsValid(tank) then
        SetTransform(tank, BuildDirectionalMatrix(tpos, SetVector(-oz, 0.0, ox)))
        SetIndependence(tank, 0)
        Stop(tank, 1)
    end
    local vx, vz = fx + ox * 45.0, fz + oz * 45.0
    local vpos = SetVector(vx, ground(vx, vz) + 2.0, vz)
    SetTransform(player, BuildDirectionalMatrix(vpos, SetVector(-ox, 0.0, -oz)))
    aim = BuildObject("apcamr", 1, SetVector(fx, fy + 6.0, fz))
    trace(string.format(
        "wall=(%.1f, %.1f) ny=%.3f wallY=%.1f foot=(%.1f, %.1f) footY=%.1f out=(%.2f, %.2f) " ..
        "viewer=(%.1f, %.1f) tank=%s ammo=%s aim=%s",
        wall.x, wall.z, ny, wallTop, fx, fz, fy, ox, oz, vx, vz,
        tostring(IsValid(tank)), tostring(IsValid(ammo)), tostring(IsValid(aim))))
end

function Start()
    trace("start")
    setup()
    trace("ready")
end

function Update(dt)
    elapsed = elapsed + (dt or 0.0)
    if IsValid(player) and IsValid(aim) then
        if not cameraOn then
            CameraReady()
            cameraOn = true
        end
        CameraObject(player, 0, 800, 0, aim)
    end
end
