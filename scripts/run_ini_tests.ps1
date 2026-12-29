# Builds and runs the openshim.ini writer unit tests with the VS 2022 x86
# toolchain. No engine or game install required.
#
#   powershell -ExecutionPolicy Bypass -File scripts\run_ini_tests.ps1

$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent $PSScriptRoot
$out = Join-Path $repo "bin\tests"
New-Item -ItemType Directory -Force $out | Out-Null

# Keep the shipped player preset synchronized with the authoritative reference.
# This intentionally checks section/key presence rather than values: the player
# file is allowed to choose friendly defaults that differ from conservative or
# diagnostic defaults in openshim.ini.example, but no first-class knob should
# disappear from the user-editable preset as new settings are added.
function Get-OpenShimIniSettingIds {
    param(
        [Parameter(Mandatory = $true)][string]$Path,
        [switch]$ReferenceMode
    )

    $ids = [System.Collections.Generic.HashSet[string]]::new(
        [System.StringComparer]::OrdinalIgnoreCase)
    $section = ""
    $commentedFirstClassKeys = @(
        "TerrainProxyZoneX",
        "TerrainProxyZoneZ",
        "TerrainProxyClusterX",
        "TerrainProxyClusterZ",
        "Nickname",
        "Server",
        "CustomServer"
    )

    foreach ($line in Get-Content -LiteralPath $Path) {
        if ($line -match '^\s*\[([^\]]+)\]\s*$') {
            $section = $Matches[1].Trim()
            continue
        }

        $candidate = $line
        $commented = $false
        if ($candidate -match '^\s*;(.*)$') {
            $commented = $true
            $candidate = $Matches[1]
        }

        if ($candidate -notmatch '^\s*([A-Za-z][A-Za-z0-9]*)\s*=') {
            continue
        }

        $key = $Matches[1]
        if ($commented) {
            if (-not $ReferenceMode -or $commentedFirstClassKeys -notcontains $key) {
                continue
            }
        }

        # Raw compatibility/probe variables under [Environment] are intentionally
        # excluded; the player preset exposes canonical first-class settings, not
        # every historical OPENSHIM_* / BZR_* alias.
        if ($key -like 'OPENSHIM_*' -or $key -like 'BZR_*') {
            continue
        }

        # Preset revision marker is metadata, not a first-class runtime setting.
        # It is carried as a machine-readable comment (e.g. "; OpenShimPresetRevision = 2")
        # near the top of the player preset so migration tooling can identify the
        # revision without teaching the runtime to parse it as a configurable key.
        if ($key -ieq 'OpenShimPresetRevision') {
            continue
        }

        if (-not $section) {
            continue
        }

        [void]$ids.Add("$section/$key")
    }

    return ,$ids
}

$referenceIni = Join-Path $repo "openshim.ini.example"
$playerIni = Join-Path $repo "openshim.ini"
if (-not (Test-Path -LiteralPath $referenceIni -PathType Leaf)) {
    throw "authoritative OpenShim INI reference not found: $referenceIni"
}
if (-not (Test-Path -LiteralPath $playerIni -PathType Leaf)) {
    throw "shipped player OpenShim INI not found: $playerIni"
}

$referenceIds = Get-OpenShimIniSettingIds -Path $referenceIni -ReferenceMode
$playerIds = Get-OpenShimIniSettingIds -Path $playerIni
$missing = @($referenceIds | Where-Object { -not $playerIds.Contains($_) } | Sort-Object)
$extra = @($playerIds | Where-Object { -not $referenceIds.Contains($_) } | Sort-Object)

if ($missing.Count -gt 0 -or $extra.Count -gt 0) {
    if ($missing.Count -gt 0) {
        Write-Host "Missing from openshim.ini:" -ForegroundColor Red
        $missing | ForEach-Object { Write-Host "  $_" -ForegroundColor Red }
    }
    if ($extra.Count -gt 0) {
        Write-Host "Not documented as first-class in openshim.ini.example:" -ForegroundColor Red
        $extra | ForEach-Object { Write-Host "  $_" -ForegroundColor Red }
    }
    throw "openshim.ini first-class setting set does not match openshim.ini.example"
}

Write-Host "player openshim.ini completeness passed ($($referenceIds.Count) settings)" -ForegroundColor Green

# Shipping-default policy:
#
#   ON by default:
#     - crash prevention, stability fixes, and qualified Redux bug fixes unless
#       they can materially change mixed-client multiplayer behavior;
#     - qualified netcode fixes;
#     - the native keybind UI and OpenShim Settings UI.
#
#   OFF by default:
#     - every other enhancement, gameplay/presentation change, autosave,
#       diagnostic, experiment, convenience feature, or fix with unresolved /
#       material stock-vs-OpenShim multiplayer impact.
#
# Stock-preserving values may numerically look enabled (AllowStartupAutoLoad,
# SunFlashbang, Renderer=Auto), and numeric tuning values for disabled masters
# remain populated. The allowlist below is intentionally per-setting: there is
# no blanket [Fixes] exemption. Adding an entry is a shipping-policy decision,
# not a way to make this test pass.
$allowedEnabledLookingValues = [System.Collections.Generic.HashSet[string]]::new(
    [System.StringComparer]::OrdinalIgnoreCase)
