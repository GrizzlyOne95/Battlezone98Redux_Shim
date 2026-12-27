-- Private multiplayer bug pack: reproductions of stock multiplayer defects.
-- The mission stays stock on purpose: it never replicates a mission result or
-- reacts to the host leaving, so the scenarios see what the engine alone does.
-- CRCoop supplies only the roster and readiness the harness waits on. The
-- entry points below are called through CRFlowProbe by the
-- coopflow\scenarios\mpbugs-*.ps1 scenarios.
local RequireFix = require("RequireFix")
RequireFix.Initialize({"campaignReimagined", "3686673790"})
local exu = require("exu")
if IsNetGame() then
    assert(exu.DisableStartingRecycler and exu.GetMyNetID, "EXU network APIs required")
    exu.DisableStartingRecycler()
end
local CRCoop = require("CRCoop")
-- LockAllies case (coopflow\scenarios\mpbugs-lock-allies.ps1): Start() locks
-- the ally prompt the way a stock forced co-op mission does, once. CRCoop
-- re-locks every 5 s through the global, which would hide the stock reset, so
-- the global is taken away and BugLockAllies calls the native one later on.
local nativeLockAllies = LockAllies
LockAllies = nil
-- Results go through this table so CRFlowProbe records each call as an op.
local native = {SucceedMission = SucceedMission, FailMission = FailMission}
local M
local units = {}
-- Explosive objects this peer has seen, one record per handle lifetime:
-- Daywreckers (apwrck) and deployed Splinters (splintb2).
-- A magnet mine thrown by the test weapon gsplmag takes the same deploy path
-- as a Splinter (#1539), so it is measured as one.
local EXPLOSIVES = {apwrck = "daywrecker", splintb2 = "splinter", magpull = "splinter",
    splpopb = "splinter"}
local tracked, lifetimes = {}, {}
-- The Armory deploys on its geyser, then BuildAt-launches its Daywreckers one
-- after another; the Splinter shooter fires until its ammunition drops.
local pendingLaunch, pendingFire
-- The Splinter test's target tank, so BugSite can report its health on its owner.
local splinterTarget
local pendingShoot
local WITNESS_TEAM = 7

-- Humans are observers; the two AI teams fight each other only.
local function alliances()
    CRCoop.ApplyCoopAlliances()
    for human = 1, 4 do
        for ai = 5, 6 do Ally(human, ai); Ally(ai, human) end
    end
    UnAlly(5, 6); UnAlly(6, 5)
end

local function round(v, places)
    local m = 10 ^ (places or 1)
    return math.floor(v * m + 0.5) / m
end

local function explosiveKind(h)
    local odf = string.lower(GetOdf(h) or ""):gsub("%.odf$", "")
    return EXPLOSIVES[odf]
end

-- A handle that leaves AllObjects closes its record; a new handle opens one,
-- so a consumed explosive rebuilt from network state shows as a second record.
-- After BugMitsHealth(), each peer raises a thrown mine to 1500 health for its
-- first 2 s, and the thrower's peer calls SetLocal on it every 0.5 s, as BZP's
-- script does for its MITS Mine (#1864). SetLocal gives every other peer a second,
-- networked copy; BZP's CreateObject kills any other mine within 75 m of a new one,
-- so that copy kills the peer's own.
local mitsHealth, mitsLocalAt = false, 0
function BugMitsHealth() mitsHealth = true; return {on = true} end

local function trackExplosives()
    local now, seen = GetTime(), {}
    local claim = mitsHealth and now >= mitsLocalAt
    if claim then mitsLocalAt = now + 0.5 end
    for h in AllObjects() do
        local kind = explosiveKind(h)
        if kind then
            seen[h] = true
            local p = GetPosition(h)
            local r = tracked[h]
            if not r then
                r = {kind = kind, first = now, mine = IsLocal(h), remote = IsRemote(h),
                     x = round(p.x), y = round(p.y), z = round(p.z)}
                tracked[h] = r
                lifetimes[#lifetimes + 1] = r
                if mitsHealth and kind == "splinter" then
                    for other, o in pairs(tracked) do
                        if other ~= h and o.kind == kind and IsAlive(other) and GetDistance(other, h) < 75 then
                            Damage(other, 999999); o.killedByNew = now
                        end
                    end
                end
                if kind == "daywrecker" and pendingLaunch then pendingLaunch.seen = pendingLaunch.seen + 1 end
            end
            r.last, r.lastX, r.lastY, r.lastZ = now, round(p.x), round(p.y), round(p.z)
            if mitsHealth and kind == "splinter" then
                r.firstHealth = r.firstHealth or round(GetCurHealth(h))
                if now - r.first < 2 and GetMaxHealth(h) < 1500 then
                    SetMaxHealth(h, 1500); SetCurHealth(h, 1500); r.raised = now
                end
                r.lastHealth = round(GetCurHealth(h))
                r.team = GetTeamNum(h)
                if claim and r.team == GetTeamNum(GetPlayerHandle()) then
                    SetLocal(h); r.claims = (r.claims or 0) + 1; r.claimed = r.claimed or now
                end
            end
        end
    end
    for h, r in pairs(tracked) do
        if not seen[h] then r.gone = now; tracked[h] = nil end
    end
end

local function serviceLaunches()
    local l = pendingLaunch
    if l then
        if not IsAlive(l.armory) then
            M.launch.lost = GetTime(); pendingLaunch = nil
        elseif l.seen > l.acked then
            -- A Daywrecker appeared: note it, and order the next one at once.
            l.acked = l.seen
            M.launch.seenTimes[#M.launch.seenTimes + 1] = GetTime()
            M.launch.seenAt = M.launch.seenAt or GetTime()
            if l.seen >= l.count then pendingLaunch = nil else l.orders, l.nextOrder = 0, 0 end
        elseif l.deployed ~= IsDeployed(l.armory) then
            l.deployed = IsDeployed(l.armory)
            M.launch.deployFlips[#M.launch.deployFlips + 1] = {t = GetTime(), deployed = l.deployed}
        elseif not l.deployed and not l.kicked and GetTime() > l.deployDeadline then
            -- Deploy toggles, so it is a fallback only: on a geyser the Armory deploys itself.
            Deploy(l.armory); l.kicked = true; M.launch.kicked = GetTime()
        elseif l.deployed and GetTime() >= l.nextOrder and not IsBusy(l.armory) then
            -- CR aiCore's order: once the deployed Armory CanBuild (timeDeploy, and a
            -- Daywrecker's 20 scrap), BuildAt a target handle at priority 1.
            -- Reissue while idle and this Daywrecker has not appeared.
            local ready = CanBuild(l.armory)
            if ready then
                if l.orders < 3 then
                    M.launch.orderLog[#M.launch.orderLog + 1] = {t = GetTime(), deployed = IsDeployed(l.armory),
                        canBuild = ready, scrap = GetScrap(GetTeamNum(l.armory)), cmd = GetCurrentCommand(l.armory)}
                    BuildAt(l.armory, "apwrck", l.where, 1)
                    l.orders = l.orders + 1
                    M.launch.orders = l.orders
                    M.launch.buildAt = M.launch.buildAt or GetTime()
                    l.nextOrder = GetTime() + 15
                else
                    M.launch.gaveUp = GetTime(); pendingLaunch = nil
                end
            end
        end
    end
    if pendingFire then
        local f = pendingFire
        if not IsAlive(f.shooter) or GetTime() > f.deadline then
            M.fire.timedOut = true; pendingFire = nil
        elseif GetCurAmmo(f.shooter) < f.ammo then
            M.fire.firedAt = GetTime(); pendingFire = nil
            -- A mine must land on open ground, not on the tank it was aimed at.
            if mitsHealth and IsAlive(f.target) then RemoveObject(f.target) end
        elseif IsAlive(f.target) then
            FireAt(f.shooter, f.target)
        end
    end
    if pendingShoot then
        local s = pendingShoot
        if not s.target then
            for h in AllObjects() do
                if explosiveKind(h) == "splinter" and IsAlive(h) then
                    s.target = h
                    M.shoot.target, M.shoot.seen, M.shoot.health = tostring(h), GetTime(), round(GetCurHealth(h))
                    break
                end
            end
        end
        if s.target and not IsAlive(s.target) then
            -- lastHealth below full means the gunner's hits ended it, not its timer.
            M.shoot.gone = GetTime(); pendingShoot = nil
        elseif GetTime() > s.deadline or not IsAlive(s.gunner) then
            M.shoot.timedOut = GetTime(); pendingShoot = nil
        elseif s.target then
            M.shoot.lastHealth = round(GetCurHealth(s.target))
            FireAt(s.gunner, s.target)
        end
    end
end

-- TurretAim case (coopflow\scenarios\mpbugs-turret-aim.ps1): this peer's
-- deployed turret, and the raised, circling target this peer owns for the
-- other peer's turret. Damage is counted where the target is owned.
local aimTurret, aimTarget
local function serviceTurretAim()
    local a = aimTarget
    if not a or not IsAlive(a.handle) then return end
    local t = GetTime()
    if a.moving then a.angle = a.angle + a.rate * math.min(t - a.last, 0.1) end
    a.last = t
    local x, z = a.x + a.distance * math.cos(a.angle), a.z + a.distance * math.sin(a.angle)
    local ground = GetTerrainHeightAndNormal(SetVector(x, 0, z))
    SetPosition(a.handle, SetVector(x, ground + a.height, z))
    SetVelocity(a.handle, SetVector(0, 0, 0))
    local health = GetCurHealth(a.handle)
    if health < a.full then
        a.damage, a.hits = a.damage + (a.full - health), a.hits + 1
        AddHealth(a.handle, a.full - health)
    end
end

function BugPlaceAimTurret(x, z, weapon)
    local h = exu.BuildSyncObject("avturr", GetTeamNum(GetPlayerHandle()), SetVector(x, 0, z))
    assert(h and IsAlive(h), "turret failed to spawn")
    for slot = 0, 3 do GiveWeapon(h, weapon, slot) end
    SetIndependence(h, 1)
    Deploy(h)
    aimTurret = h
    return tostring(h)
end

function BugPlaceAimTarget(x, z, distance, height, rate)
    local h = exu.BuildSyncObject("avtank", WITNESS_TEAM, SetVector(x + distance, 0, z))
    assert(h and IsAlive(h), "target failed to spawn")
    SetIndependence(h, 0)
    aimTarget = {handle = h, x = x, z = z, distance = distance, height = height, rate = rate, angle = 0,
                 last = GetTime(), full = GetCurHealth(h), damage = 0, hits = 0, moving = false}
    return tostring(h)
end

function BugMoveAimTarget(on)
    aimTarget.moving, aimTarget.damage, aimTarget.hits = on, 0, 0
    return true
end

-- The nearest WITNESS_TEAM craft to this peer's turret is the one the other peer built for it.
function BugAimAtTarget()
    local best, near
    for h in AllObjects() do
        if GetTeamNum(h) == WITNESS_TEAM and IsCraft(h) and IsAlive(h) then
            local d = GetDistance(h, aimTurret)
            if not near or d < near then best, near = h, d end
        end
    end
    assert(best, "no target near the turret")
    Attack(aimTurret, best)
    return {distance = round(near), deployed = IsDeployed(aimTurret)}
end

function BugAimState()
    local s = {time = GetTime()}
    if aimTurret then
        AddAmmo(aimTurret, 100000)
        s.turret = {alive = IsAlive(aimTurret), deployed = IsDeployed(aimTurret), ammo = GetCurAmmo(aimTurret)}
    end
    if aimTarget then
        s.target = {alive = IsAlive(aimTarget.handle), damage = round(aimTarget.damage), hits = aimTarget.hits}
    end
    return s
end

function BugToggleAimTurret()
    Deploy(aimTurret)
    return IsDeployed(aimTurret)
end

function BugStopAimTurret()
    Stop(aimTurret)
    return true
end

-- Puts this peer's player in front of (x, z), facing it, for the screenshots.
function BugWatchPoint(x, z, distance)
    local best, bestX, bestZ = nil, x, z - distance
    for i = 0, 15 do
        -- The highest ground round the turret, so its base is in view.
        local px, pz = x + distance * math.cos(i * math.pi / 8), z + distance * math.sin(i * math.pi / 8)
        local ground = GetTerrainHeightAndNormal(SetVector(px, 0, pz))
        if not best or ground > best then best, bestX, bestZ = ground, px, pz end
    end
    SetTransform(GetPlayerHandle(), BuildDirectionalMatrix(SetVector(bestX, best + 3, bestZ),
        Normalize(SetVector(x - bestX, 0, z - bestZ))))
    return true
end

-- Snipe case (coopflow\scenarios\mpbugs-snipe.ps1): one stock sniper round at a
-- time, fired from ahead of the cockpit so it does not depend on aim or keys.
local snipe
local SNIPE_HEIGHTS = {1.0, 1.4, 0.6, 1.8, 0.2, 2.2}
local function serviceSnipe()
    local s = snipe
    if not s or not s.firing or GetTime() < s.nextAt then return end
    if not IsValid(s.target) then s.firing, s.lost = false, true; return end
    if not s.pilotGone and not IsAliveAndPilot(s.target) then
        s.pilotGone, s.left = GetTime(), s.extra
    end
    if s.left <= 0 then s.firing = false; return end
    local t = GetTransform(s.target)
    local height = SNIPE_HEIGHTS[s.pilotGone and s.lastIndex or (s.shots % #SNIPE_HEIGHTS) + 1]
    local from = SetVector(t.posit_x + t.front_x * 12 + t.up_x * height,
        t.posit_y + t.front_y * 12 + t.up_y * height, t.posit_z + t.front_z * 12 + t.up_z * height)
    exu.BuildOrdnance("snipe", BuildDirectionalMatrix(from, SetVector(-t.front_x, -t.front_y, -t.front_z)), s.shooter)
    if not s.pilotGone then s.lastIndex = (s.shots % #SNIPE_HEIGHTS) + 1 end
    s.shots, s.left, s.nextAt = s.shots + 1, s.left - 1, GetTime() + 0.6
end

-- CRCoop hides the stock kill messages; the Snipe case reads them from the log.
function BugShowKillMessages()
    exu.SetShowKillMessages(true)
    return exu.GetShowKillMessages()
end

-- A crewed, unarmed witness-team tank owned by this peer.
function BugPlaceSnipeVictim(x, z)
    local h = exu.BuildSyncObject("avtank", WITNESS_TEAM, SetVector(x, 0, z))
    assert(h and IsAlive(h), "victim failed to spawn")
    SetIndependence(h, 0)
    AddAmmo(h, -100000)
    return {id = tostring(h), localHere = IsLocal(h), pilot = IsAliveAndPilot(h)}
end

-- This peer's player snipes the witness-team craft nearest (x, z), then puts
-- `extra` more rounds into the empty hull.
function BugSnipe(x, z, extra)
    local best, near
    for h in AllObjects() do
        if IsCraft(h) and IsAliveAndPilot(h) and GetTeamNum(h) == WITNESS_TEAM then
            local d = GetDistance(h, SetVector(x, 0, z))
            if not near or d < near then best, near = h, d end
        end
    end
    assert(best and near < 60, "no crewed victim near the site")
    snipe = {target = best, shooter = GetPlayerHandle(), shots = 0, left = 18, extra = extra or 4,
             nextAt = 0, firing = true}
    return {id = tostring(best), localHere = IsLocal(best), remoteHere = IsRemote(best), distance = round(near)}
end

function BugSnipeState()
    local s = snipe
    return {time = GetTime(), firing = s.firing, shots = s.shots, pilotGone = s.pilotGone, lost = s.lost,
            hullPresent = IsValid(s.target), crewed = IsAliveAndPilot(s.target), hullTeam = GetTeamNum(s.target),
            shooterTeam = GetTeamNum(s.shooter), heightIndex = s.lastIndex}
end

function Start()
    M = {coopMissionStarted = false, updates = 0, simulationTime = 0, ended = nil, spawned = 0,
         launch = {}, fire = {}}
    units, tracked, lifetimes = {}, {}, {}
    CRCoop.Initialize({getLocalPlayerId = function() return exu.GetMyNetID() end,
        leaderTeam = 1, humanTeamMin = 1, humanTeamMax = 4})
    alliances()
    if nativeLockAllies then nativeLockAllies(true) end
    M.lockedInStart = nativeLockAllies ~= nil
end

function CreatePlayer(id, name, team) CRCoop.CreatePlayer(id, name, team); alliances() end
function AddPlayer(id, name, team) CRCoop.AddPlayer(id, name, team); alliances() end
function DeletePlayer(id)
    M.deletedPlayers = (M.deletedPlayers or 0) + 1
    CRCoop.DeletePlayer(id)
end
function Receive(from, kind, ...) return CRCoop.Receive(from, kind, ...) end

function Update()
    CRCoop.Update()
    M.updates, M.simulationTime = M.updates + 1, GetTime()
    if not M.coopMissionStarted and CRCoop.IsSessionReady() then
        CRCoop.MarkMissionStarted(); M.coopMissionStarted = true
    end
    trackExplosives()
    serviceLaunches()
    serviceTurretAim()
    serviceSnipe()
end

-- A later LockAllies call, which works on stock Redux too.
function BugLockAllies(on)
    nativeLockAllies(on ~= false)
    return {lockedInStart = M.lockedInStart, global = type(LockAllies), native = type(nativeLockAllies)}
end

-- Ends the mission on this peer only, the way a stock script does: the
-- result is a local native call with no message to the other peers.
function BugEnd(kind, delay)
    local fn = kind == "fail" and native.FailMission or native.SucceedMission
    M.ended = {kind = kind == "fail" and "fail" or "succeed", at = GetTime()}
    fn(GetTime() + (delay or 3), "mpbugs.des")
    return M.ended
end

-- Host only: AI combat owned by this peer, so a guest can watch what happens
-- to objects whose owner has left.
function BugSpawnArmies(perTeam)
    assert(IsLocal(GetPlayerHandle()), "local player handle required")
    for i = 0, perTeam - 1 do
        for _, team in ipairs({5, 6}) do
            local x = 2440 + (i % 8) * 22
            local z = team == 5 and (2670 - math.floor(i / 8) * 22) or (2810 + math.floor(i / 8) * 22)
            local h = BuildObject(team == 5 and "avtank" or "svtank", team, SetVector(x, 0, z))
            assert(h and IsAlive(h), "bug pack unit failed to spawn")
            SetIndependence(h, 1)
            units[#units + 1] = h
            M.spawned = M.spawned + 1
        end
    end
    for _, h in ipairs(units) do
        local enemy = GetTeamNum(h) == 5 and 6 or 5
        for _, other in ipairs(units) do
            if GetTeamNum(other) == enemy and IsAlive(other) then Attack(h, other); break end
        end
    end
    return M.spawned
end

-- Per-peer census: every object by team, AI craft health and positions, and
-- how many of them this peer owns.
function BugState()
    local s = {time = GetTime(), updates = M.updates, ended = M.ended,
               deletedPlayers = M.deletedPlayers or 0, objects = 0, teams = {},
               craft = {[5] = 0, [6] = 0}, localCraft = 0, health = 0, posSum = 0}
    for h in AllObjects() do
        s.objects = s.objects + 1
        local team = GetTeamNum(h)
        s.teams[tostring(team)] = (s.teams[tostring(team)] or 0) + 1
        if (team == 5 or team == 6) and IsCraft(h) and IsAlive(h) then
            s.craft[team] = s.craft[team] + 1
            if IsLocal(h) then s.localCraft = s.localCraft + 1 end
            s.health = s.health + GetCurHealth(h)
            local p = GetPosition(h)
            s.posSum = s.posSum + p.x + p.z
        end
    end
    s.craft5, s.craft6, s.craft = s.craft[5], s.craft[6], nil
    local roster = 0
    for _ in pairs(CRCoop.GetPlayers()) do roster = roster + 1 end
    s.roster = roster
    s.leaderDeparted = CRCoop.HasLeaderDeparted()
    s.lockedInStart = M.lockedInStart
    return s
end

-- Weapons case (coopflow\scenarios\mpbugs-weapons.ps1). Witness tanks on a
-- team nobody is allied with, owned by the peer that builds them: only an
-- owner applies damage to its own objects, so a peer that sees a doubled blast
-- shows it as doubled damage on its witnesses. BuildSyncObject keeps a
-- guest's witnesses replicated and its own.
function BugPlaceWitnesses(cx, cz, distances, angles)
    local placed = 0
    for _, d in ipairs(distances) do
        for _, a in ipairs(angles) do
            local r = math.rad(a)
            local h = exu.BuildSyncObject("avtank", WITNESS_TEAM, SetVector(cx + d * math.cos(r), 0, cz + d * math.sin(r)))
            assert(h and IsAlive(h), "witness failed to spawn")
            SetIndependence(h, 0)
            placed = placed + 1
        end
    end
    return placed
end

-- The launch the player makes: this peer's Armory builds a Daywrecker and
-- lobs it at (tx, tz). The Armory is on this peer's own team, so the
-- cross-team targeting defect stays out of the way. (ax, az) places the
-- Armory (default: beside the player); atSelf makes it the target, as
-- aiCore's self-launch does, instead of a Drop Point at (tx, tz).
function BugLaunchDaywrecker(tx, tz, count, ax, az, atSelf)
    local team = GetTeamNum(GetPlayerHandle())
    local p = GetPosition(GetPlayerHandle())
    -- An Armory draws power from an unoccupied geyser within about 10 m. Without
    -- one it packs up as soon as it deploys and never builds (wp-host-4..8).
    -- lcbench has no geysers, so place one and put the Armory on it.
    local site = ax and SetVector(ax, 0, az) or SetVector(p.x + 40, 0, p.z + 60)
    site.y = GetTerrainHeightAndNormal(site)
    local geyser = exu.BuildSyncObject("eggeizr1", 0, site)
    assert(geyser and IsAlive(geyser), "geyser failed to spawn")
    local armory = exu.BuildSyncObject("avslf", team, site)
    assert(armory and IsAlive(armory), "armory failed to spawn")
    -- Raise the cap first: with SetScrap alone the team held 5 scrap (wp-host-4); a Daywrecker costs 20.
    SetMaxScrap(team, 100)
    SetScrap(team, 100)
    -- aiCore always targets a handle (a Recycler, or the Armory itself). An inert
    -- Drop Point marks the site.
    local mark = armory
    if not atSelf then
        local ground = GetTerrainHeightAndNormal(SetVector(tx, 0, tz))
        mark = exu.BuildSyncObject("apdrop", team, SetVector(tx, ground, tz))
        assert(mark and IsAlive(mark), "drop point failed to spawn")
    end
    pendingLaunch = {armory = armory, where = mark, deployDeadline = GetTime() + 10,
                     nextOrder = 0, orders = 0, deployed = false, count = count or 1, seen = 0, acked = 0}
    M.launch = {team = team, at = GetTime(), tx = tx, tz = tz, count = count or 1, orderLog = {},
                deployFlips = {}, seenTimes = {}, ax = round(site.x), az = round(site.z), atSelf = atSelf and true or false,
                geyserDist = GetDistance(armory, geyser)}
    return M.launch
end

-- A tank on this peer's team fires one stock Splinter (gsplint, mortar slot)
-- at a witness-team target at (tx, tz).
function BugFireSplinter(tx, tz, range, weapon)
    local team = GetTeamNum(GetPlayerHandle())
    local target = exu.BuildSyncObject("avtank", WITNESS_TEAM, SetVector(tx, 0, tz))
    local shooter = exu.BuildSyncObject("avtank", team, SetVector(tx, 0, tz - (range or 100)))
    assert(target and shooter, "splinter shooter or target failed to spawn")
    SetIndependence(target, 0); SetIndependence(shooter, 0)
    GiveWeapon(shooter, weapon or "gsplint", 3)
    SetWeaponMask(shooter, 8)
    splinterTarget = target
    pendingFire = {shooter = shooter, target = target, ammo = GetCurAmmo(shooter), deadline = GetTime() + 30}
    M.fire = {team = team, at = GetTime(), weapon = GetWeaponClass(shooter, 3), ammo = pendingFire.ammo,
              target = tostring(target), targetHealth = round(GetCurHealth(target))}
    return M.fire
end

-- A gunner tank on this peer, placed before the Splinter deploys, that fires
-- its cannon at the first live deployed Splinter here until it is gone. Its
-- shots are networked ordnance, so every peer simulates them, unlike Damage.
function BugArmSplinterGunner(tx, tz, range)
    local gunner = exu.BuildSyncObject("avtank", GetTeamNum(GetPlayerHandle()), SetVector(tx, 0, tz + (range or 40)))
    assert(gunner, "splinter gunner failed to spawn")
    SetIndependence(gunner, 0)
    pendingShoot = {gunner = gunner, deadline = GetTime() + 60}
    M.shoot = {armed = GetTime(), gunner = tostring(gunner)}
    return M.shoot
end

function BugShootState() return {time = GetTime(), shoot = M.shoot} end

-- Lethal damage to every live deployed Splinter on this peer (0 killed when
-- none is deployed yet, so the scenario can poll it). Returns this peer's clock
-- at the kill and each Splinter's health before.
function BugKillSplinter()
    local before = {}
    for h in AllObjects() do
        if explosiveKind(h) == "splinter" and IsAlive(h) then
            before[#before + 1] = {id = tostring(h), health = round(GetCurHealth(h)), mine = IsLocal(h), remote = IsRemote(h)}
            Damage(h, 100000)
        end
    end
    return {time = GetTime(), killed = #before, health = before}
end

-- One site on this peer: terrain heights and normals on a grid, every witness
-- craft in range with its owner and health, and the explosive lifetimes seen.
function BugSite(cx, cz, radius, half, step)
    radius, half, step = radius or 250, half or 30, step or 5
    local s = {time = GetTime(), launch = M.launch, fire = M.fire, heights = {}, normals = {},
               witnesses = {}, lifetimes = {}}
    for dz = -half, half, step do
        for dx = -half, half, step do
            local h, n = GetTerrainHeightAndNormal(SetVector(cx + dx, 0, cz + dz))
            s.heights[#s.heights + 1] = round(h, 3)
            s.normals[#s.normals + 1] = round(n.y, 4)
        end
    end
    -- Strings: the probe truncates arrays past 48 items.
    s.heights, s.normals = table.concat(s.heights, " "), table.concat(s.normals, " ")
    for h in AllObjects() do
        if GetTeamNum(h) == WITNESS_TEAM and IsCraft(h) and IsAlive(h) then
            local p = GetPosition(h)
            local d = math.sqrt((p.x - cx) ^ 2 + (p.z - cz) ^ 2)
            if d <= radius then
                s.witnesses[#s.witnesses + 1] = {id = tostring(h), x = round(p.x), z = round(p.z), health = round(GetCurHealth(h)),
                    mine = IsLocal(h), remote = IsRemote(h)}
            end
        end
    end
    if splinterTarget then
        local alive = IsAlive(splinterTarget)
        s.target = {id = tostring(splinterTarget), alive = alive, health = alive and round(GetCurHealth(splinterTarget)) or 0}
    end
    for _, r in ipairs(lifetimes) do
        if math.sqrt((r.lastX - cx) ^ 2 + (r.lastZ - cz) ^ 2) <= radius then s.lifetimes[#s.lifetimes + 1] = r end
    end
    return s
end
