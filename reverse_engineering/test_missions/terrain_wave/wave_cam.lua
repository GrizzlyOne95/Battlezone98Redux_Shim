-- BZ 1.5 terrain wave fixture. Stands in for alyard.lua (Legacy Instant
-- Action, TRN [NormalView] wave=0 = lava) while capture_terrain_wave.ps1 runs,
-- then is restored. Parks the player on the ground south of the lava river
-- (.mat cells z 24..32, world z 99040..99220; lava kills a craft on it) facing
-- north, and holds a camera 80 m ahead and 15 m down, a few metres above the
-- lava, looking east along the band and its south shore, where the old
-- per-tile wave split the terrain open. Uses only stock globals.

local elapsed = 0.0
local player, aim
local cameraOn = false

local function trace(message)
    print(string.format("[WAVECAM] t=%.2f %s", elapsed, message))
end

local function ground(x, z)
    return GetTerrainHeightAndNormal(SetVector(x, 0.0, z))
end

function Start()
    trace("start")
    player = GetPlayerHandle()
    if not IsValid(player) then
        trace("ERROR no player")
        return
    end
    SetIndependence(player, 0)
    Stop(player, 1)
    local vx, vz = 2700.0, 98990.0
    local vpos = SetVector(vx, ground(vx, vz) + 2.0, vz)
    SetTransform(player, BuildDirectionalMatrix(vpos, SetVector(0.0, 0.0, 1.0)))
    local ax, az = 2900.0, 99120.0
    local ay = ground(ax, az)
    aim = BuildObject("apcamr", 1, SetVector(ax, ay + 1.0, az))
    trace(string.format("viewer=(%.1f, %.1f) viewerY=%.1f aim=(%.1f, %.1f) aimY=%.1f aimValid=%s",
        vx, vz, vpos.y, ax, az, ay, tostring(IsValid(aim))))
    trace("ready")
end

function Update(dt)
    elapsed = elapsed + (dt or 0.0)
    if IsValid(player) and IsValid(aim) then
        if not cameraOn then
            CameraReady()
            cameraOn = true
        end
        CameraObject(player, 0, -1500, 8000, aim)
    end
end