@(
    # Stock-preserving values that merely read as ON/enabled-looking.
    "Startup/AllowStartupAutoLoad",
    "Graphics/Renderer",
    "Display/SunFlashbang",
    "Diagnostics/TerrainRenderProbeMaxClusters",
    # 1 = stock: scrap keeps its glow-pass submission. The opt-in is 0.
    "Fixes/ScrapGlow",

    # UI: the supported doors to every other setting.
    "General/SettingsUi",
    "General/CustomBindsUi",

    # Read-only diagnostic. Unlike every other entry here it changes no
    # behaviour at all: it patches nothing, only reads globals the shell
    # already reads, and emits one line per readiness change. It ships ON
    # because the stock UI cannot say why multiplayer is "Not Ready", so a
    # player who hits it has no reason to report and a setting they would have
    # had to enable beforehand would never be enabled in time to catch it.
    "Diagnostics/LogMultiplayerReadiness",

    # Pure crash logging: a minidump is written only when the game has
    # already crashed, stays on the player's PC, and keeps 3 files. On by
    # default so the first crash a player hits is already captured.
    "Diagnostics/CrashMinidumps",

    # Display-only, and the shell already carries the machinery: it has
    # always had a status line beside the multiplayer entry, but stock can
    # never fill it because the readiness getter returns one bit. This ships
    # ON for the same reason as the diagnostic above -- a tester who hits
    # "Not Ready" has no reason to report, and a setting they would have had
    # to enable beforehand would never be on in time to catch it. Changes no
    # gameplay and no wire traffic: it is one string on the main menu, before
    # any session exists, so it carries no mixed-client divergence.
    "Fixes/ExplainMultiplayerNotReady",

    # Nickname/route widgets sit in the empty left column of the waiting
    # room, not on BZP's faction picker. Ban/Flags stay off for that reason;
    # the name field is the one lobby chrome that is allowed on.
    "Network/LobbyReadouts",
    "Network/LobbyTeamButtons",
    "Network/LobbyShowTeams",

    # Client-local anti-scouting: ignores the free camera key (GK 9) while in a
    # network game. Ships ON by request; set to 0 for stock behaviour.
    "Network/BlockFreeCamInMultiplayer",

    # Purely local presentation: nothing is sent to the host or the muted
    # player, and it changes no simulation or wire traffic. It ships ON only
    # because persistence has been the shipped behaviour since 1.0.0.28 --
    # defaulting the new key to OFF would silently stop honouring mutes.cfg
    # files players already have. Set it to 0 for stock session-only mutes.
    "Network/PersistentPlayerMute",

    # Sent only to non-official matchmaking servers, never to Rebellion's, and
    # it is a per-server HMAC of a local secret, so servers cannot link a
    # player across servers. It ships ON because community servers can only
    # recognise returning players if the key is sent by default. 0 sends none.
    "Network/CommunityIdentityKey",

    # Sender/receiver-side Lua Send/Receive fix: same four-byte wire payload,
    # applied only to a handle that previously went out as id 0 and arrived
    # as nil. A stock receiver still pushes nil for the reserved id, so a
    # mixed lobby is no worse off; real network ids and the stock lookup are
    # untouched. Signature-gated and fail-closed; 0 restores the stock path.
    "Network/LuaMapObjectHandles",

    # Straight bug/stability fixes with no material mixed-client divergence.
    # MapRefreshFixes includes the multiplayer map-list refresh/jump and
    # selection-preservation repair and is deliberately part of the ON baseline.
    "General/MapRefreshFixes",
    # Client-side UI only: Ctrl+A..Z in the Create Game map list jump to the
    # next map starting with that letter. Never touches the filter or the
    # network.
    "General/MapListLetterJump",
    # Client-side UI only: the mouse wheel scrolls the hovered shell list
    # through its own stock scroll routines. Never touches the network.
    "General/MissionListWheelScroll",
    "General/MusicGlobalFocus",
    "General/OgreMaterialCollisionGuard",
    "General/EditorOverheadPlacementOrder",

    # Qualified [Fixes] entries. The seven simulation fixes below stand down in
    # network games; MagnetZeroRangeGuard is defensive; the CLI parser repair
    # has no gameplay effect. VehicleListModScoping reloads the selected
    # map's own waiting-room .vxt.
    "Fixes/ApcAlliedTargetDeploy",
    "Fixes/OrdnanceEntityLeak",
    "Fixes/SplinterUndead",
    # Confirmed owner-attribution defect; the fix mutates perceivedTeam only in
    # single player and restores the firing craft's reveal after a landed hit.
    "Fixes/OwnedObjectReveal",
    "Fixes/HowitzerUndeployedRetaliation",
    # Removes Redux's disguised-searcher cover check from the target scans
    # (1.5 parity); single player only, stock bytes restored online.
    "Fixes/PerceivedTeamTargeting",
    "Fixes/TugCargoPostLoad",
    "Fixes/ConstructorRemoteBuild",
    # Confirmed stale-target defect; releases only the losing constructor and
    # stands down in network games with the other simulation fixes.
    "Fixes/ConstructorRecycleStaleTarget",
    # Confirmed use-after-free of a moving constructor's path (#1056) plus a
    # stock goal-point typo; single player only (stands down in network games).
    "Fixes/ConstructorBuildOrderFix",
    # Confirmed AIP account-stranding stall; moves credit between AI accounts
    # only in single player (stands down in network games).
    "Fixes/AIStrandedCredit",
    # Whole-millisecond sim step quantisation; replaces only the float step,
    # never the game clock, and stands down in network games.
    "Fixes/PreciseTimestep",
    # Defers AttackTask::DoState's pure NearestVehicle scan until a reader uses
    # avoidObj; bit-identical and stands down in network games.
    "Fixes/AttackTaskLazyNearest",
    # Client-local audio only: caps identical 3D one-shot WAV bursts at 3 per
    # 15 ms to prevent volley audio spikes; never touches looping or 2D sounds.
    "Fixes/SoundBurstCoalesce",
    # Clamps SeismicWave (Daywrecker) terrain-delta extents to the allocated
    # buffer; drops only zero-delta cells, so the simulation is unchanged.
    "Fixes/SeismicWaveExtentClamp",
    # Fixes the DynamicMain index full-check and sinks draws that cannot fit
    # (stock returns NULL and crashes); render-only, nothing extra drawn.
    "Fixes/DynamicAllocGuard",
    # Shows a Lua sim-callback error alert after the frame instead of from
    # inside the callback (stock re-enters sim/render and can crash); same alert.
    "Fixes/DeferLuaCallbackAlert",
    # Skips a music decode that Play overwrites before it is heard; audio only.
    "Fixes/MusicSingleFill",
    # Refills every music chunk playback has passed; audio only.
    "Fixes/MusicRefillCatchUp",
    # Rate-limits identical repeated BZLogger.txt lines; log output only.
    "Fixes/StockLogThrottle",
    "Fixes/MagnetZeroRangeGuard",
    # Client-local text-block scroll stride repair (briefing/archive/chat).
    "Fixes/BriefingPageStride",
    # Client-local UI: extra briefing pages only for missions that ship
    # <mission>_2.des; every other mission keeps the stock screen.
    "Features/BriefingPages",
    # Client-local UI: DATABASE button on Single Player and the Database screen.
    "Features/Database",
    # Client-local UI: longer Load and Save lists; a delete takes two clicks.
    "Features/SaveList",
    # Client-local UI: Briefing button and panel in the multiplayer waiting room.
    "Features/LobbyBriefing",
    # Local-only: rebuilds the shooter's own sniper aim for a tilted (ejected) pilot;
    # identical to stock for a level pilot, no sync field written.
    "Fixes/SniperEjectAimFix",
    # Heap-corruption guard (a remote scavenger's NetProcess is not a
    # ScavengerProcess); active in network games, which is where it matters.
    "Fixes/ScavengerNetProcessGuard",
    # Repairs a stock Lua binding that always raised for its documented
    # arguments; scripts that worked keep the stock reading.
    "Fixes/LuaFormationBinding",
    # Lua GetIndependence returns 0 instead of faulting on a save-load
    # placeholder AI process; real processes keep the stock path.
    "Fixes/LuaGetIndependenceGuard",
    # Bad script arguments are skipped instead of crashing; valid calls run the
    # stock function unchanged.
    "Fixes/LuaApiGuards",
    # Read-only getters answer for the object a DeleteObject callback is about.
    "Fixes/LuaDeleteObjectInfo",
    # A kicked player reaches DeletePlayer, like a normal leave.
    "Fixes/LuaKickDeletePlayer",
    # Confirmed stock miss; stands down in network games without an opt-in.
    "Fixes/ArmoryPowerupTargeting",
    # The objective list stays inside its 10 entries: a full list drops its
    # oldest objective instead of writing the 11th past the array.
    "Fixes/ObjectiveCapGuard",
    # AnchorRocket drag cannot divide by a zero speed or boost without bound;
    # positive drag (every stock ODF) keeps the stock result.
    "Fixes/AnchorDragGuard",
    # weaponmine heightScale weights height, not a ground axis; single player only.
    "Fixes/WeaponMineHeight",
    # Terrain zones outside the 128x128 table are skipped instead of written
    # past it; maps that fit run the stock build unchanged.
    "Fixes/TerrainZoneTableGuard",
    # Terrain height reads fall back to the flat default zone for a pointer
    # that is not a zone of the loaded .hg2.
    "Fixes/TerrainHeightSampleGuard",
    # Only already-NaN/infinite object state is repaired; finite state is untouched.
    "Fixes/NaNTransformGuard",
    # Only a blank or non-numeric value changes, from leftover memory to the default.
    "Fixes/OdfBlankNumberDefaults",
    # The render-node sync is skipped only for an object whose Ogre Entity or
    # SceneNode vtable is not Ogre's; live objects take the stock path.
    "Fixes/RenderSyncVtableGuard",
    # Retries of a mesh that failed to load wait 5 s; rendering only.
    "Fixes/FailedMeshRetryLimit",
    # GiveWeapon(nil) also clears the emptied slot's selected bit, and slots
    # outside 0..4 are refused; valid calls keep the stock path.
    "Fixes/GiveWeaponNilClearsSelected",
    # Build menu team colour index stays inside its 3 colours; teams 0..2 unchanged.
    "Fixes/BuildMenuTeamColorClamp",
    # A snipe on a craft the shooter's machine owns is scored once, as the
    # victim owner's receive handler does for a remote victim; MP only.
    "Fixes/SniperKillCredit",
    # Read-only: logs when object handle sequence numbers near exhaustion.
    "Fixes/HandleSequenceCheck",
    # Lua Send lengths 128..255 decode unsigned; lengths above 255 are refused
    # by the sender instead of wrapping. Unpatched receivers still crash.
    "Fixes/LuaSendLengthUnsigned",
    # Lua ObjectiveObjects() advances its index; script-side only, one
    # byte-guarded same-length write.
    "Fixes/ObjectiveObjectsIterator",
    # Stock Lua API fixes: bounded C-string length for GetWeaponClass/GetBase/
    # GetPilotClass, HoppedOutOf return count 1, MAT_3D.__newindex stack idx 3,
    # and GetPlayerHandle(team) resolution. Byte-guarded and fail-closed.
    "Fixes/LuaApiStockFixes",
    # Host mission end is broadcast as one new tag that stock peers ignore;
    # guests apply it only from the host, once, to a live mission.
    "Fixes/MissionEndSync",
    # Remote copies hold detonation until their first state; a rebuilt
    # ownerless in-flight Daywrecker ignores the Armory. Local only.
    "Fixes/DaywreckerArmoryCollision",
    # Fills the invited lobby's own password into an invite join. Local only.
    "Fixes/InvitePassword",
    # ASCII save writers print floats/doubles with round-trip precision; the
    # stock reader parses it. Text saves only; binary saves never reach it.
    "Fixes/AsciiSavePrecision",
    # Multiplayer splinter deploy position and damage kill, as two new tags
    # that stock peers ignore. SplinterUndead also runs in a network game
    # while this is on.
    "Fixes/SplinterSync",
    # Keeps a splinter's own payload SprayBomb from being resent at its first
    # bounce; nested splinters stay per-peer as stock payload ordnance is.
    # Network games only; nothing new on the wire.
    "Fixes/SplinterPayloadLocal",
    # Host-side Any Nation lobby toggle (1.5 parity). Inert until the host turns
    # it OFF; clients without the patch ignore the separate lobby key.
    "Fixes/AnyNationToggle",
    # Multiplayer host leave: keeps the departed host's objects and suppresses
    # the lone-player Game Over it causes. Network sessions only.
    "Fixes/HostLeave",
    # Host-side lobby default only: each new lobby starts with Sync Join on.
    "Fixes/SyncJoinDefaultOn",
    # Client-side cursor handling only; no simulation or wire effect.
    "Fixes/UnfocusedMouseRelease",
    # Renderer-only: restores the asset bounding box on craft meshes Redux
    # marks infinite, so Ogre culls them. The exe creates no Ogre scene query,
    # so no gameplay decision can read the box.
    "Fixes/RestoreCraftBounds",
    # Renderer-only DynamicGeometry batching CPU savings; pixel-identical.
    "Fixes/DynamicGeometryPieceReuse",
    "Fixes/DynamicGeometryFastSort",
    # MMCSS registration and power-throttling opt-out; scheduling only.
    "Fixes/ThreadScheduling",
    "Fixes/CliMultiParameterOptions",

    # Menu-only rendering repair, no simulation or wire effect. The Create Game
    # vehicle preview inherits a PSSM scheme on a viewport with shadows
    # disabled; its shader then reads NaN texWorldViewProj matrices and writes
    # NaN, which a UNORM target stores as black. Confirmed from a RenderDoc
    # capture (pixel history: shaderOut = nan,nan,nan,0 with depth passed and
    # nothing culled or discarded). Ships ON because the panel is simply empty
    # without it, and a player who hits that has no setting to reach for.
    "Fixes/MpVehiclePreviewShadowScheme",

    # Enhanced/Retro rewrite a viewport's scheme to the en-/og-
    # technique family; content that does not declare those (any
    # Workshop or converted legacy map inheriting stock
    # BZTerrainBase) falls through to Ogre's first technique,
    # `scheme high-pssm`, and renders black on DX11 from NaN shadow
    # matrices. Ships ON because it restores stock-profile rendering
    # for content that never opted into Enhanced, and off it there is
    # no setting a mapmaker could reach for.
    "Fixes/EnhancedSchemeFallback",

    # Renderer-only: puts a mod's EXU sun/ambient values back on the sun Redux
    # rebuilds from stock config when a pilot enters a vehicle. No simulation
    # or wire effect. Ships ON because without it every EXU lighting mod flaps
    # back to stock a few seconds into a mission.
    "Fixes/SunRebuildRestore",

    # Renderer-only stock fix: object and ordnance teardown stop destroying
    # the sun (FUN_0067E550), so Redux no longer rebuilds it 2-3 times a
    # second in combat. No simulation or wire effect (#1391).
    "Fixes/KeepSunOnObjectTeardown",

    # Multiplayer stock fix: a deployed turret's base is posed locally, and its
    # pitch is shared only while every player runs the same build (#1524).
    "Fixes/TurretRemoteAim",

    # DX11 shaderless-draw guard: no pixels change, it only converts
    # per-draw D3D11 exceptions into once-only [DX11COMPAT] diagnostics
    # plus counters. Ships ON so one bad mod material cannot spam
    # thousands of render exceptions. Compat itself (technique
    # generation) stays OFF in the player preset until the live DX11
    # mod corpus qualifies it, so it needs no allowlist entry.
    "Fixes/DX11ShaderlessDrawGuard",

    # Opt-in per ODF: changes the AI path grid only for buildings whose ODF
    # sets pathBlock = "faces"/"none". No stock or unflagged content changes.
    "General/PathBlockFaces",

    # Defers only the Modable rebuild menu screens do for display; mission
    # mounts and the MP game room still rebuild in full.
    "General/FastMenuTransitions",

    # Local mount decision only: a .tga-holding visual mod counts as MP safe on
    # this client; no wire message, so peers without it just see stock visuals.
    "Network/AllowTgaInMultiplayerMods",

    # Qualified socket/netcode baseline.
    "Network/NetImprovements",
    # Sender-side native netcode fix: same wire format, so no mixed-client
    # divergence; stock peers just receive reliable messages on time.
    "Network/ReliableSendBacklogFix",
    # Sender-side: waits max(configured, 1.5 x peer rtt) before a reliable
    # resend. Same wire format; low-ping behaviour is unchanged.
    "Network/ReliableRetryAdaptToPing",
    # Receiver-side native netcode fix: same wire format, so no mixed-client
    # divergence; future-stamped position updates are applied instead of
    # dropped behind a lost reliable fragment. Live-qualified 2026-10-10.
    "Network/EarlyUnreliableAccept",
    # Receiver-side: honours NAKs stamped ahead instead of dropping them, so a
    # lost reliable message is resent at once. Same wire format. Default on
    # 2026-10-19 at the user's request after the 2026-10-10 matrices.
    "Network/EarlyNakAccept",
    # Keeps the match when only the lobby websocket drops while P2P is live;
    # inert unless the websocket closes mid-mission, and a real P2P loss still
    # ends the session through the stock ping check. Added 2026-10-26.
    "Network/LobbyDropKeepsMatch",
    # Keeps Lua LockAllies(true) from Start() in multiplayer; stock zeroes it when
    # the ally editor is rebuilt after Start(). Stock bug fix. Added 2026-11-23.
    "Network/AllyLockSurvivesStart",
    # Client-local DNS only: the BZRNet matchmaking lookup asks for IPv4,
    # which the server's only record is; falls back to the stock lookup.
    "Network/ForceIPv4Matchmaking",
    # Editor-only: routes World Builder saves to the map's source folder
    # behind an actual-destination prompt. Inert outside /edit saves.
    "General/EditorSaveToSourceFolder",
    # Acts only after a GPU reset, to keep the recreated D3D11 device alive.
    "Graphics/D3D11DeviceLossRecovery",
    # Background DXBC prewarm: one lowest-priority worker in the shell only,
    # compiling shaders the cache lacks; stops between compiles once a mission
    # starts. Changes no rendering; a miss falls back to the stock compile.
    "Graphics/ShaderPrewarm",
    # Only redirects the DX11 window's "no position" monitor lookup to the
    # primary monitor; every other lookup is forwarded unchanged.
    "Graphics/D3D11PrimaryMonitor",
    # Only trims the options screen's resolution list; the current setting is
    # always kept and unparsable entries fail open.
    "Graphics/ResolutionListFilter",
    # Replaces the resolution row's click-to-cycle with a list; the selection
    # path is the control's own, and any guard mismatch leaves it stock.
    "Graphics/ResolutionDropdown",
    # Enhanced became the default render profile on 2026-10-22 at the user's
    # request; it only takes effect on DX11 with a verified resource set. The
    # marker records that the one-time Redux -> Enhanced move already ran.
    "Graphics/RenderProfile",
    # Chooses how opt-in hit/contact feedback draws the stock reticle art;
    # inert while HitMarkers and ReactiveReticle stay at their shipped 0.
    "Display/StockReticleShader",
    # Render-only, DX11: skins craft on the GPU; anything it cannot prove
    # compatible stays on the CPU path and any fault turns it off. Default on
    # 2026-10-21 at the user's request (+30% fps in a 40-craft fight).
    "Experimental/GpuSkinning",
    # Hardware instancing for GPU-skinned craft (DX11 only). Batches identical
    # mesh/pass/light sub-entities into one draw; any fault falls back to stock.
    "Experimental/GpuInstancing",

    # A manifest locator, not a toggle: "auto" only chooses where to look for
    # the separate HD terrain pack.
    "Terrain/TerrainHdManifest",
    # Native HD terrain tiles and paint. Default on 2026-10-24 at the user's
    # request so subscribers never miss it; inert without an HD terrain pack,
    # DX11 Enhanced only, and any failure keeps the stock atlas.
    "Terrain/TerrainHdEnabled",

    # Enhanced sun lighting baseline: render-only, Enhanced profile on DX11
    # only, and any later Lua/EXU sun write still wins.
    "SunBaseline/Enabled",
    "SunBaseline/WorldColorGrading",

    # Stages OpenShim updates from the Workshop on the main menu (Steam only,
    # never in multiplayer); installs only at game exit. Default on by design.
    "Updater/AutoStage",

    # Proven Redux regressions that are hard-disabled in network games.
    "SinglePlayer/JumpSnipeCrouch",
    "SinglePlayer/SatelliteVisibilityFix",

    # Turret tanks accept ATTACK and close in on out-of-range targets; player
    # team only, hard-disabled in network games. Default on by design.
    "SinglePlayer/TurretAttackOrders",
    "SinglePlayer/DaywreckerDefence",
    "SinglePlayer/HowitzerAttackApproach",
    "SinglePlayer/DepotMultiUnitService",

    # Producer rally points: V/Shift+V set and clear a Recycler/Factory rally
    # point that its new units drive to. Player team only, nothing happens until
    # the player presses V, and hard-disabled in network games. Default on by design.
    "Gameplay/ProducerRallyPoints",

    # HUD group strip: a read-only row listing the F1-F7 groups next to the
    # scrap/pilot gauge. Writes nothing the game reads. Default on by design.
    "Gameplay/GroupStrip",

    # Group member list: a second F-key press lists the group in the stock
    # unit menu, and Ctrl relabels the categories "All ...". Nothing happens
    # until the player presses a group key twice; it adds no unit and no
    # order, and is hard-disabled in network games. Default on by design.
    "Gameplay/GroupMemberMenu",
    # RTS markers: local-only ground rings for the player's orders and for
    # artillery range. Write nothing the game reads. Default on by design.

    # RTS command extras: nothing happens until the player presses one of the
    # RTS keys or picks a unit-menu entry, and then only the stock per-unit
    # orders go out, to the units whose own menu offers them. Hold uses the
    # native hold and stands down in network games. Default on by design.

    # RTS placement aids: local-only ghosts, rings and lines while placing a
    # building or with units selected. Write nothing the game reads. Default
    # on by design.

    # Seven verified stock-bug fixes turned on at the user's request on
    # 2026-10-21 (preset revision 5).
    "Fixes/AiMultiProducerMakers",
    "Fixes/ProducerScriptPredicates",
    "Fixes/VehicleListModScoping",
    "Fixes/TerrainAtlasRectRepair",
    "Fixes/DX11LegacyMaterialCompat",
    "SinglePlayer/PilotTeamRestore",
    # Legacy cliff avoidance: obvious pathing fix, on since 2026-12-19 (#1569); single player only.
    "SinglePlayer/LegacyCliffAvoidance",
    "ODF/CrashValueGuards",
    "ODF/LegacySectionRemap",

    # Authored muzzle flashes and recoil, on at the user's request on
    # 2026-10-26 (preset revision 10). Inert unless a mod's ODFs configure them.
    "SinglePlayer/MuzzleFlash",
    "SinglePlayer/MeshRecoil",

    # The startup backend seam behind the Video page's Renderer row, on since
    # 2026-10-26 (preset revision 11). Inert while Graphics/Renderer = Auto.
    "Startup/BackendTransport",

    # The multiplayer setup screen, on at the user's request on 2026-10-27
    # (preset revision 12). Rebellion stays the default server.
    "Network/PreLobby",

    # QuickSave / QuickLoad (default Ctrl+Home / Ctrl+End; SaveKey and LoadKey are
    # chord text, not enabled-looking), on at the user's request. Inert
    # until the player presses the chord: plain and other-modifier presses
    # of the key are left alone, it never touches game1-10.sav or auto.sav,
    # and saving uses the AutoSave gate (single player, no pause/shell UI).
    "QuickSave/QuickSaveEnabled",

    # The stock player headlight, back on at the user's request on 2026-11-13.
    # This key is an override, so 0 forced a stock feature off; 1 is stock.
    "SinglePlayer/Headlights",

    # Destruction Chunks, on at the user's request on 2026-11-16: one Options
    # row writes both keys. Visual only.
    "General/ChunkMeshes",
    "General/FractureOnePiece",

    # Ice Depth, on by default since PR #1024 (2026-11-29). Visual only, gated
    # off in multiplayer; it shows only with HD Terrain Tiles (off by default)
    # and a pack with iceLayers. Reset to Stock still writes 0.
    "Terrain/TerrainIceParallax",

    # Skirmish, on at the owner's request on 2026-12-07 (#1227). Offline only:
    # it acts only on a multst* map loaded with no network game (network-game
    # flag and session both checked), which stock leaves empty.
    "Skirmish/Enabled",
    # 1 keeps the AI as it is without the key; 0 is the opt-out.
    "Skirmish/AiWreckers",

    # ControllerUiDpadFocus is a sub-toggle of the opt-in ControllerUi master
    # switch: inert until ControllerUi = 1, so its own default may be on.
    "General/ControllerUiDpadFocus",

    # Discord Show* are sub-toggles of the opt-in [Discord] Enabled master
    # switch: inert until Enabled = 1 with a valid ApplicationId, so their
    # own defaults may be on.
    "Discord/ShowVehicle",
    "Discord/ShowMission",
    "Discord/ShowTime",
    "Discord/ShowParty",

    # SubtitleBackground is a sub-toggle of the opt-in [Display] Subtitles
    # master switch (#1475): inert until Subtitles = 1, so its own default
    # may be on.
    "Display/SubtitleBackground"
) | ForEach-Object { [void]$allowedEnabledLookingValues.Add($_) }

