-- logspam.lua -- lcbench fixture for the stock-log repeat limiter.
--
-- Deploy as addon/lcbench/lcbench.lua over the live_combat_scaling world, then
-- launch `battlezone98redux.exe lcbench.bzn` (see run_lclogspam.ps1).
--
-- Every frame it prints one identical line (the limiter should write it about
-- once per 5 s plus a summary); once a second it prints a distinct numbered
-- line (never merged). After RUN_SECONDS it prints the frame count and DONE.
-- Lua 5.1.

local RUN_SECONDS = 40
local frames = 0
local nextTick = 1
local done = false

function Start()
    print("[LOGSPAM] START")
end

function Update()
    if done then return end
    frames = frames + 1
    print("[LOGSPAM] identical spam line")
    local t = GetTime()
    if t >= nextTick then
        print("[LOGSPAM] tick " .. nextTick)
        nextTick = nextTick + 1
    end
    if t >= RUN_SECONDS then
        done = true
        print("[LOGSPAM] FRAMES " .. frames .. " in " .. string.format("%.1f", t) .. " s")
        print("[LOGSPAM] DONE")
    end
end
