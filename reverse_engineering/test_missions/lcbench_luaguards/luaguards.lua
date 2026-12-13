-- luaguards.lua -- lcbench fixture for [Fixes] LuaApiGuards.
--
-- Calls stock Lua functions with arguments stock does not check, one case per
-- tick, and prints BEGIN before and END after each. run_lcluaguards.ps1 writes
-- `LUAGUARD_CASES` ("all" or one case name) above this file and adds path_1 to
-- the map. With guards off most cases crash, so each needs its own launch.
-- Stock globals only. Lua 5.1.

local order, cases = {}, {}
local function case(name, want, fn)
    order[#order + 1] = name
    cases[name] = { want = want, fn = fn }
end

local player, tank, portal, tug, here
local LONG = "objective_name_longer_than_15.otf"

-- Controls: valid calls must keep working.
case("ctl_scrap", "7", function() SetMaxScrap(1, 50) SetScrap(1, 7) return GetScrap(1) end)
case("ctl_team15", "0", function() SetScrap(15, 0) return GetScrap(15) end)
case("ctl_isin", "true", function() return IsIn(tank, "path_1") ~= nil end)
case("ctl_portal", "true", function() ActivatePortal(portal) return portal ~= nil end)
case("ctl_cargo", "nil", function() return GetCargo(tug) end)
case("ctl_odf", "true", function() return OpenODF("avtank") ~= nil end)
case("ctl_player", "true", function() return GetPlayerHandle(1) == player end)
case("ctl_setteam", "3", function() SetTeamNum(tank, 3) local t = GetTeamNum(tank) SetTeamNum(tank, 1) return t end)
-- Stock masks this team to 0, so the call must keep working.
case("ctl_build_16", "0", function()
    local h = BuildObject("avtank", 16, here + SetVector(0, 0, -60))
    local team = GetTeamNum(h)
    RemoveObject(h)
    return team
end)
case("ctl_weapon", "true", function() return GetWeaponClass(tank, 0) ~= nil end)
case("ctl_explosion", "nil", function() return MakeExplosion("xpltrsa", here) end)

case("portal_tank", "error:not a portal", function() ActivatePortal(tank) return IsPortalActive(tank) end)
case("portal_tank_off", "error:not a portal", function() return DeactivatePortal(tank) end)
case("cargo_tank", "error:not a tug", function() return GetCargo(tank) end)
-- The class check lets the player through, and stock showed no failure (#1296).
case("cargo_player", "nil", function() return GetCargo(player) end)
case("odf_long", "true", function() return OpenODF("abcdefghijklmnop") ~= nil end)
case("odf_12", "true", function() return OpenODF("abcdefghijkl") ~= nil end)
case("isin_nil", "error:string expected", function() return IsIn(tank, nil) end)
case("endpath_nil", "error:string expected", function() return IsAtEndOfPath(tank, nil) end)
case("area_nil", "error:string expected", function() return IsInsideArea(nil, tank) end)
case("winding_nil", "error:string expected", function() return GetWindingNumber(nil, tank) end)
case("setname_nil", "error:string expected", function() return SetName(tank, nil) end)
case("send_nil", "error:string expected", function() return Send(0, nil) end)
case("send_func", "error:cannot be sent", function() return Send(0, "~", 1, print, 2) end)
case("send_func_table", "error:cannot be sent", function() return Send(0, "~", { f = print }) end)
case("ctl_send", "true", function() Send(0, "~", 1, "two", { 3 }) return true end)
case("campath_missing", "error:no path", function()
    CameraReady()
    local ok, r = pcall(CameraPath, "no_such_path", 100, 100, tank)
    CameraFinish()
    if not ok then error(r, 0) end
    return r
end)
case("campathpath_nil", "error:string expected", function()
    CameraReady()
    local ok, r = pcall(CameraPathPath, "path_1", 100, 100, nil)
    CameraFinish()
    if not ok then error(r, 0) end
    return r
end)
case("scrap_99", "error:team number", function() return GetScrap(99) end)
case("scrap_set99", "error:team number", function() return SetScrap(99, 5) end)
case("pilot_neg", "error:team number", function() return AddPilot(-1, 5) end)
case("slot_team99", "error:team number", function() return GetTeamSlot(1, 99) end)
case("recycler_99", "error:team number", function() return GetRecyclerHandle(99) end)
case("player_99", "error:team number", function() return GetPlayerHandle(99) end)
case("ally_99", "error:team number", function() return Ally(1, 99) end)
case("aicontrol_big", "error:team number", function() return SetAIControl(1000000, true) end)
case("aip_team", "error:team number", function() return SetAIP("allc.aip", 1000000) end)
-- The runner supplies these plan files. A plan that does not load opens a
-- modal error box, so the long name is left out of "all". Stock cannot open a
-- plan file with a name that long either.
case("ctl_aip", "allc.aip", function() SetAIP("allc.aip", 2) return GetAIP(2) end)
case("aip_15", "luaguard_15.aip", function() SetAIP("luaguard_15.aip", 2) return GetAIP(2) end)
case("x_aip_long", "luaguard_long_p", function() SetAIP("luaguard_long_plan.aip", 2) return GetAIP(2) end)
case("setteam_99", "error:team number", function() SetTeamNum(tank, 99) return GetTeamNum(tank) end)
case("weapon_slot32", "error:weapon slot", function() return GetWeaponClass(tank, 32) end)
-- The engine reads the name on a later update and logs "AudioMessage <name> -
-- not played". The runner prints that line; the name must be intact.
case("sound_15", "nil", function() StartSound("cheekpuppet.wav", player) return StopSound("cheekpuppet.wav", player) end)
case("sound_long", "nil", function()
    StartSound(string.rep("s", 120) .. ".wav", player)
    return StopSound(string.rep("s", 120) .. ".wav", player)
end)
case("display_long", "nil", function() return DisplayMessage(string.rep("d", 5000)) end)
case("audio_long", "true", function()
    longMessage = AudioMessage(string.rep("a", 120) .. ".wav")
    return longMessage ~= nil
end)
case("audio_freed", "nil", function()
    local function play() AudioMessage("lgfreed" .. tostring(math.floor(GetTime())) .. ".wav") end
    play()
    collectgarbage("collect")
    local junk = {}
    for i = 1, 5000 do junk[i] = "junkjunk" .. (10000 + i) .. ".x" end
end)
-- The runner reads the objective count from memory: 1 left means both matched.
case("objective_names", "nil", function()
    ClearObjectives()
    AddObjective("short.otf", "white")
    AddObjective(LONG, "white")
    UpdateObjective(LONG, "green")
    return RemoveObjective(LONG)
end)
-- A script that waits for the missing sound must not wait for ever.
case("audio_long_done", "true", function() return IsAudioMessageDone(longMessage) end)
-- Not a test of the guard: the game replaces a removed player object at once,
-- so this never reaches the state without one.
case("x_nearest_nouser", "?", function()
    RemoveObject(player)
    print("[LUAG] player now " .. tostring(GetPlayerHandle()))
    return GetNearestEnemy(here)
end)

local queue, nextTime, finished = {}, 3, false

function Start()
    player = GetPlayerHandle()
    here = GetPosition(player)
    tank = BuildObject("avtank", 1, here + SetVector(40, 0, 0))
    tug = BuildObject("avhaul", 1, here + SetVector(0, 0, 40))
    portal = BuildObject("cbport", 1, here + SetVector(-120, 0, 0))
    BuildObject("svtank", 2, here + SetVector(60, 0, 60))
    print("[LUAG] START tank=" .. tostring(IsValid(tank)) .. " tug=" .. tostring(IsValid(tug)) ..
        " portal=" .. tostring(IsValid(portal)) .. " paths=" .. tostring(GetPathPointCount("path_1")))
    if LUAGUARD_CASES == "all" then
        for _, name in ipairs(order) do
            if string.sub(name, 1, 2) ~= "x_" then queue[#queue + 1] = name end
        end
    else
        for name in string.gmatch(LUAGUARD_CASES, "[^,]+") do queue[#queue + 1] = name end
    end
end

function Update()
    if finished or GetTime() < nextTime then return end
    local name = table.remove(queue, 1)
    if not name then
        finished = true
        print("[LUAG] DONE")
        return
    end
    nextTime = GetTime() + 0.3
    local c = cases[name]
    print("[LUAG] BEGIN " .. name)
    local ok, r = pcall(c.fn)
    local got = tostring(r)
    -- want "error:<text>": the call must raise a Lua error whose message holds <text>.
    local wantError = string.match(c.want, "^error:(.*)$")
    local verdict
    if wantError then
        verdict = (not ok and string.find(got, wantError, 1, true)) and "PASS" or "FAIL"
    else
        verdict = not ok and "ERROR" or (c.want == "?" and "INFO") or (got == c.want and "PASS") or "FAIL"
    end
    print("[LUAG] END " .. name .. " " .. verdict .. " got=" .. got .. " want=" .. c.want)
end