$enabledLookingTokens = [System.Collections.Generic.HashSet[string]]::new(
    [System.StringComparer]::OrdinalIgnoreCase)
@("1", "true", "on", "yes", "enabled", "enhanced", "auto") |
    ForEach-Object { [void]$enabledLookingTokens.Add($_) }

$playerValues = @{}
$unexpectedEnabledValues = @()
$section = ""
foreach ($line in Get-Content -LiteralPath $playerIni) {
    if ($line -match '^\s*\[([^\]]+)\]\s*$') {
        $section = $Matches[1].Trim()
        continue
    }
    if ($line -notmatch '^\s*([A-Za-z][A-Za-z0-9]*)\s*=\s*([^;]*?)\s*$') {
        continue
    }
    $key = $Matches[1]
    $value = $Matches[2].Trim()
    $id = "$section/$key"
    $playerValues[$id] = $value
    if ($enabledLookingTokens.Contains($value) -and
        -not $allowedEnabledLookingValues.Contains($id)) {
        $unexpectedEnabledValues += "$id = $value"
    }
}

if ($unexpectedEnabledValues.Count -gt 0) {
    Write-Host "Unexpected enabled-looking values in conservative openshim.ini:" -ForegroundColor Red
    $unexpectedEnabledValues | ForEach-Object { Write-Host "  $_" -ForegroundColor Red }
    throw "openshim.ini opt-in default policy failed"
}

