-- meshretry.lua -- lcbench fixture for the failed-mesh retry limiter
-- ([Fixes] FailedMeshRetryLimit).
--
-- Deploy as addon/lcbench/lcbench.lua over the live_combat_scaling world, with
-- a map pack's observer.* copied next to it, then launch
-- `battlezone98redux.exe lcbench.bzn` (see run_lcmeshretry.ps1). observer.mesh
-- names a material that does not exist, so its entity cannot be built.
--
-- On the first Update it builds one "observer" on team 1 near the player;
-- stock then retries the failed build every frame ("ERROR: could not load
-- observer.mesh" in BZLogger.txt each time), the limiter about every 5 s.
-- After RUN_SECONDS it prints the frame count and DONE. Lua 5.1.

local RUN_SECONDS = 40
local frames = 0
local built = false
local done = false

function Start()
    print("[LCMESH] START")
    -- The engine preloads the mesh of every class whose ODF loads between
    -- mission setup and the mesh preload. The failed preload is what leaves
    -- later builds throwing (community night 2026-12-05); without it Ogre falls
    -- back to its default material and the build succeeds. Loading the class
    -- here (build + remove) gets "observer" into that preload.
    local h = BuildObject("observer", 1, SetVector(0, 0, 0))
    if h then RemoveObject(h) end
    print("[LCMESH] observer class loaded in Start: " .. tostring(h))
end

function Update()
    if done then return end
    frames = frames + 1
    if not built and GetTime() >= 3 then
        built = true
        local player = GetPlayerHandle()
        local pos = player and GetPosition(player) or SetVector(0, 0, 0)
        local h = BuildObject("observer", 1, SetVector(pos.x + 40, pos.y, pos.z + 40))
        print("[LCMESH] built observer: " .. tostring(h))
    end
    local t = GetTime()
    if t >= RUN_SECONDS then
        done = true
        print("[LCMESH] FRAMES " .. frames .. " in " .. string.format("%.1f", t) .. " s")
        print("[LCMESH] DONE")
    end
end
