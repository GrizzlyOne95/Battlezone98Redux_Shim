-- lcbench constructor-death cleanup, AI-plan variant (#1594).
--
-- The first fixture (constrdeath.lua) orders a constructor with BuildAt,
-- which never sets the AI build-assignment fields, so the capture stops at
-- construct_type_zero in both arms. This variant lets the strategic AI run
-- a shipped AIP base (ccak.aip = ccatank): the AI produces its own
-- constructor (svcnst) and assigns it building work. The first AI
-- constructor found deployed and busy is destroyed with Damage(); the
-- runner reads the [AICONSTRUCT] trace for the applied cleanup.

local AI_TEAM = 2
local PRODUCER_ODF = "svrecy"
local RIG_ODF = "svcnst"
local AIP_FILE = "ccak.aip"

-- Chunk scope: strategic AI is configured right after the chunk runs.
SetAIControl(AI_TEAM, true)

local elapsed = 0.0
local nextPoll = 0.0
local nextSupply = 0.0
local nextDeployAttempt = 0.0
local stage = 0
local player = nil
local playerHandle = nil
local recycler = nil
local tracked = {}
local seen = {}
local doneAt = -1.0

local HARD_CAP = 420.0
local SETTLE_AFTER_KILL = 6.0

local function Place(range, lateral)
    local transform = GetTransform(player)
    local origin = GetPosition(player)
    local frontX = transform.front_x or 0.0
    local frontZ = transform.front_z or 1.0
    local rightX = transform.right_x or 1.0
    local rightZ = transform.right_z or 0.0
    local base = SetVector(
        origin.x + frontX * range + rightX * lateral,
        origin.y,
        origin.z + frontZ * range + rightZ * lateral)
    return GetPositionNear(base, 4.0, 10.0)
end

local function Live(h)
    return h ~= nil and IsValid(h)
end

local function Supply()
    SetMaxScrap(AI_TEAM, 400)
    SetScrap(AI_TEAM, 400)
    SetMaxPilot(AI_TEAM, 50)
    SetPilot(AI_TEAM, 50)
end

-- Keep the (undriven) player alive so a long AI base-build is not ended by
-- the AI killing the player craft first (pattern from lcbench_roadmap).
local function ShieldPlayer()
    local p = GetPlayerHandle()
    if p == nil or not IsValid(p) then return end
    if p ~= playerHandle then
        playerHandle = p
        print(string.format("[CONSTRDEATHAI] PLAYER handle=%s odf=%s",
            tostring(p), tostring(GetOdf(p))))
    end
    local maxHp = GetMaxHealth(p)
    if maxHp ~= nil and maxHp > 0 and GetCurHealth(p) < maxHp then
        SetCurHealth(p, maxHp)
    end
end

local function EnsureDeployed()
    if elapsed < nextDeployAttempt then return end
    nextDeployAttempt = elapsed + 15.0
    if Live(recycler) and not IsDeployed(recycler) then
        Deploy(recycler)
        print(string.format("[CONSTRDEATHAI] DEPLOY issued T+%.3f", elapsed))
    end
end

local function NoteHandle(h)
    if h == nil or not IsValid(h) then return end
    if seen[h] then return end
    seen[h] = true
    if GetTeamNum(h) == AI_TEAM and IsOdf(h, RIG_ODF) then
        tracked[#tracked + 1] = h
        print(string.format("[CONSTRDEATHAI] T+%.3f TRACK rig=%s", elapsed, tostring(h)))
    end
end

function Start()
    elapsed = 0.0
    stage = 0
    tracked = {}
    seen = {}
    player = GetPlayerHandle()

    -- Producers only deploy on geysers and this map ships none.
    local site = BuildObject("eggeizr1", 0, Place(180.0, -60.0))
    recycler = BuildObject(PRODUCER_ODF, AI_TEAM, GetPosition(site))
    print(string.format("[CONSTRDEATHAI] START recycler=%s odf=%s valid=%s geyserDist=%.2f",
        tostring(recycler), PRODUCER_ODF, tostring(Live(recycler)),
        (Live(recycler) and Live(site)) and GetDistance(recycler, site) or -1.0))

    Supply()
    EnsureDeployed()
    SetAIP(AIP_FILE, AI_TEAM)
    print(string.format("[CONSTRDEATHAI] AIP installed file=%s aiControl=%s",
        AIP_FILE, tostring(GetAIControl(AI_TEAM))))
end

function Update(dt)
    elapsed = elapsed + (dt or 0.0)
    ShieldPlayer()

    if elapsed >= nextSupply then
        nextSupply = elapsed + 2.0
        Supply()
    end
    if elapsed >= 1.0 then
        EnsureDeployed()
    end

    if stage == 0 and elapsed >= nextPoll then
        nextPoll = elapsed + 0.5
        local i
        for i = 1, #tracked do
            local h = tracked[i]
            if Live(h) and IsDeployed(h) and IsBusy(h) then
                print(string.format(
                    "[CONSTRDEATHAI] T+%.3f KILL rig=%s cmd=%s hp=%.3f",
                    elapsed, tostring(h), tostring(GetCurrentCommand(h)), GetHealth(h)))
                Damage(h, 100000)
                doneAt = elapsed + SETTLE_AFTER_KILL
                stage = 1
                break
            end
        end
        if stage == 0 and elapsed >= HARD_CAP then
            print(string.format("[CONSTRDEATHAI] T+%.3f TIMEOUT no deployed busy rig (tracked=%d)",
                elapsed, #tracked))
            print("[CONSTRDEATHAI] DONE-TIMEOUT")
            FailMission(GetTime() + 1.0)
            stage = 2
        end
    end

    if stage == 1 and elapsed >= doneAt then
        print("[CONSTRDEATHAI] DONE")
        FailMission(GetTime() + 1.0)
        stage = 2
    end
end

function CreateObject(h) NoteHandle(h) end
function AddObject(h) NoteHandle(h) end
function DeleteObject(h) end
function CreatePlayer(id, name, team) end
function AddPlayer(id, name, team) end
function DeletePlayer(id, name, team) end