# Exact stock-preserving baselines. These are not OpenShim features even when
# their values are non-zero/textual.
$stockValueChecks = @{
    "General/SoundChannels" = "0"
    "General/RawMouseInput" = "0"
    "Display/UnderAttackAlert" = "Normal"
    "Display/ExplosionFlash" = "Stock"
    "Display/DamageFlash" = "Stock"
    "Display/CameraShake" = "Stock"
    "Display/TargetPolicy" = "Default"
    "Display/UnitVoFeedback" = "Normal"
    "Network/RoutePreference" = "Stock"
    "Network/ReliableFirstRetryMs" = "300"
    "Network/ReliableRetryIntervalMs" = "800"
    "Network/EarlyUnreliableAccept" = "1"
    "Network/EarlyNakAccept" = "1"
    "Network/EarlyNakHoldoffMs" = "300"
    "Network/EarlyNakReorderMs" = "0"
    "Network/LobbyDropKeepsMatch" = "1"
    "Network/AllyLockSurvivesStart" = "1"
    "SinglePlayer/HeadlightColor" = "Stock"
    "SinglePlayer/HeadlightBeam" = "Stock"
    "SinglePlayer/HeadlightReach" = "0"
    "SinglePlayer/HeadlightBrightness" = "1.00"
    "Graphics/Brightness" = "1.0"
    "SinglePlayer/PlayerPaint" = "stock"
}
foreach ($entry in $stockValueChecks.GetEnumerator()) {
    if (-not $playerValues.ContainsKey($entry.Key) -or
        $playerValues[$entry.Key] -cne $entry.Value) {
        $actual = if ($playerValues.ContainsKey($entry.Key)) {
            $playerValues[$entry.Key]
        } else {
            "<missing>"
        }
        throw "openshim.ini stock baseline mismatch: $($entry.Key) expected '$($entry.Value)', got '$actual'"
    }
}

