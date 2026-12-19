-- lcbench constructor-death cleanup qualification overlay (#1594).
--
-- An AI-controlled team (2) constructor is ordered to build a comm tower
-- (BuildAt). Once it is deployed and busy constructing, the fixture destroys
-- it with Damage(). The shim's constructor death cleanup hook
-- (AIUnitRemoveConstructorCleanupHook) then runs its snapshot/trace: with the
-- #1594 bug the AI team record pointer came from indexing the AiTeamTable
-- pointer variable itself, so the trace reason / teamPtr shows it; with the
-- fix the pointer is dereferenced. The runner reads the [AICONSTRUCT] lines.

local AI_TEAM = 2
local RIG_ODF = "avcnst"
local BUILD_ODF = "abcomm"

-- Chunk scope on purpose (see lcbench_roadmap README): strategic AI is
-- configured right after the chunk runs; a later SetAIControl is too late.
SetAIControl(AI_TEAM, true)
SetMaxScrap(AI_TEAM, 1000)
SetScrap(AI_TEAM, 1000)
SetMaxPilot(AI_TEAM, 50)
SetPilot(AI_TEAM, 50)

local elapsed = 0.0
local nextPoll = 0.0
local stage = 0
local player = nil
local rig = nil
local buildPos = nil
local killAt = -1.0
local doneAt = -1.0

local ISSUE_AT = 3.0
local KILL_TIMEOUT = 75.0
local SETTLE_AFTER_KILL = 6.0

local function Place(range, lateral)
    local transform = GetTransform(player)
    local origin = GetPosition(player)
    local frontX = transform.front_x or 0.0
    local frontZ = transform.front_z or 1.0
    local rightX = transform.right_x or 1.0
    local rightZ = transform.right_z or 0.0
    return SetVector(
        origin.x + frontX * range + rightX * lateral,
        origin.y,
        origin.z + frontZ * range + rightZ * lateral)
end

local function Live(h)
    return h ~= nil and IsValid(h)
end

local function Say(label)
    if Live(rig) then
        print(string.format(
            "[CONSTRDEATH] T+%.3f %s rigLive=true dep=%s busy=%s cmd=%s hp=%.3f scrap=%d",
            elapsed, label,
            tostring(IsDeployed(rig)), tostring(IsBusy(rig)),
            tostring(GetCurrentCommand(rig)), GetHealth(rig),
            GetScrap(AI_TEAM)))
    else
        print(string.format("[CONSTRDEATH] T+%.3f %s rigLive=false", elapsed, label))
    end
end

function Start()
    elapsed = 0.0
    stage = 0
    player = GetPlayerHandle()
    rig = BuildObject(RIG_ODF, AI_TEAM, Place(40.0, 0.0))
    buildPos = Place(95.0, 0.0)
    print(string.format("[CONSTRDEATH] START rig=%s buildPos=%s team=%d",
        tostring(rig), tostring(buildPos), AI_TEAM))
    Say("SPAWNED")
end

function Update(dt)
    elapsed = elapsed + (dt or 0.0)

    if stage == 0 and elapsed >= ISSUE_AT then
        if Live(rig) then
            BuildAt(rig, BUILD_ODF, buildPos, 1)
            print(string.format("[CONSTRDEATH] T+%.3f ISSUED BuildAt %s", elapsed, BUILD_ODF))
        else
            print(string.format("[CONSTRDEATH] T+%.3f ISSUE-SKIP rig not live", elapsed))
        end
        Say("ISSUED")
        nextPoll = elapsed + 0.5
        stage = 1
    end

    if stage == 1 and elapsed >= nextPoll then
        Say("POLL")
        nextPoll = elapsed + 0.5
        local constructing = Live(rig) and IsDeployed(rig)
            and (IsBusy(rig) or tostring(GetCurrentCommand(rig)) == "BUILD")
        if constructing or elapsed >= KILL_TIMEOUT then
            print(string.format("[CONSTRDEATH] T+%.3f KILL constructing=%s",
                elapsed, tostring(constructing)))
            if Live(rig) then
                Damage(rig, 100000)
            end
            Say("KILLED")
            killAt = elapsed
            doneAt = elapsed + SETTLE_AFTER_KILL
            stage = 2
        end
    end

    if stage == 2 and elapsed >= doneAt then
        Say("DONE")
        print("[CONSTRDEATH] DONE")
        FailMission(GetTime() + 1.0)
        stage = 3
    end
end

function CreateObject(h) end
function AddObject(h) end
function DeleteObject(h) end
function CreatePlayer(id, name, team) end
function AddPlayer(id, name, team) end
function DeletePlayer(id, name, team) end
