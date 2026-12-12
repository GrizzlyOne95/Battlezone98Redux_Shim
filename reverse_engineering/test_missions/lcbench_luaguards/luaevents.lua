-- luaevents.lua -- lcbench fixture for [Fixes] LuaDeleteObjectInfo and
-- ArmoryPowerupTargeting. Run with run_lcluaguards.ps1 -Fixture luaevents.
--
-- Kills and removes units and checks what the getters say inside DeleteObject,
-- then has an own, an enemy and an allied Armory launch apammo at a point 200 m
-- away and measures where it comes to rest. Stock globals only. Lua 5.1.

local here
local watched = {} -- handle -> what to expect in DeleteObject
local armories, done = {}, false

local function result(name, ok, text)
    print("[LUAG] END " .. name .. " " .. (ok and "PASS" or "FAIL") .. " " .. text)
end

-- A stock getter can return no value at all, which tostring rejects.
local function str(v) return tostring(v) end

local function watch(name, odf, team, offset, killed, nested)
    local h = BuildObject(odf, team, here + offset)
    SetLabel(h, "lbl_" .. name)
    watched[h] = { name = name, odf = GetOdf(h), team = team, class = GetClassLabel(h), killed = killed, nested = nested }
    return h
end

local function inspect(h)
    return (GetOdf(h)), (GetLabel(h)), (GetTeamNum(h)), (GetClassLabel(h)), (GetPosition(h))
end

function DeleteObject(h)
    local w = watched[h]
    if not w then return end
    local odf, label, team, class, pos = inspect(h)
    local base, nation, sig, pilot = (GetBase(h)), (GetNation(h)), (GetClassSig(h)), (GetPilotClass(h))
    local near = pos and Distance2D(pos, here) or -1
    local velocity, transform, shooter = (GetVelocity(h)), (GetTransform(h)), (GetWhoShotMe(h))
    local alive = IsAlive(h)
    local valid = IsValid(h)
    result(w.name, odf == w.odf and label == "lbl_" .. w.name and team == w.team and class == w.class and near < 400 and
        valid == not w.killed and alive == not w.killed,
        "odf=" .. str(odf) .. " label=" .. str(label) .. " team=" .. str(team) .. " class=" .. str(class) ..
        " near=" .. string.format("%.0f", near) .. " base=" .. str(base) .. " nation=" .. str(nation) .. " sig=" .. str(sig) ..
        " pilot=" .. str(pilot) .. " vel=" .. str(velocity ~= nil) .. " mat=" .. str(transform ~= nil) ..
        " shot=" .. str(shooter) .. " valid=" .. str(valid) .. " alive=" .. str(alive))
    if w.nested then
        local inner = w.nested
        w.nested = nil
        RemoveObject(inner)
        result(w.name .. "_after_nested", (GetOdf(h)) == w.odf, "odf=" .. str((GetOdf(h))))
    end
    w.handle = h
end

local function armory(name, team, offset)
    local pos = here + offset
    SetMaxScrap(team, 100)
    SetScrap(team, 100)
    SetMaxPilot(team, 50)
    SetPilot(team, 50)
    BuildObject("eggeizr1", 0, pos)
    local h = BuildObject("avslf", team, pos)
    armories[#armories + 1] = { name = name, team = team, h = h, target = pos + SetVector(0, 0, 200), state = "deploy" }
end

function AddObject(h)
    if (GetOdf(h)) ~= "apammo" then return end
    for _, a in ipairs(armories) do
        if a.state == "launched" and not a.drop and Distance2D(GetPosition(h), GetPosition(a.h)) < 60 then
            a.drop, a.at = h, GetTime()
            return
        end
    end
end

local tank, barracks, removed
function Start()
    here = GetPosition(GetPlayerHandle())
    Ally(1, 3)
    Ally(3, 1)
    local inner = watch("nested_kill_inner", "avtank", 2, SetVector(80, 0, 40), false)
    tank = watch("kill_tank", "avtank", 2, SetVector(80, 0, 0), true, inner)
    barracks = watch("kill_barracks", "abbarr", 1, SetVector(-80, 0, 0), true)
    removed = watch("remove_tank", "svtank", 2, SetVector(80, 0, 80), false)
    armory("armory_own", 1, SetVector(-150, 0, 60))
    armory("armory_enemy", 2, SetVector(0, 0, 60))
    armory("armory_allied", 3, SetVector(150, 0, 60))
    print("[LUAG] START events")
end

local step = 0
function Update()
    local t = GetTime()
    if done then return end
    if step == 0 and t > 3 then
        step = 1
        Damage(tank, 100000)
        Damage(barracks, 1000000)
        RemoveObject(removed)
    elseif step == 1 and t > 12 then
        step = 2
        for h, w in pairs(watched) do
            if not w.handle then result(w.name, false, "no DeleteObject") end
            result(w.name .. "_later", (GetOdf(h)) == nil and not IsValid(h), "odf=" .. str((GetOdf(h))))
        end
        -- Stock writes past a powerup's AI here.
        local pod = BuildObject("apammo", 1, here + SetVector(0, 0, -60))
        SetIndependence(pod, 0)
        result("independence_powerup", true, "powerup call returned")
        RemoveObject(pod)
    end
    local left = 0
    for _, a in ipairs(armories) do
        if a.state == "deploy" then
            if not IsDeployed(a.h) then
                if t > 10 and not a.told then a.told = true Deploy(a.h) end
            elseif CanBuild(a.h) and not IsBusy(a.h) then
                BuildAt(a.h, "apammo", a.target, 1)
                a.state = "launched"
            end
        elseif a.state == "launched" and a.drop and t > a.at + 25 then
            a.state = "done"
            local miss = IsValid(a.drop) and Distance2D(GetPosition(a.drop), a.target) or -1
            result(a.name, miss >= 0 and miss < 10, string.format("miss=%.0f", miss))
        end
        if a.state ~= "done" then left = left + 1 end
    end
    if (left == 0 and step == 2) or t > 130 then
        done = true
        for _, a in ipairs(armories) do
            if a.state ~= "done" then result(a.name, false, "stuck in " .. a.state) end
        end
        print("[LUAG] DONE")
    end
end