# Lock the deliberate policy choices in both directions. This catches someone
# disabling a qualified fix as well as someone re-enabling an enhancement or a
# multiplayer-risk fix. Generic enabled-looking detection above remains the
# catch-all for newly added settings.
$shippingPolicyChecks = @{
    "SinglePlayer/VehicleGeometryContact" = "0"
    "SinglePlayer/MeshAccurateHits" = "0"
    "Display/MeshAccurateImpacts" = "0"
    "Display/FactionConstructionBlobs" = "0"
    "Display/FactionVfx" = "0"
    "Display/SatelliteTerrainStyle" = "0"
    "General/CustomBindsUi" = "1"
    "General/SettingsUi" = "1"
    "General/MapRefreshFixes" = "1"
    "General/MapListLetterJump" = "1"
    "General/MissionListWheelScroll" = "1"
    "General/MusicGlobalFocus" = "1"
    "General/OgreMaterialCollisionGuard" = "1"
    "General/EditorOverheadPlacementOrder" = "1"

    "Fixes/AiMultiProducerMakers" = "1"
    "Fixes/ApcAlliedTargetDeploy" = "1"
    "Fixes/OrdnanceEntityLeak" = "1"
    "Fixes/SplinterUndead" = "1"
    "Fixes/OwnedObjectReveal" = "1"
    "Fixes/HowitzerUndeployedRetaliation" = "1"
    "Fixes/PerceivedTeamTargeting" = "1"
    "Fixes/TugCargoPostLoad" = "1"
    "Fixes/ConstructorRemoteBuild" = "1"
    "Fixes/ConstructorRecycleStaleTarget" = "1"
    "Fixes/ConstructorBuildOrderFix" = "1"
    "Fixes/AIStrandedCredit" = "1"
    "Fixes/PreciseTimestep" = "1"
    "Fixes/AttackTaskLazyNearest" = "1"
    "Fixes/SoundBurstCoalesce" = "1"
    "Fixes/MusicSingleFill" = "1"
    "Fixes/MusicRefillCatchUp" = "1"
    "Fixes/StockLogThrottle" = "1"
    "Fixes/MagnetZeroRangeGuard" = "1"
    "Fixes/BriefingPageStride" = "1"
    "Features/BriefingPages" = "1"
    "Features/Database" = "1"
    "Features/SaveList" = "1"
    "Features/LobbyBriefing" = "1"
    "Fixes/SniperEjectAimFix" = "1"
    "Fixes/ScavengerNetProcessGuard" = "1"
    "Fixes/LuaFormationBinding" = "1"
    "Fixes/LuaGetIndependenceGuard" = "1"
    "Fixes/LuaApiGuards" = "1"
    "Fixes/LuaDeleteObjectInfo" = "1"
    "Fixes/LuaKickDeletePlayer" = "1"
    "Fixes/ArmoryPowerupTargeting" = "1"
    "Fixes/ObjectiveCapGuard" = "1"
    "Fixes/AnchorDragGuard" = "1"
    "Fixes/WeaponMineHeight" = "1"
    "Fixes/TerrainZoneTableGuard" = "1"
    "Fixes/TerrainHeightSampleGuard" = "1"
    "Fixes/NaNTransformGuard" = "1"
    "Fixes/OdfBlankNumberDefaults" = "1"
    "Fixes/RenderSyncVtableGuard" = "1"
    "Fixes/FailedMeshRetryLimit" = "1"
    "Fixes/GiveWeaponNilClearsSelected" = "1"
    "Fixes/BuildMenuTeamColorClamp" = "1"
    "Fixes/SniperKillCredit" = "1"
    "Fixes/HandleSequenceCheck" = "1"
    "Fixes/LuaSendLengthUnsigned" = "1"
    "Fixes/ObjectiveObjectsIterator" = "1"
    "Fixes/LuaApiStockFixes" = "1"
    "Fixes/MissionEndSync" = "1"
    "Fixes/DaywreckerArmoryCollision" = "1"
    "Fixes/InvitePassword" = "1"
    "Fixes/AsciiSavePrecision" = "1"
    "Fixes/SplinterSync" = "1"
    "Fixes/SplinterPayloadLocal" = "1"
    "Fixes/AnyNationToggle" = "1"
    "Fixes/HostLeave" = "1"
    "Fixes/SyncJoinDefaultOn" = "1"
    "Fixes/UnfocusedMouseRelease" = "1"
    "Fixes/RestoreCraftBounds" = "1"
    "Fixes/DynamicGeometryPieceReuse" = "1"
    "Fixes/DynamicGeometryFastSort" = "1"
    "Fixes/ThreadScheduling" = "1"
    "Fixes/ProducerScriptPredicates" = "1"
    "Fixes/VehicleListModScoping" = "1"
    "Fixes/CliMultiParameterOptions" = "1"
    "Fixes/DX11LegacyMaterialCompat" = "1"
    "Fixes/TerrainAtlasRectRepair" = "1"
    "Fixes/DX11ShaderlessDrawGuard" = "1"
    "Fixes/DX11LegacyMaterialAggressive" = "0"

    "DX11Enhanced/FXAA" = "0"
    "DX11Enhanced/EnhancedLightSelectionV2" = "0"
    "DX11Enhanced/SpecialRefraction" = "0"
    "DX11Enhanced/ScreenSpaceAO" = "0"
    "DX11Enhanced/ScreenSpaceAOStrength" = "1.0"
    "DX11Enhanced/ScreenSpaceAODirect" = "0.3"
    "DX11Enhanced/CinematicLook" = "0"
    "DX11Enhanced/CinematicLookStrength" = "1.0"
    "DX11Enhanced/CinematicSharpen" = "0.35"
    "DX11Enhanced/HdrPipeline" = "0"
    "DX11Enhanced/HdrBloomStrength" = "0.35"
    "Display/MultiplayerFlags" = "0"
    "Network/NetImprovements" = "1"
    "Network/GovernorTuning" = "OpenShim"
    "Network/ReliableSendBacklogFix" = "1"
    "Network/ReliableRetryAdaptToPing" = "1"
    "Network/LuaMapObjectHandles" = "1"
    "Graphics/D3D11DeviceLossRecovery" = "1"
    "Graphics/ShaderPrewarm" = "1"
    "Graphics/D3D11PrimaryMonitor" = "1"
    "Graphics/ResolutionListFilter" = "1"
    "Graphics/ResolutionDropdown" = "1"
    "Graphics/RenderProfile" = "Enhanced"
    "Network/LobbyReadouts" = "1"
    "Network/LobbyBanButton" = "0"
    "Network/LobbyTeamButtons" = "1"
    "Network/LobbyShowTeams" = "1"
    "Network/LobbyOpenShimMarkers" = "0"
    "Network/MpMatchModifiers" = "0"
    "Network/PreLobby" = "1"
    "Network/ForceIPv4Matchmaking" = "1"
    # Release channel (#1310): every player stays on the stable Workshop item unless they opt in.
    "Updater/Channel" = "stable"
    "Career/StatsTracking" = "0"
    "SinglePlayer/JumpSnipeCrouch" = "1"
    "SinglePlayer/AttackRevealPerceivedTeam" = "0"
    "SinglePlayer/SatelliteVisibilityFix" = "1"
    "SinglePlayer/PilotTeamRestore" = "1"
    "SinglePlayer/TurretAttackOrders" = "1"
    "SinglePlayer/DaywreckerDefence" = "0"
    "SinglePlayer/HowitzerAttackApproach" = "0"
    "SinglePlayer/LegacyCliffAvoidance" = "1"
    "SinglePlayer/MruGameplay" = "0"
    "SinglePlayer/DepotMultiUnitService" = "0"
    "Gameplay/ProducerRallyPoints" = "1"
    "Gameplay/AutoGroupNewUnits" = "0"
    "Gameplay/ExtendedUnitCap" = "0"
    "Gameplay/GroupMemberMenu" = "1"
    "Gameplay/GroupStrip" = "1"
    "Gameplay/RtsCommandPings" = "0"
    "Gameplay/RtsArtilleryRange" = "0"
    "Gameplay/RtsWeaponRange" = "0"
    "Gameplay/RtsRadarRange" = "0"
    "Gameplay/RtsMineRange" = "0"
    "Gameplay/RtsRangeLabels" = "0"
    "Gameplay/SatelliteAllUnitRanges" = "0"
    "Gameplay/RtsRemoteTarget" = "0"
    "Gameplay/RtsSmartCommandMenu" = "0"
    "Gameplay/RtsSmartRepairReload" = "0"
    "Gameplay/RtsAreaSelect" = "0"
    "Gameplay/RtsHold" = "0"
    "Gameplay/RtsQuickCommands" = "0"
    "Gameplay/RtsPersonOrders" = "0"
    "Gameplay/RtsGunTowerOrders" = "0"
    "Gameplay/RtsAmmoAlert" = "0"
    "Gameplay/RtsScrapFullAlert" = "0"
    "Gameplay/RtsBuildAtNav" = "0"
    "Gameplay/RtsBuildGhost" = "0"
    "Gameplay/RtsPendingBuildGhost" = "0"
    "Gameplay/RtsPowerRange" = "0"
    "Gameplay/RtsStrictPowerPlacement" = "0"
    "Gameplay/RtsWaypointLines" = "0"
    "Gameplay/RtsAttackMarks" = "0"
    "Gameplay/RtsRadarPings" = "0"
    "Gameplay/RtsProducerBadges" = "0"
    "Gameplay/RtsOrderQueue" = "0"
    "Gameplay/RtsBuildQueue" = "0"
    "Gameplay/UnitLoadouts" = "0"
    "Gameplay/RtsFollowCamera" = "0"
    # Diagnostic: unmasks FP exceptions on the main thread; never ship on.
    "Diagnostics/FpTrapLog" = "0"
    "Diagnostics/CrashMinidumps" = "1"
    "ODF/CrashValueGuards" = "1"
    "ODF/LegacySectionRemap" = "1"
}
foreach ($entry in $shippingPolicyChecks.GetEnumerator()) {
    if (-not $playerValues.ContainsKey($entry.Key) -or
        $playerValues[$entry.Key] -cne $entry.Value) {
        $actual = if ($playerValues.ContainsKey($entry.Key)) {
            $playerValues[$entry.Key]
        } else {
            "<missing>"
        }
        throw "openshim.ini shipping-policy mismatch: $($entry.Key) expected '$($entry.Value)', got '$actual'"
    }
}

