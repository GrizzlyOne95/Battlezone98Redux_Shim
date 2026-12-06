-- lcbench techbuilding (#1102 / PR #1157) live fixture.
-- Deployed as addon/lcbench/lcbench.lua by run_techbuilding_live.ps1.
-- Case is read from rmtcfg.odf [TB] case = "player" | "ai" | "aipowered".
--
--   player     HQ power gate, cafeteria swap, pad pilot trickle (team 1)
--   ai         AI team 2: svfigh (overridden, gated on tbhq) must NOT be built
--              while the HQ is unpowered, must be built once powered; the
--              ungated units (svscav/svcnst/sprepa/svturr) keep coming.
--   aipowered  CONTROL for ai: HQ powered from the start, svfigh must appear.
--   human      player gate via a real Factory key press (driver sends it; needs exu.dll).
--
-- Every verdict line is "[TBLIVE] RESULT <name> PASS|FAIL|FAIL-FIXTURE ...".

local AI_TEAM = 2
local H_TEAM = 1

-- Strategic AI must be switched on at chunk scope (see rmaip.lua).
SetAIControl(AI_TEAM, true)

local elapsed = 0.0
local stage = 0
local stageT = 0.0
local caseName = "player"
local player = nil

local factory, geyser = nil, nil
local hq, plant, cafe, pad, barracks = nil, nil, nil, nil, nil
local nextDeploy = 0.0
local seen = {}
local created = {}      -- objects created after `watchFrom`
local watchFrom = -1.0
local nextLog = 0.0

local function Live(h) return h ~= nil and IsValid(h) end

local function Place(range, lateral)
    local t = GetTransform(player)
    local o = GetPosition(player)
    local fx, fz = t.front_x or 0.0, t.front_z or 1.0
    local rx, rz = t.right_x or 1.0, t.right_z or 0.0
    return SetVector(o.x + fx * range + rx * lateral, o.y,
                     o.z + fz * range + rz * lateral)
end

local function Dist(a, b)
    if not Live(a) or not Live(b) then return -1.0 end
    local pa, pb = GetPosition(a), GetPosition(b)
    local dx, dz = pa.x - pb.x, pa.z - pb.z
    return math.sqrt(dx * dx + dz * dz)
end

local function Say(fmt, ...)
    print(string.format("[TBLIVE] T+%.2f " .. fmt, elapsed, ...))
end

local function Result(name, verdict, detail)
    print(string.format("[TBLIVE] RESULT %s %s %s", name, verdict, detail or ""))
end

local function Supply(team)
    SetMaxScrap(team, 500)
    SetScrap(team, 500)
end

local function ShieldPlayer()
    local p = GetPlayerHandle()
    if p ~= nil and IsValid(p) then
        local mx = GetMaxHealth(p)
        if mx ~= nil and mx > 0 and GetCurHealth(p) < mx then SetCurHealth(p, mx) end
    end
end

local function Go(n)
    stage = n
    stageT = elapsed
    Say("STAGE %d", n)
end

local function EnsureDeployed(h)
    if Live(h) and not IsDeployed(h) and elapsed >= nextDeploy then
        nextDeploy = elapsed + 12.0
        Deploy(h)
        Say("DEPLOY issued")
    end
end

local function OdfOf(h)
    local s = GetOdf(h)
    if s == nil then return "nil" end
    return (string.gsub(s, "%z.*", ""))
end

-- Probe that a fixture ODF loads and report its class label.
local function Probe(odf, pos)
    local h = BuildObject(odf, 0, pos)
    Say("ODFPROBE %s valid=%s class=%s", odf, tostring(Live(h)),
        tostring(Live(h) and GetClassLabel(h)))
    if Live(h) then RemoveObject(h) end
end

-- ---------------------------------------------------------------- player case
local pilotLog = {}
local newBuilt = nil
local function StartPlayer()
    Supply(H_TEAM)
    SetPilot(H_TEAM, 10)
    Probe("tbhq", Place(250, 250))
    Probe("tbcafe", Place(250, 270))
    Probe("tbpad", Place(250, 290))
    Probe("tbgfig", Place(250, 310))
    geyser = BuildObject("eggeizr1", 0, Place(150, 0))
    factory = BuildObject("tbmuf", H_TEAM, GetPosition(geyser))
    Say("FACTORY valid=%s odf=%s geyserDist=%.1f", tostring(Live(factory)),
        Live(factory) and OdfOf(factory) or "-", Dist(factory, geyser))
    Deploy(factory)
    Go(1)
end

local function UpdatePlayer()
    if stage >= 1 and stage <= 1 then
        EnsureDeployed(factory)
        if Live(factory) and IsDeployed(factory) then
            if elapsed - stageT > 0 and stage == 1 then Go(2) end
        elseif elapsed - stageT > 45.0 then
            Result("fixture", "FAIL-FIXTURE", "factory never deployed")
            Go(99)
        end
    elseif stage == 2 then            -- let the deployed factory settle
        if elapsed - stageT >= 6.0 then
            Say("FACTORY deployed=%s scrap=%d pilots=%d", tostring(IsDeployed(factory)),
                GetScrap(H_TEAM), GetPilot(H_TEAM))
            -- P2: HQ with no power plant anywhere
            hq = BuildObject("tbhq", H_TEAM, Place(60, -100))
            Say("P2 HQ spawned unpowered valid=%s class=%s", tostring(Live(hq)),
                tostring(Live(hq) and GetClassLabel(hq)))
            Go(3)
        end
    elseif stage == 3 then
        if elapsed - stageT >= 5.0 then
            Say("P2 HQ unpowered window done (expect no 'team 1 now has 1 active')")
            plant = BuildObject("abspow", H_TEAM, Place(60, -60))
            Say("P2 POWER ADDED valid=%s dist=%.1f", tostring(Live(plant)), Dist(plant, hq))
            Go(4)
        end
    elseif stage == 4 then
        if elapsed - stageT >= 5.0 then
            Say("P2 powered window done (expect 'team 1 now has 1 active')")
            if Live(plant) then RemoveObject(plant) end
            Say("P2 POWER REMOVED")
            Go(5)
        end
    elseif stage == 5 then
        if elapsed - stageT >= 5.0 then
            Say("P2 power-removed window done (expect 'team 1 now has 0 active')")
            -- P5: swap with cafeteria standing
            cafe = BuildObject("tbcafe", H_TEAM, Place(80, 100))
            Say("P5 CAFE spawned valid=%s", tostring(Live(cafe)))
            Go(6)
        end
    elseif stage == 6 then
        if elapsed - stageT >= 4.0 then
            Supply(H_TEAM)
            watchFrom = elapsed
            created = {}
            Say("P5 Build(avfigh) WITH cafe canBuild=%s busy=%s",
                tostring(CanBuild(factory)), tostring(IsBusy(factory)))
            Build(factory, "avfigh")
            Go(7)
        end
    elseif stage == 7 then
        -- wait for a produced vehicle on team 1 (not the probes)
        local got = nil
        for _, h in ipairs(created) do
            if Live(h) and GetTeamNum(h) == H_TEAM and GetClassLabel(h) ~= "building"
               and Dist(h, factory) < 60.0 and not IsOdf(h, "tbhq") and not IsOdf(h, "tbcafe") then
                got = h
            end
        end
        if got ~= nil then
            local odf = OdfOf(got)
            Say("P5 PRODUCED odf=%s class=%s dist=%.1f cmd=%s", odf,
                tostring(GetClassLabel(got)), Dist(got, factory),
                tostring(GetCurrentCommand(got)))
            if odf == "avtank" then
                Result("5a-swap-with-cafe", "PASS", "avfigh order produced avtank")
            else
                Result("5a-swap-with-cafe", "FAIL", "produced " .. odf)
            end
            newBuilt = got
            Go(8)
        elseif elapsed - stageT > 50.0 then
            Result("5a-swap-with-cafe", "FAIL-FIXTURE", "nothing produced in 50s")
            Go(8)
        end
    elseif stage == 8 then
        if elapsed - stageT >= 3.0 then
            if Live(cafe) then RemoveObject(cafe) end
            Say("P5 CAFE REMOVED")
            Go(9)
        end
    elseif stage == 9 then
        if elapsed - stageT >= 4.0 then
            Supply(H_TEAM)
            watchFrom = elapsed
            created = {}
            Say("P5 Build(avfigh) WITHOUT cafe")
            Build(factory, "avfigh")
            Go(10)
        end
    elseif stage == 10 then
        local got = nil
        for _, h in ipairs(created) do
            if Live(h) and GetTeamNum(h) == H_TEAM and Dist(h, factory) < 60.0
               and not IsOdf(h, "tbpad") then got = h end
        end
        if got ~= nil then
            local odf = OdfOf(got)
            Say("P5 PRODUCED odf=%s class=%s dist=%.1f cmd=%s", odf,
                tostring(GetClassLabel(got)), Dist(got, factory),
                tostring(GetCurrentCommand(got)))
            if odf == "avfigh" then
                Result("5b-no-swap-without-cafe", "PASS", "avfigh stayed avfigh")
            else
                Result("5b-no-swap-without-cafe", "FAIL", "produced " .. odf)
            end
            Go(11)
        elseif elapsed - stageT > 50.0 then
            Result("5b-no-swap-without-cafe", "FAIL-FIXTURE", "nothing produced in 50s")
            Go(11)
        end
    elseif stage == 11 then
        -- P6 pilot trickle. Pad first, no barracks.
        SetPilot(H_TEAM, 0)
        pad = BuildObject("tbpad", H_TEAM, Place(80, 160))
        Say("P6 PAD spawned valid=%s pilots=%d max=%d", tostring(Live(pad)),
            GetPilot(H_TEAM), GetMaxPilot(H_TEAM))
        nextLog = elapsed + 1.0
        Go(12)
    elseif stage == 12 then
        if elapsed >= nextLog then
            nextLog = elapsed + 1.0
            Say("P6 NOBARRACKS pilots=%d max=%d", GetPilot(H_TEAM), GetMaxPilot(H_TEAM))
        end
        if elapsed - stageT >= 9.0 then
            local p = GetPilot(H_TEAM)
            if p == 0 then
                Result("6a-no-rise-without-barracks", "PASS", "pilots stayed 0 for 9s")
            else
                Result("6a-no-rise-without-barracks", "FAIL", "pilots=" .. p)
            end
            barracks = BuildObject("abbarr", H_TEAM, Place(80, 200))
            SetPilot(H_TEAM, 0)
            Say("P6 BARRACKS spawned valid=%s pilots=%d max=%d", tostring(Live(barracks)),
                GetPilot(H_TEAM), GetMaxPilot(H_TEAM))
            nextLog = elapsed + 0.5
            pilotLog = {}
            Go(13)
        end
    elseif stage == 13 then
        if elapsed >= nextLog then
            nextLog = elapsed + 0.5
            local p = GetPilot(H_TEAM)
            Say("P6 BARRACKS pilots=%d max=%d", p, GetMaxPilot(H_TEAM))
            pilotLog[#pilotLog + 1] = { elapsed - stageT, p }
        end
        if elapsed - stageT >= 22.0 then
            local p = GetPilot(H_TEAM)
            local mx = GetMaxPilot(H_TEAM)
            if p >= 2 and p <= mx then
                Result("6b-rise-with-barracks", "PASS", string.format("pilots=%d max=%d", p, mx))
            else
                Result("6b-rise-with-barracks", "FAIL", string.format("pilots=%d max=%d", p, mx))
            end
            Go(99)
        end
    elseif stage == 99 then
        Say("COMPLETE")
        FailMission(GetTime() + 1.0)
        stage = 100
    end
end

-- -------------------------------------------------------------------- ai case
local census = {}
local TRACK = { "svfigh", "svturr", "svscav", "svcnst", "sprepa" }
local function Census()
    local c = { other = 0 }
    for _, o in ipairs(TRACK) do c[o] = 0 end
    for _, h in ipairs(created) do
        if Live(h) and GetTeamNum(h) == AI_TEAM then
            local m = false
            for _, o in ipairs(TRACK) do
                if IsOdf(h, o) then c[o] = c[o] + 1; m = true; break end
            end
            if not m and GetClassLabel(h) ~= "building" and GetClassLabel(h) ~= "geyser" then
                c.other = c.other + 1
            end
        end
    end
    return c
end

local function CensusText(c)
    return string.format("svfigh=%d svturr=%d svscav=%d svcnst=%d sprepa=%d other=%d",
        c.svfigh, c.svturr, c.svscav, c.svcnst, c.sprepa, c.other)
end

local aiPowerAt = 75.0
local aiEnd = 160.0
local aiSavedA = nil
local aiDeployedAt = nil
local aiT0 = nil
local function StartAI()
    Supply(AI_TEAM)
    SetMaxPilot(AI_TEAM, 50)
    SetPilot(AI_TEAM, 50)
    Probe("tbhq", Place(250, 250))
    geyser = BuildObject("eggeizr1", 0, Place(180, 60))
    factory = BuildObject("svrecy", AI_TEAM, GetPosition(geyser))
    Say("AIREC valid=%s odf=%s geyserDist=%.1f", tostring(Live(factory)),
        Live(factory) and OdfOf(factory) or "-", Dist(factory, geyser))
    Deploy(factory)
    -- HQ, far from any power plant
    hq = BuildObject("tbhq", AI_TEAM, Place(250, -300))
    Say("AI HQ valid=%s class=%s", tostring(Live(hq)), tostring(Live(hq) and GetClassLabel(hq)))
    if caseName == "aipowered" then
        plant = BuildObject("abspow", AI_TEAM, Place(250, -270))
        Say("AI POWER ADDED at start (control) valid=%s dist=%.1f", tostring(Live(plant)), Dist(plant, hq))
        aiPowerAt = 1e9
    end
    watchFrom = 0.0
    nextLog = 5.0
    Go(1)
end

local function UpdateAI()
    ShieldPlayer()
    if elapsed >= 1.0 then
        EnsureDeployed(factory)
        if math.floor(elapsed) % 2 == 0 then
            Supply(AI_TEAM); SetMaxPilot(AI_TEAM, 50); SetPilot(AI_TEAM, 50)
        end
    end
    -- Producer gate: the AIP is installed only 4 s after the recycler deployed.
    if aiT0 == nil then
        if Live(factory) and IsDeployed(factory) then
            aiDeployedAt = aiDeployedAt or elapsed
            if elapsed - aiDeployedAt >= 4.0 then
                SetAIP("tbss2.aip", AI_TEAM)
                aiT0 = elapsed
                Say("AIP installed tbss2.aip aiControl=%s", tostring(GetAIControl(AI_TEAM)))
            end
        elseif elapsed > 60.0 then
            Result("3-ai-gate", "FAIL-FIXTURE", "AI recycler never deployed")
            Go(99)
        end
        return
    end
    if stage == 1 then
        if elapsed >= nextLog then
            nextLog = elapsed + 5.0
            Say("AI census %s recyDeployed=%s powered=%s", CensusText(Census()),
                tostring(Live(factory) and IsDeployed(factory)), tostring(Live(plant)))
        end
        if caseName == "ai" and elapsed - aiT0 >= aiPowerAt then
            local c = Census()
            aiSavedA = c
            Say("AI PHASE-A END (HQ unpowered) %s", CensusText(c))
            if not (Live(factory) and IsDeployed(factory)) then
                Result("3-ai-gate", "FAIL-FIXTURE", "AI recycler not deployed by phase A end")
            elseif c.svfigh == 0 and (c.svturr + c.svscav + c.svcnst + c.sprepa) > 0 then
                Result("3a-ai-blocked-without-power", "PASS", CensusText(c))
            elseif c.svfigh > 0 then
                Result("3a-ai-blocked-without-power", "FAIL", "svfigh built while unpowered: " .. CensusText(c))
            else
                Result("3a-ai-blocked-without-power", "FAIL-FIXTURE", "AI built nothing at all: " .. CensusText(c))
            end
            plant = BuildObject("abspow", AI_TEAM, Place(250, -270))
            Say("AI POWER ADDED valid=%s dist=%.1f", tostring(Live(plant)), Dist(plant, hq))
            Go(2)
        elseif elapsed - aiT0 >= aiEnd then
            Go(2)
        end
    elseif stage == 2 then
        if elapsed >= nextLog then
            nextLog = elapsed + 5.0
            Say("AI census %s", CensusText(Census()))
        end
        if elapsed - aiT0 >= aiEnd then
            local c = Census()
            Say("AI END %s", CensusText(c))
            if caseName == "aipowered" then
                Result("3-control-powered", c.svfigh > 0 and "PASS" or "FAIL-FIXTURE", CensusText(c))
            else
                Result("3b-ai-builds-after-power", c.svfigh > 0 and "PASS" or "FAIL", CensusText(c))
                local noStall = aiSavedA ~= nil and (c.svturr + c.svscav + c.svcnst + c.sprepa) > 0
                Result("3c-no-stall", noStall and "PASS" or "FAIL", CensusText(c))
            end
            Go(99)
        end
    elseif stage == 99 then
        Say("COMPLETE")
        FailMission(GetTime() + 1.0)
        stage = 100
    end
end

-- ----------------------------------------------------------------- human case
-- Player-team gate through the real UI path: the driver presses the Factory's
-- slot-3 key (tbgfig, gated on tbhq) whenever a "KEYREQ <n>" line appears.
--   4a  no HQ: key press is refused (no scrap spent, factory idle, no tbgfig)
--   4b  CONTROL, powered HQ: the same key press starts tbgfig. Without 4b, 4a
--       proves nothing (the key may never have reached the game).
-- The driver copies exu.dll into addon\lcbench; the game's cwd is the game root.
package.cpath = package.cpath .. ";.\\addon\\lcbench\\?.dll"
local okExu, exu = pcall(require, "exu")
if not okExu then print("[TBLIVE] EXU require failed: " .. tostring(exu)) end
local scrap0, keyArm = 0, 0
local function HumanBuilt()
    for _, h in ipairs(created) do
        if Live(h) and IsOdf(h, "tbgfig") then return true end
    end
    return false
end
local function RequestKey(n)
    exu.SelectOne(factory)
    scrap0 = GetScrap(H_TEAM)
    watchFrom = elapsed
    created = {}
    keyArm = n
    Say("KEYREQ %d scrap=%d busy=%s", n, scrap0, tostring(IsBusy(factory)))
end

local function StartHuman()
    Supply(H_TEAM)
    SetPilot(H_TEAM, 10)
    Say("EXU loaded=%s", tostring(okExu and exu ~= nil and exu.SelectOne ~= nil))
    geyser = BuildObject("eggeizr1", 0, Place(150, 0))
    factory = BuildObject("tbmuf", H_TEAM, GetPosition(geyser))
    Say("FACTORY valid=%s geyserDist=%.1f", tostring(Live(factory)), Dist(factory, geyser))
    Deploy(factory)
    Go(1)
end

local function UpdateHuman()
    if stage == 1 then
        EnsureDeployed(factory)
        if Live(factory) and IsDeployed(factory) then
            Go(2)
        elseif elapsed - stageT > 45.0 then
            Result("fixture", "FAIL-FIXTURE", "factory never deployed")
            Go(99)
        end
    elseif stage == 2 then
        if elapsed - stageT >= 6.0 then
            if not (okExu and exu ~= nil and exu.SelectOne ~= nil) then
                Result("fixture", "FAIL-FIXTURE", "exu.SelectOne unavailable")
                Go(99)
            else
                Supply(H_TEAM)
                RequestKey(1)
                Go(3)
            end
        end
    elseif stage == 3 then            -- 4a: no HQ, key must be refused
        if elapsed - stageT >= 8.0 then
            local spent = scrap0 - GetScrap(H_TEAM)
            local refused = spent == 0 and not IsBusy(factory) and not HumanBuilt()
            Say("4a after key: spent=%d busy=%s built=%s", spent, tostring(IsBusy(factory)), tostring(HumanBuilt()))
            Result("4a-refused-without-hq", refused and "PASS" or "FAIL",
                string.format("spent=%d busy=%s", spent, tostring(IsBusy(factory))))
            hq = BuildObject("tbhq", H_TEAM, Place(60, -100))
            plant = BuildObject("abspow", H_TEAM, Place(60, -60))
            Say("HQ+POWER spawned hq=%s plant=%s dist=%.1f", tostring(Live(hq)), tostring(Live(plant)), Dist(hq, plant))
            Go(4)
        end
    elseif stage == 4 then
        if elapsed - stageT >= 3.0 then
            Supply(H_TEAM)
            RequestKey(2)
            Go(5)
        end
    elseif stage == 5 then            -- 4b: powered HQ, same key must start it
        -- Scrap spent or a tbgfig built; "busy" alone can be left over from 4a.
        local spent = scrap0 - GetScrap(H_TEAM)
        if spent > 0 or HumanBuilt() then
            Result("4b-control-accepted-with-hq", "PASS",
                string.format("spent=%d busy=%s built=%s", spent, tostring(IsBusy(factory)), tostring(HumanBuilt())))
            Go(99)
        elseif elapsed - stageT >= 10.0 then
            Result("4b-control-accepted-with-hq", "FAIL-FIXTURE",
                "key press never started a build: 4a is not evidence")
            Go(99)
        end
    elseif stage == 99 then
        Say("COMPLETE")
        FailMission(GetTime() + 1.0)
        stage = 100
    end
end

-- -------------------------------------------------------------- armory case
-- Armory menu gate (apwrck overridden: requireName1 = "tbgrp").
-- No [TB] path: focus-free select probe (no key presses at all).
-- With [TB] path = "a,b" (needs the driver's -AllowFocusedInput, which takes
-- the user's foreground): 5a no HQ, path pressed -> refused; 5b CONTROL,
-- powered HQ, same path -> apwrck build starts (scrap spent).
local armory = nil
local armPath = ""
local function ArmoryKeyReq(n, keys)
    exu.SelectOne(armory)
    scrap0 = GetScrap(H_TEAM)
    watchFrom = elapsed
    created = {}
    Say("KEYREQ %d keys=%s scrap=%d busy=%s opt=%s", n, keys, scrap0,
        tostring(IsBusy(armory)), tostring(exu.GetSelectedBuildOption and exu.GetSelectedBuildOption(armory)))
end
local function ArmoryBuilt()
    for _, h in ipairs(created) do
        if Live(h) and IsOdf(h, "apwrck") then return true end
    end
    return false
end

local function StartArmory()
    Supply(H_TEAM)
    SetPilot(H_TEAM, 10)
    Say("EXU loaded=%s", tostring(okExu and exu ~= nil and exu.SelectOne ~= nil))
    -- A producer: like the Factory it needs its own geyser and a deploy.
    geyser = BuildObject("eggeizr1", 0, Place(150, 0))
    armory = BuildObject("avslf", H_TEAM, GetPosition(geyser))
    Say("ARMORY valid=%s class=%s geyserDist=%.1f", tostring(Live(armory)),
        tostring(Live(armory) and GetClassLabel(armory)), Dist(armory, geyser))
    Deploy(armory)
    Go(1)
end

local function UpdateArmory()
    ShieldPlayer()
    if stage == 1 then
        EnsureDeployed(armory)
        if not (okExu and exu ~= nil and exu.SelectOne ~= nil) or not Live(armory) then
            Result("fixture", "FAIL-FIXTURE", "exu.SelectOne or armory unavailable")
            Go(99)
        elseif IsDeployed(armory) then
            Go(2)
        elseif elapsed - stageT > 45.0 then
            Result("fixture", "FAIL-FIXTURE", "armory never deployed")
            Go(99)
        end
    elseif stage == 2 then            -- PRODUCER GATE: settle after deploy
        if elapsed - stageT >= 6.0 then
            Go(armPath == "" and 10 or 20)
        end
    -- focus-free: select the armory only (no keys); openshim.log shows whether
    -- its main-page menu holds apwrck and greys it. Then power the HQ and
    -- reselect: the same slot must log "available".
    elseif stage == 10 then
        exu.SelectOne(armory)
        Say("SELECTED armory (no HQ)")
        Go(11)
    elseif stage == 11 then
        if elapsed - stageT >= 5.0 then
            hq = BuildObject("tbhq", H_TEAM, Place(60, -100))
            plant = BuildObject("abspow", H_TEAM, Place(60, -60))
            Say("HQ+POWER spawned hq=%s plant=%s dist=%.1f", tostring(Live(hq)), tostring(Live(plant)), Dist(hq, plant))
            Go(12)
        end
    elseif stage == 12 then
        if elapsed - stageT >= 3.0 then
            exu.SelectOne(armory)
            Say("SELECTED armory (powered HQ)")
            Go(13)
        end
    elseif stage == 13 then
        if elapsed - stageT >= 5.0 then
            Result("select-probe", "DONE", "verdict from openshim.log menu slot lines")
            Go(99)
        end
    -- gate test
    elseif stage == 20 then
        Supply(H_TEAM)
        ArmoryKeyReq(1, armPath)
        Go(21)
    elseif stage == 21 then            -- 5a: no HQ, path must be refused (evidence only if 5b PASSes)
        if elapsed - stageT >= 8.0 then
            local spent = scrap0 - GetScrap(H_TEAM)
            local refused = spent == 0 and not ArmoryBuilt()
            Say("5a after keys: spent=%d busy=%s built=%s", spent, tostring(IsBusy(armory)), tostring(ArmoryBuilt()))
            Result("5a-armory-refused-without-hq", refused and "PASS" or "FAIL",
                string.format("spent=%d busy=%s", spent, tostring(IsBusy(armory))))
            hq = BuildObject("tbhq", H_TEAM, Place(60, -100))
            plant = BuildObject("abspow", H_TEAM, Place(60, -60))
            Say("HQ+POWER spawned hq=%s plant=%s dist=%.1f", tostring(Live(hq)), tostring(Live(plant)), Dist(hq, plant))
            Go(22)
        end
    elseif stage == 22 then
        if elapsed - stageT >= 3.0 then
            Supply(H_TEAM)
            ArmoryKeyReq(2, armPath)
            Go(23)
        end
    elseif stage == 23 then            -- 5b: powered HQ, same path must start it
        local spent = scrap0 - GetScrap(H_TEAM)
        if spent > 0 or ArmoryBuilt() then
            Result("5b-armory-control-accepted-with-hq", "PASS",
                string.format("spent=%d busy=%s built=%s", spent, tostring(IsBusy(armory)), tostring(ArmoryBuilt())))
            Go(99)
        elseif elapsed - stageT >= 12.0 then
            Result("5b-armory-control-accepted-with-hq", "FAIL-FIXTURE",
                "key path never started a build: 5a is not evidence")
            Go(99)
        end
    elseif stage == 99 then
        Say("COMPLETE")
        FailMission(GetTime() + 1.0)
        stage = 100
    end
end

-- ------------------------------------------------------------------- engine
function Start()
    elapsed = 0.0
    stage = 0
    created = {}
    seen = {}
    local cfg = OpenODF("rmtcfg")
    caseName = GetODFString(cfg, "TB", "case", "player")
    player = GetPlayerHandle()
    print(string.format("[TBLIVE] START case=%s player=%s", caseName, tostring(player)))
    armPath = GetODFString(cfg, "TB", "path", "")
    if caseName == "player" then StartPlayer()
    elseif caseName == "human" then StartHuman()
    elseif caseName == "armory" then StartArmory()
    else StartAI() end
end

function Update(dt)
    elapsed = elapsed + (dt or 0.0)
    if caseName == "player" then UpdatePlayer()
    elseif caseName == "human" then UpdateHuman()
    elseif caseName == "armory" then UpdateArmory()
    else UpdateAI() end
end

local function Observe(h)
    if h == nil or not IsValid(h) or seen[h] then return end
    seen[h] = true
    if watchFrom >= 0.0 then
        created[#created + 1] = h
    end
end
function CreateObject(h) Observe(h) end
function AddObject(h) Observe(h) end
function DeleteObject(h) end
function CreatePlayer(id, name, team) end
function AddPlayer(id, name, team) end
function DeletePlayer(id, name, team) end