Write-Host "player openshim.ini conservative shipping policy passed" -ForegroundColor Green

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vsroot = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsroot) { throw "Visual Studio with C++ tools not found" }

$vcvars = Join-Path $vsroot "VC\Auxiliary\Build\vcvars32.bat"
$exe = Join-Path $out "ini_writer_tests.exe"

cmd /c "`"$vcvars`" >nul && cl /nologo /std:c++17 /EHsc /W4 /WX /I `"$repo\include`" `"$repo\tests\ini_writer_tests.cpp`" `"$repo\src\patches\openshim_ini.cpp`" /Fe:`"$exe`" /Fo:`"$out\\`""
if ($LASTEXITCODE -ne 0) { throw "test build failed" }

& $exe
if ($LASTEXITCODE -ne 0) { throw "ini writer tests FAILED" }
Write-Host "ini writer tests passed" -ForegroundColor Green

# --- Preset migration tests (covers revision/migration framework) ---
$exe2 = Join-Path $out "openshim_preset_migration_tests.exe"
cmd /c "`"$vcvars`" >nul && cl /nologo /std:c++17 /EHsc /W4 /WX /I `"$repo\include`" `"$repo\tests\openshim_preset_migration_tests.cpp`" `"$repo\src\patches\openshim_ini.cpp`" `"$repo\src\patches\openshim_preset_migration.cpp`" bcrypt.lib /Fe:`"$exe2`" /Fo:`"$out\\`""
if ($LASTEXITCODE -ne 0) { throw "preset migration test build failed" }

& $exe2
if ($LASTEXITCODE -ne 0) { throw "preset migration tests FAILED" }
Write-Host "preset migration tests passed" -ForegroundColor Green
