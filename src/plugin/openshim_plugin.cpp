// openshim_plugin.cpp
// BZR Open Shim - the runtime, as a BZLoader plugin.
//
// This is what used to be the back half of dllmain.cpp. The patch worker and
// every subsystem it starts now live behind BZPlugin_Load rather than behind
// DLL_PROCESS_ATTACH, which is a strict improvement: none of it was ever
// loader-lock-safe, and it only ever ran on a thread spawned to escape that.
//
// Ownership rule that matters here: the plugin does NOT shut down its host.
// BZLoader owns the plugin lifecycle and calls BZPlugin_Shutdown; the plugin
// cleans itself up and returns. The bootstrap then tears down BZLoader, the
// real WinMM and the logger, in that order, which is why the plugin can still
// log its entire shutdown sequence.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#include "bzloader_plugin.h"
#include "openshim_bootstrap_api.h"
#include "openshim_plugin_bootstrap.h"
#include "openshim_sdk_provider.h"
#include "shim_log_sink.h"
#include "startup_backend_seam.h"

#include "bzr_hooks.h"
#include "render_profile_runtime.h"
#include "crash_logger.h"
#include "net_optimizer.h"
#include "bzrnet_instrumentation.h"
#include "patcher.h"
#include "hook_engine.h"
#include "shim_log.h"
#include "file_io_hooks.h"
#include "autosave.h"
#include "dx11_colorspace_diagnostic.h"
#include "d3d11_device_loss_recovery.h"
#include "d3d9_device_loss_guard.h"
#include "d3d11_fullscreen_toggle.h"
#include "d3d11_primary_monitor.h"
#include "resolution_list_filter.h"
#include "resolution_dropdown.h"
#include "selectlist_wheel.h"
#include "ui_controller.h"
#include "fullscreen_mode_choice.h"
#include "dxgi_flip_model.h"
#include "dx11_enhanced_fxaa.h"
#include "dx11_enhanced_refraction.h"
#include "dx11_ssao.h"
#include "dx11_soft_particles.h"
#include "dx11_enhanced_shadow_pcf.h"
#include "dx11_cinematic_look.h"
#include "dx11_brightness.h"
#include "dx11_hdr_pipeline.h"
#include "dx11_hdr_output.h"
#include "dx11_shared_depth.h"
#include "dx11_volumetric_fog.h"
#include "dx11_ssr.h"
#include "dx11_scene_depth.h"
#include "terrain_proxy.h"
#include "ogre_animation_profiler.h"
#include "native_cpu_sampler.h"
#include "perf_telemetry.h"
#include "discord_presence.h"
#include "soak_telemetry.h"
#include "game_state_broadcast.h"
#include "fp_trap_log.h"
#include "mode_stress_driver.h"
#include "music_rate_match.h"
#include "menu_narration.h"
#include "music_refill_catchup.h"
#include "music_restore_buffer_guard.h"
#include "audio_output.h"
#include "bzrnet_json_utf8_fix.h"
#include "startup_preflight.h"
#include "music_single_fill.h"
#include "p2p_reliable_send_fix.h"
#include "precise_timestep.h"
#include "armory_repair_pick.h"
#include "cheat_free_build_player_only.h"
#include "remote_building_health.h"
#include "satellite_terrain_style.h"
#include "camera_shake.h"
#include "remote_object_smoothing.h"
#include "mouse_every_frame.h"
#include "thread_scheduling.h"
#include "frame_limiter.h"
#include "pilot_fp_animation_trace.h"
#include "walker_cockpit_trace.h"
#include "openshim_sdk_v2.h"
#include "openshim_asset_sync.h"
#include "upload_wrapper_ship.h"
#include "d3d_compile_cache.h"
#include "openshim_updater.h"
#include "gog_workshop_download.h"
#include "render_profile_runtime.h"
#include "ui_performance.h"
#include "ui_performance_hooks.h"
#include "ui_file_scan_hooks.h"
#include "lua_formation_fix_install.h"
#include "lua_getindependence_guard_install.h"
#include "objective_cap_guard_install.h"
#include "handle_sequence_check_install.h"
#include "boot_stall_log.h"
#include "anchor_drag_guard_install.h"
#include "weapon_mine_height_install.h"
#include "legacy_cliff_avoidance_install.h"
#include "objective_marker_guard_install.h"
#include "terrain_zone_guard_install.h"
#include "nan_transform_guard_install.h"
#include "odf_blank_number.h"
#include "odf_unused_labels.h"
#include "render_sync_guard_install.h"
#include "failed_mesh_retry_install.h"
#include "give_weapon_selected_guard_install.h"
#include "follow_task_weapon_guard_install.h"
#include "hunt_slot_guard_install.h"
#include "galaxy_resend_guard_install.h"
#include "path_spawn_load_init_install.h"
#include "ai_order_guards_install.h"
#include "build_menu_team_color_install.h"
#include "sniper_kill_credit_install.h"
#include "lua_send_length_install.h"
#include "objective_objects_fix_install.h"
#include "lua_api_fixes_install.h"
#include "lua_api_guards_install.h"
#include "mp_mission_end_sync_install.h"
#include "private_chat_bounds.h"
#include "os_version_handshake.h"
#include "mp_loading_screen.h"
#include "mp_splinter_sync_install.h"
#include "mp_host_leave_install.h"
#include "mp_invite_password_install.h"
#include "steam_tunnel_join.h"
#include "mp_daywrecker_armory_collision_install.h"
#include "splinter_payload_local_install.h"
#include "lua_handle_sync_install.h"
#include "mp_faction_restrict.h"
#include "mp_any_nation.h"
#include "mp_match_modifiers.h"
#include "mp_ready_diagnostic.h"
#include "BZROpenShim.h"
#include "openshim_sdk_provider.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <process.h>
#include <atomic>
#include <cstdio>
#include <exception>

static constexpr uint32_t SHIM_VERSION = 5;
static uintptr_t g_PatchThread = 0;

// One stage of the patch thread under its own exception barrier. A C++
// exception escaping the thread is std::terminate, which takes the game down
// at launch with nothing in the log to say why. The stages below are
// independent installers that each check their own preconditions, so a stage
// that throws (a library error in an initializer, a malformed config file it
// parses) is logged by name and the later stages still run. SEH faults are
// not C++ exceptions and stay with the crash logger.
template <typename Fn>
static void RunPatchStage(const char* stage, Fn&& fn)
{
    try
    {
        fn();
    }
    catch (const std::exception& e)
    {
        BZROpenShim::LogShimA(BZROpenShim::LogLevel::Error, "plugin",
            "Patch stage %s threw %s; later stages continue", stage, e.what());
    }
    catch (...)
    {
        BZROpenShim::LogShimA(BZROpenShim::LogLevel::Error, "plugin",
            "Patch stage %s threw a non-standard exception; later stages continue", stage);
    }
}
#define PATCH_STAGE(call) RunPatchStage(#call, [&] { call; })

static unsigned __stdcall PatchThreadProc(void*)
{
    // The [BUILD] line names the binary that actually loaded (dev builds
    // often share the release FileVersion, so Run-BZRModeStress.ps1 pairs
    // it with a hash of plugins\openshim.dll). It runs here, on the worker,
    // because GetOpenShimBuildVersionTag queries the version resource --
    // measured at 2.15 s of the 2026-12-12 co-op session's boot, on the
    // loader thread between the "runtime loaded" line and this one (#20).
    {
        const ULONGLONG tagStart = GetTickCount64();
        const char* version = BZROpenShim::GetOpenShimBuildVersionTag();
        const ULONGLONG tagMs = GetTickCount64() - tagStart;
        char modulePath[MAX_PATH] = {};
        HMODULE self = nullptr;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCSTR>(&PatchThreadProc), &self) && self)
            GetModuleFileNameA(self, modulePath, MAX_PATH);
        BZROpenShim::LogShimA(BZROpenShim::LogLevel::Info, "plugin",
                              "[BUILD] OpenShim version=\"%s\" module=%s",
                              version, modulePath[0] ? modulePath : "<unknown>");
        if (tagMs > 50)
            BZROpenShim::LogShimA(BZROpenShim::LogLevel::Info, "plugin",
                                  "[BUILD] version-tag query took %llu ms (worker thread)", tagMs);
    }
    // Four-client cold starts can parse Modable before RunPatcher finishes.
    // Arm the import-only bootstrap first; no Ogre resource API is called
    // until the game itself initialises a resource group outside loader lock.
    PATCH_STAGE(BZROpenShim::StartBootStallLog());
    PATCH_STAGE(BZROpenShim::RenderProfiles::InstallEnhancedResourceBootstrap());
    PATCH_STAGE(BZROpenShim::UiPerf::Initialize());
    // Keeps the Enhanced renderer resources and UI tiles in step with the
    // Workshop item this build was updated from; runs on its own worker.
    PATCH_STAGE(BZROpenShim::StartOpenShimAssetSync());
    // Hands a newer Linux log-upload wrapper to the one that launched the
    // game; does nothing unless a wrapper did (#1647).
    PATCH_STAGE(BZROpenShim::ShipUploadWrapper());
    BZROpenShim::LogShimA(BZROpenShim::LogLevel::Info, "plugin", "Patch thread started");
    // Early pre-flight diagnostics: __COMPAT_LAYER check, loaded overlay
    // telemetry, and Ogre.cfg / RenderSystem DLL verification (#1079).
    PATCH_STAGE(BZROpenShim::InitializeStartupPreflight());
    // BZLoader is emphatically not started from here any more. The loader owns
    // this module's lifecycle -- it is what called BZPlugin_Load to get us
    // running -- so a call back up into it would invert the dependency graph.
    // The bootstrap starts the loader; the loader starts us.
    // Start renderer diagnostics/features immediately so their workers can
    // observe Ogre/D3D11 module creation before the renderer creates devices,
    // swapchains, entities, or begins normal animation submission.
    PATCH_STAGE(BZROpenShim::InitializePilotFpAnimationTrace());
    PATCH_STAGE(BZROpenShim::InitializeWalkerCockpitTrace());
    PATCH_STAGE(BZROpenShim::InitializeOgreAnimationProfiler());
    PATCH_STAGE(BZROpenShim::InitializeDx11ColorSpaceDiagnostic());
    PATCH_STAGE(BZROpenShim::InitializeD3D11DeviceLossRecovery());
    PATCH_STAGE(BZROpenShim::InitializeD3D9DeviceLossGuard());
    PATCH_STAGE(BZROpenShim::InitializeD3D11PrimaryMonitor());
    PATCH_STAGE(BZROpenShim::InitializeD3D11FullscreenToggle());
    // Opt-in; hooks the shared DXGI factory vtable before Ogre makes its
    // render window, so it must arm here rather than wait for the renderer.
    PATCH_STAGE(BZROpenShim::InitializeDxgiFlipModel());
    PATCH_STAGE(BZROpenShim::InitializeDx11EnhancedFxaa());
    // Opt-in; reads its switch only. Its scene listener arms later from the
    // world render-queue hook on the render thread.
    PATCH_STAGE(BZROpenShim::InitializeDx11EnhancedRefraction());
    // Opt-in last-frame SSAO; reads its settings only. Its scene listener
    // arms later from the world render-queue hook on the render thread.
    PATCH_STAGE(BZROpenShim::InitializeDx11Ssao());
    PATCH_STAGE(BZROpenShim::InitializeDx11SoftParticles());
    PATCH_STAGE(BZROpenShim::InitializeDx11EnhancedShadowPcf());
    // Opt-in cinematic look post pass; reads its settings only. Its scene
    // listener arms later from the world render-queue hook.
    PATCH_STAGE(BZROpenShim::InitializeDx11CinematicLook());
    // [Graphics] Brightness post pass; reads its setting only and does
    // nothing at the default 1.0. Its scene listener arms later.
    PATCH_STAGE(BZROpenShim::InitializeDx11Brightness());
    PATCH_STAGE(BZROpenShim::InitializeDx11HdrPipeline());
    PATCH_STAGE(BZROpenShim::InitializeDx11VolumetricFog());
    PATCH_STAGE(BZROpenShim::InitializeDx11Ssr());
    // Phase A depth qualification: observation only, and off unless asked
    // for. Starts after the FXAA path so that when both are enabled the
    // creation-hook chain runs FXAA first, mirroring the shutdown order.
    PATCH_STAGE(BZROpenShim::InitializeDx11SceneDepth());
    PATCH_STAGE(BZROpenShim::InstallCrashLogger());
    PATCH_STAGE(BZROpenShim::InitializeNetworkOptimizer());

    // Galaxy.dll sends its queued messages through a connection pointer it never
    // checks; when the local Galaxy helper hangs up right after accepting, the
    // game crashed at startup. Must be in place before the game starts Galaxy.
    PATCH_STAGE(BZROpenShim::GalaxyResend::InstallGalaxyResendGuardIfPossible());
    // Install BZRNet observation after the optimizer so it can chain through
    // the optimizer's existing IAT targets without changing network behavior.
    PATCH_STAGE(BZROpenShim::InitializeBzrNetInstrumentation());
    PATCH_STAGE(BZROpenShim::RunPatcher(SHIM_VERSION));
    // Ping-adaptive reliable retry waits; needs the patches.json resolves, so after RunPatcher.
    PATCH_STAGE(BZROpenShim::Hooks::InitializeP2PAdaptiveRetry());
    // Client re-clamp of the host's send interval (net.ini NetMinSendIntervalMs);
    // needs the resolves and the optimizer's config, so after both.
    PATCH_STAGE(BZROpenShim::InstallSendIntervalReclampIfPossible());

    // Multiplayer starting-vehicle list faction policy. Installs after the
    // patcher so scripts/patches.json resolves are loaded; the hook itself is
    // inert until [Network] StockFactionsOnly is turned on, and the loader it
    // intercepts only runs when a multiplayer screen builds its vehicle list.
    PATCH_STAGE(BZROpenShim::MpFactionRestrict::InstallMpFactionRestrictIfPossible());

    // Any Nation lobby toggle (1.5 parity). Rides on the vehicle-list hook above:
    // host button, a separate "anyNation" lobby key, client-side list rebuild.
    // [Fixes] AnyNationToggle = 0 installs nothing.
    PATCH_STAGE(BZROpenShim::AnyNation::InstallAnyNationToggleIfPossible());

    // Host-set MP scrap / damage multipliers (#1107): four scrap sites and the
    // damage scale, synced through the same lobby-data hooks as Any Nation.
    // Stock unless the host picks other values and every peer runs this build.
    PATCH_STAGE(BZROpenShim::MatchModifiers::InstallMatchModifiersIfPossible());

    // Shorter options-screen resolution list. Needs the patches.json
    // resolves, so it runs after the patcher; the options screen is built
    // long after this.
    PATCH_STAGE(BZROpenShim::InitializeResolutionListFilter());

    // Dropdown for the options-screen resolution row; hooks the same screen
    // ctor after the filter above has trimmed the list it reads.
    PATCH_STAGE(BZROpenShim::InitializeResolutionDropdown());

    // Mouse wheel scrolls the hovered shell list (IA, custom campaign...).
    // Writes one cUI_Selectlist vtable slot; needs the patches.json resolves.
    PATCH_STAGE(BZROpenShim::InitializeSelectlistWheel());

    // Opt-in XInput controller navigation for shell, pause, lobby, and
    // OpenShim UI screens (#1229). Off by default ([General] ControllerUi=0).
    PATCH_STAGE(BZROpenShim::InitializeUiController());

    // Full Screen row: Windowed / Fullscreen / Borderless on DX11. Redirects
    // two call sites on the same options screen (not the ctor entry).
    PATCH_STAGE(BZROpenShim::InitializeFullscreenModeChoice());

    // Lua Send/Receive carries a Handle as the object's network id, which
    // map-authored objects (geysers, beacons) never get, so receivers see nil.
    // Two call sites in the Lua handle pack/unpack routines are rewritten to
    // fall back to a label-derived id. Signature-gated and fail-closed;
    // [Network] LuaMapObjectHandles = 0 leaves the engine untouched.
    PATCH_STAGE(BZROpenShim::LuaHandleSync::InstallLuaHandleSyncIfPossible());

    // Stock Lua Formation(me, him, priority) is a copy of the Recycle binding and
    // reads the leader as an integer. Swaps the registration row for a repaired
    // binding. Byte-guarded and fail-closed; [Fixes] LuaFormationBinding = 0 leaves
    // the engine untouched.
    PATCH_STAGE(BZROpenShim::LuaFormation::InstallLuaFormationFixIfPossible());

    // Stock Lua GetIndependence reads [aiProcess+0x18] after a null test only, and
    // faults when a mission Load() callback calls it before PostLoadAll has
    // replaced the save placeholder. Swaps the registration row for a binding that
    // answers 0 for a process that is not a real object. Byte-guarded and
    // fail-closed; [Fixes] LuaGetIndependenceGuard = 0 leaves the engine untouched.
    PATCH_STAGE(BZROpenShim::LuaGetIndependence::InstallLuaGetIndependenceGuardIfPossible());

    // The objective list holds 10 entries and stock Add writes the 11th past the
    // array. Inline-detours Add so a full list drops its oldest entry (through
    // the engine's own Remove) first. Byte-guarded and fail-closed;
    // [Fixes] ObjectiveCapGuard = 0 leaves the engine untouched.
    PATCH_STAGE(BZROpenShim::ObjectiveCap::InstallObjectiveCapGuardIfPossible());

    // The marker list (SetObjectiveOn) has the same fault: the 33rd marker
    // overwrites the list's own count. Same switch.
    PATCH_STAGE(BZROpenShim::ObjectiveMarker::InstallObjectiveMarkerGuardIfPossible());

    // GiveWeapon(h, nil, slot) left the slot's selected bit set on every craft
    // but the player's, and readers of the selected mask then dereference the
    // empty slot; its slot test also never rejected 5 or more. The nil arm now
    // clears the bit through Carrier::SetSelected and slots outside 0..4 are
    // refused. Byte-guarded and fail-closed; [Fixes] GiveWeaponNilClearsSelected
    // = 0 leaves the engine untouched.
    PATCH_STAGE(BZROpenShim::GiveWeaponSelected::InstallGiveWeaponSelectedGuardIfPossible());

    // FollowTask's close-follow fire block read the task's weapon with no null
    // check; a follower with no weapon in its mask slots crashed (#1648). The
    // block now takes its own "no fire" exit. Crash-only, byte-guarded, always on.
    PATCH_STAGE(BZROpenShim::FollowTaskWeapon::InstallFollowTaskWeaponGuardIfPossible());

    // A hunting unit asked a destroyed object left in a team slot for its
    // position (pure virtual call). The slot is cleared first. Crash-only, byte-guarded, always on.
    PATCH_STAGE(BZROpenShim::HuntSlotGuard::InstallHuntSlotGuardIfPossible());

    // A savegame load recreated PathSpawn with leftover heap memory as its
    // state, items and item count, and Execute then looped past the item array
    // (#1738). They now start at zero. Byte-guarded, always on.
    PATCH_STAGE(BZROpenShim::PathSpawnLoad::InstallPathSpawnLoadInitIfPossible());

    // A turret read the AI task of the group leader it follows when that one had
    // none, and the Armory took launch orders without a place. Crash-only, byte-guarded, always on.
    PATCH_STAGE(BZROpenShim::AiOrderGuards::InstallAiOrderGuardsIfPossible());

    // The build menu indexed its 3-entry team colour array with a team clamped
    // to 0..3, so team 3+ drew in the stack cookie's colour. Clamp max becomes 2.
    // Byte-guarded; [Fixes] BuildMenuTeamColorClamp = 0 leaves it stock.
    PATCH_STAGE(BZROpenShim::BuildMenuTeamColor::InstallBuildMenuTeamColorIfPossible());
    // Object handles keep 20 sequence bits; past ~1M creations new objects get
    // handles the engine cannot resolve. Read-only: binds the byte-guarded
    // counter so the frame callback can warn at 90% and at exhaustion.
    // [Fixes] HandleSequenceCheck = 0 leaves it off.
    PATCH_STAGE(BZROpenShim::HandleSequence::InstallHandleSequenceCheckIfPossible());

    // AnchorRocket drag on a stationary or near-stationary target with a
    // negative (custom ODF) drag divides by ~0 and writes NaN into its velocity
    // or spin; a negative drag also boosts without bound. Two byte-guarded
    // compare sites go through a guarded decision; [Fixes] AnchorDragGuard = 0
    // leaves the engine untouched.
    PATCH_STAGE(BZROpenShim::AnchorDrag::InstallAnchorDragGuardIfPossible());

    // weaponmine heightScale weighted a ground axis instead of height (#1570);
    // single player only. [Fixes] WeaponMineHeight = 0 leaves it stock.
    PATCH_STAGE(BZROpenShim::WeaponMineHeight::InstallWeaponMineHeightIfPossible());

    // Large units jam in narrow canyons that 1.4 let them through (#1569).
    // [SinglePlayer] LegacyCliffAvoidance, default on; stock in network games.
    PATCH_STAGE(BZROpenShim::LegacyCliff::InstallLegacyCliffAvoidanceIfPossible());

    // The terrain zone-table build writes a TRN area outside -24..103 zones past
    // its tables, and the height sampler then trusts whatever pointer it finds.
    // Byte-guarded and fail-closed; [Fixes] TerrainZoneTableGuard = 0 and
    // [Fixes] TerrainHeightSampleGuard = 0 leave each function untouched.
    PATCH_STAGE(BZROpenShim::TerrainZones::InstallTerrainZoneTableGuardIfPossible());
    PATCH_STAGE(BZROpenShim::TerrainZones::InstallTerrainHeightSampleGuardIfPossible());

    // Lua Send strings and tables longer than 127 entries crash every receiver:
    // the packet decoders sign-extend the length byte. Two decoder loads become
    // movzx and the encoders refuse lengths above 255. Byte-guarded and
    // fail-closed; [Fixes] LuaSendLengthUnsigned = 0 leaves the engine untouched.
    PATCH_STAGE(BZROpenShim::LuaSendLength::InstallLuaSendLengthFixIfPossible());

    // Stock Lua ObjectiveObjects() never advances its index: it returns the
    // first objective forever (or spins on a skipped slot). The step body is
    // rewritten in place to walk the list top down. Byte-guarded and fail-closed;
    // [Fixes] ObjectiveObjectsIterator = 0 leaves the engine untouched.
    PATCH_STAGE(BZROpenShim::ObjectiveObjectsFix::InstallObjectiveObjectsFixIfPossible());

    // Four stock Lua API defects: null-padded strings in GetWeaponClass/GetBase/
    // GetPilotClass, HoppedOutOf returning 0 instead of 1, MAT_3D.__newindex
    // checking stack index 2 instead of 3 for right/up/front/posit, and
    // GetPlayerHandle(team) reading the unpopulated Team::slots[0]. Each fix is
    // byte-guarded and fail-closed; [Fixes] LuaApiStockFixes = 0 disables them.
    PATCH_STAGE(BZROpenShim::LuaApiFixes::InstallLuaApiFixesIfPossible());

    // Stock Lua functions pass bad team numbers, missing names and wrong-class
    // objects to native code that does not check them. Byte-guarded and
    // fail-closed; [Fixes] LuaApiGuards = 0 leaves the engine untouched.
    PATCH_STAGE(BZROpenShim::LuaApiGuards::InstallLuaApiGuardsIfPossible());

    // Stock multiplayer carries no mission-end message: when only the host's
    // script calls SucceedMission/FailMission, guests run on forever. The host
    // broadcasts a small "ME" packet from AiMission::End and guests apply it
    // through the same End. Byte-guarded and fail-closed (both detours or
    // neither); [Fixes] MissionEndSync = 0 leaves the engine untouched.
    PATCH_STAGE(BZROpenShim::MissionEndSync::InstallMissionEndSyncIfPossible());

    // Stock formats a received ally or whisper chat line into a 100-byte stack
    // buffer with no limit, so a long line ends the game. Byte-guarded and
    // fail-closed; always on.
    PATCH_STAGE(BZROpenShim::PrivateChatBounds::InstallPrivateChatBoundsIfPossible());

    // Every OpenShim peer announces its build in an "OV" message through the
    // same dispatcher, so all-OpenShim features can tell when every player
    // runs the same OpenShim version. Stock peers drop the tag silently.
    // Fail-closed; OPENSHIM_DISABLE_OS_VERSION_HANDSHAKE turns it off.
    PATCH_STAGE(BZROpenShim::OsVersionHandshake::InstallOsVersionHandshakeIfPossible());
    PATCH_STAGE(BZROpenShim::MpLoadingScreen::InstallMpLoadingScreenIfPossible());

    // A thrown Splinter deploys independently on every peer and nothing
    // carries its death. The launcher broadcasts the deploy position and any
    // peer broadcasts a damage kill, through the shared Net::Receive
    // dispatcher. Byte-guarded and fail-closed; [Fixes] SplinterSync = 0
    // leaves the engine untouched.
    PATCH_STAGE(BZROpenShim::SplinterSync::InstallSplinterSyncIfPossible());

    // When the host leaves, stock deletes every object it owned (all the AI in
    // co-op) and, with two players, puts the survivor on Game Over. Keeps the
    // objects, runs the skipped ownership takeover on the new host and hides a
    // lone-player Game Over caused by the leave. Byte-guarded and all-or-
    // nothing; [Fixes] HostLeave = 0 leaves the engine untouched.
    PATCH_STAGE(BZROpenShim::HostLeave::InstallHostLeaveIfPossible());

    // Stock hosts never put the lobby password into Steam invites, so an
    // invited friend's join to a passworded lobby is refused. Copies the
    // password into the invite field at lobby creation; byte-guarded and fail-closed;
    // [Fixes] InvitePassword = 0 leaves the engine untouched.
    PATCH_STAGE(BZROpenShim::InvitePassword::InstallInvitePasswordIfPossible());
    // Steam invite / Join Game onto a host bridge (docs/STEAM_TUNNEL.md).
    PATCH_STAGE(BZROpenShim::SteamTunnelJoin::InstallSteamTunnelJoinIfPossible());

    // A remote Daywrecker copy has no launcher recorded, so one spawned inside
    // the Armory detonates on it. Exempts an Armory collision for an ownerless
    // in-flight bomb; byte-guarded and fail-closed;
    // [Fixes] DaywreckerArmoryCollision = 0 leaves the engine untouched.
    PATCH_STAGE(BZROpenShim::DaywreckerArmory::InstallDaywreckerArmoryCollisionIfPossible());

    // A splinter's payload is built on every peer with source = that peer and
    // never sent, but a SprayBomb or BounceBomb payload resends itself at its
    // first bounce and a Popper payload sends its child, from every peer, so a
    // splinter whose payload is a splinter multiplies per peer. In a network
    // game the payload build call in SprayBuilding::Simulate records each
    // payload SprayBomb, BounceBomb or Popper (the mission-teardown ordnance
    // cleanup clears the records, the SprayBomb destructor slot drops one as a
    // backstop). The Net_GetMyPlayerID calls in SprayBomb::Hit and
    // BounceBomb::Hit report a non-matching id for recorded payloads only, and
    // a recorded Popper's child is built with bSend = 0; the launcher's own
    // thrown bomb keeps its stock resync. Byte-guarded, all eight patches or
    // none; [Fixes] SplinterPayloadLocal = 0 leaves the engine untouched.
    PATCH_STAGE(BZROpenShim::SplinterPayloadLocal::InstallSplinterPayloadLocalIfPossible());

    // Explains a "Not Ready" multiplayer entry on the main menu. Read-only: it
    // reproduces the shell's own readiness decision from the same globals and
    // logs which term failed, because the stock UI has no way to say. Its own
    // worker waits for platform init, so ordering here is not significant.
    PATCH_STAGE(BZROpenShim::InitializeMpReadyDiagnostic());

    // Shell profiler detours must not touch SteamStub-managed executable pages
    // before platform detection and code settlement. UiPerfHooks installs them
    // immediately on GOG and defers Steam's writes until a live MainScreen is
    // observed on the UI thread. File-scan hooks follow so trigger-file access
    // is suppressed without classifying startup work as a menu transition.
    PATCH_STAGE(BZROpenShim::UiPerfHooks::Install());
    PATCH_STAGE(BZROpenShim::UiFileScan::Install());

    // Renderer-profile ownership (backend observation, scheme-policy takeover,
    // capability reporting) initializes after the compatibility gate so the
    // takeover's address-dependent install sees the final gate verdict; its
    // backend-observation thread still watches the render-system modules load
    // well before the first mission.
    PATCH_STAGE(BZROpenShim::RenderProfiles::InitializeOgreRenderProfiles());

    // Phase 2 is safe to ask to initialize on every build: it is dormant by
    // default and independently verifies exact executable/Ogre hashes before
    // it resolves addresses or installs either terrain hook, so it does not
    // need the version gate below.
    PATCH_STAGE(BZROpenShim::InitializeTerrainProxyPhase2());

    // AutoSave stacks its main-thread update hook after the normal patch set so
    // it chains whichever world-update target (stock or OpenShim) is active.
    // Its addresses are patches.json rows; it stands down itself when they do
    // not bind on this build.
    RunPatchStage("BZROpenShim::InitializeAutoSave()", [] {
        if (!BZROpenShim::InitializeAutoSave())
        {
            BZROpenShim::LogShimA(
                BZROpenShim::LogLevel::Warn,
                "dllmain",
                "Engine-level AutoSave initialization failed; normal manual saves remain available");
        }
    });

    // The sampling CPU profiler starts last so its first thread enumeration
    // sees the shim's own workers already running: they are threads of this
    // process and their cost has to be visible in the capture rather than
    // hidden from it. It is dormant unless OPENSHIM_PROFILE_NATIVE_CPU or
    // [Diagnostics] HitchLog asks for it.
    // Frame-hitch and address-space telemetry. Starts before the sampler so
    // a sampled run always has frame boundaries recorded beside it. Dormant
    // unless OPENSHIM_PERF_TELEMETRY, OPENSHIM_PROFILE_NATIVE_CPU or
    // [Diagnostics] PerfTelemetry / HitchLog asks.
    PATCH_STAGE(BZROpenShim::InitializePerfTelemetry());
    // Opt-in Discord Rich Presence ([Discord] Enabled, default off). Dormant
    // without a valid application id; publishes only, never blocks the game.
    PATCH_STAGE(BZROpenShim::InitializeDiscordPresence());
    // Opt-in soak telemetry ([Diagnostics] SoakTelemetry): GPU-stall
    // watchdog, heartbeat and lighting-change lines. Dormant unless asked.
    PATCH_STAGE(BZROpenShim::InitializeSoakTelemetry());
    // Opt-in floating-point trap logger ([Diagnostics] FpTrapLog): records
    // where the main thread produces NaN/inf. Installs nothing unless asked.
    PATCH_STAGE(BZROpenShim::InitializeFpTrapLog());
    // Release-qualification mode-transition stress driver. Dormant unless
    // OPENSHIM_MODE_STRESS_PLAN names a plan file.
    PATCH_STAGE(BZROpenShim::InitializeModeStressDriver());
    // Opt-in QPC-precise simulation step ([Experimental] PreciseTimestep).
    PATCH_STAGE(BZROpenShim::InitializePreciseTimestep());
    // Guest RKIT repair pick of allied damaged buildings (always on, fail closed).
    PATCH_STAGE(BZROpenShim::InitializeArmoryRepairPick());
    // bzfree is free for the player's team only (always on, fail closed).
    PATCH_STAGE(BZROpenShim::InitializeCheatFreeBuildPlayerOnly());
    // Current health of buildings another machine owns (always on, fail closed).
    PATCH_STAGE(BZROpenShim::InitializeRemoteBuildingHealth());
    // Satellite terrain look ([Display] SatelliteTerrainStyle, default stock;
    // installs only when asked, fail closed).
    PATCH_STAGE(BZROpenShim::SatelliteTerrain::Initialize());
    // Camera shake comfort setting ([Display] CameraShake, default Stock;
    // installs only when asked, fail closed).
    PATCH_STAGE(BZROpenShim::CameraShake::Initialize());
    PATCH_STAGE(BZROpenShim::InitializeRemoteObjectSmoothing());

    // Repairs a NaN/infinite object transform or motion at GameObject::Simulate.
    // Must follow InitializeRemoteObjectSmoothing: it chains over that entry
    // detour. Byte-guarded and fail-closed; [Fixes] NaNTransformGuard = 0 leaves
    // the engine untouched.
    PATCH_STAGE(BZROpenShim::NanTransform::InstallNanTransformGuardIfPossible());
    // A numeric ODF key that is present but blank gives the caller's default
    // instead of uninitialized memory. [Fixes] OdfBlankNumberDefaults = 0
    // leaves the readers stock.
    PATCH_STAGE(BZROpenShim::OdfBlankNumber::InstallOdfBlankNumberDefaults());
    PATCH_STAGE(BZROpenShim::OdfUnusedLabels::InstallOdfUnusedLabelDiag());
    // Skips the render-node sync (call 0x004DB498 -> FUN_00680BD0) for an object
    // whose Ogre Entity or SceneNode is already destroyed, instead of calling
    // through its dead vtable. Byte-guarded and fail-closed; [Fixes]
    // RenderSyncVtableGuard = 0 leaves the call untouched.
    PATCH_STAGE(BZROpenShim::RenderSyncGuard::InstallRenderSyncGuardIfPossible());
    // Retries a mesh that failed to load (call 0x00680C3E in the render-node
    // sync -> FUN_0067F480) at most every 5 s instead of every frame.
    // Byte-guarded and fail-closed; [Fixes] FailedMeshRetryLimit = 0 leaves
    // the call untouched.
    PATCH_STAGE(BZROpenShim::FailedMeshRetry::InstallFailedMeshRetryLimitIfPossible());
    // Scores a snipe on a craft this machine owns (SniperShell::Hit IsLocal
    // call redirect, network games only). Byte-guarded and fail-closed;
    // [Fixes] SniperKillCredit = 0 leaves the engine untouched.
    PATCH_STAGE(BZROpenShim::SniperKillCredit::InstallSniperKillCreditIfPossible());
    // Opt-in per-frame mouse look ([Experimental] MouseEveryFrame).
    PATCH_STAGE(BZROpenShim::InitializeMouseEveryFrame());
    // MMCSS + power-throttling opt-out ([Fixes] ThreadScheduling). After perf
    // telemetry so its renderOneFrame import hook chains telemetry's.
    PATCH_STAGE(BZROpenShim::InitializeThreadScheduling());
    // Optional frame-rate cap ([Graphics] FrameLimit, default off). Last of the
    // renderOneFrame import hooks, so it wraps the others and its wait falls
    // outside what perf telemetry times as the frame's render.
    PATCH_STAGE(BZROpenShim::InitializeFrameLimiter());
    // Skip the redundant first decode at music track start ([Fixes] MusicSingleFill).
    PATCH_STAGE(BZROpenShim::InitializeMusicSingleFill());
    // Refill every music chunk playback has passed ([Fixes] MusicRefillCatchUp).
    PATCH_STAGE(BZROpenShim::InitializeMusicRefillCatchUp());
    // Bound DirectSound RestoreBuffer retries so unplugged audio devices cannot hang the music lock (#1068).
    PATCH_STAGE(BZROpenShim::InitializeMusicRestoreBufferGuard());
    // Convert the soundtrack to the output mix rate ([Fixes] MusicRateMatch, default off).
    PATCH_STAGE(BZROpenShim::InitializeMusicRateMatch());
    // Master volume and mono downmix ([Audio] MasterVolume / MonoAudio, #1479).
    // Attaches to DirectSound only when either is away from its default.
    PATCH_STAGE(BZROpenShim::InitializeAudioOutput());
    // Keep UTF-8 profile names intact in BZRNet JSON serialization (#1077).
    PATCH_STAGE(BZROpenShim::InitializeBzrNetJsonUtf8Fix());
    PATCH_STAGE(BZROpenShim::InitializeNativeCpuSampler());

    BZROpenShim::LogShimA(BZROpenShim::LogLevel::Info, "dllmain", "Patch thread exiting");
    return 0;
}

namespace BZROpenShim
{
    static bool g_PatchingComplete = false;
    static uint32_t g_AppliedPatches = 0;
    static bool g_CompatibleVersion = false;

    // The runtime's own view of its state. winmm.dll exports the same names
    // and forwards to these through the SDK provider table, so an external
    // caller sees one answer whichever module it asked.
    BZRO_API uint32_t GetShimVersion() { return SHIM_VERSION; }
    BZRO_API bool IsCompatibleGameVersion() { return g_CompatibleVersion; }
    BZRO_API bool IsPatchingComplete() { return g_PatchingComplete; }
    BZRO_API uint32_t GetAppliedPatchCount() { return g_AppliedPatches; }

    void SetPatchingComplete(bool complete)
    {
        const bool changed = g_PatchingComplete != complete;
        g_PatchingComplete = complete;
        if (changed)
        {
            PublishOpenShimEvent(OpenShimEventType::PatchingCompleted,
                                 complete ? 1u : 0u,
                                 g_AppliedPatches,
                                 complete ? "OpenShim patching completed" : "OpenShim patching reset");
        }
    }

    void SetAppliedPatchCount(uint32_t count) { g_AppliedPatches = count; }

    void SetCompatibleVersion(bool compatible)
    {
        const bool changed = g_CompatibleVersion != compatible;
        g_CompatibleVersion = compatible;
        if (changed)
        {
            PublishOpenShimEvent(OpenShimEventType::CompatibilityChanged,
                                 compatible ? 1u : 0u,
                                 SHIM_VERSION,
                                 compatible ? "Compatible game build" : "Unsupported game build");
        }
    }

    void RuntimeShutdown()
    {
        if (g_PatchThread)
        {
            BZROpenShim::SignalPatcherShutdown();
            // The patch thread polls the shutdown flag inside every retry
            // loop, so it leaves on its own within one poll interval of the
            // signal; the two seconds are only when to say it has not. Every
            // Shutdown* below tears down what that thread installs, so giving
            // up and proceeding was a use-after-teardown, not a timeout. This
            // runs on the host's normal thread (BZLoader_Shutdown), never
            // under the loader lock, so an unbounded wait cannot deadlock.
            HANDLE patchThread = reinterpret_cast<HANDLE>(g_PatchThread);
            DWORD wait = WaitForSingleObject(patchThread, 2000);
            if (wait == WAIT_TIMEOUT)
            {
                BZROpenShim::LogShimA(BZROpenShim::LogLevel::Warn, "plugin",
                                      "Patch thread still running 2 s after the shutdown signal; "
                                      "waiting for it before tearing down");
                wait = WaitForSingleObject(patchThread, INFINITE);
            }
            if (wait != WAIT_OBJECT_0)
            {
                BZROpenShim::LogShimA(BZROpenShim::LogLevel::Error, "plugin",
                                      "Patch thread join failed (wait=%lu err=%lu); tearing down anyway",
                                      wait, GetLastError());
            }
            CloseHandle(patchThread);
            g_PatchThread = 0;
        }
        BZROpenShim::UiPerfHooks::Shutdown();
        BZROpenShim::UiFileScan::Shutdown();
        BZROpenShim::ShutdownNativeCpuSampler();
        BZROpenShim::ShutdownPerfTelemetry();
        BZROpenShim::ShutdownDiscordPresence();
        BZROpenShim::ShutdownSoakTelemetry();
        BZROpenShim::ShutdownGameStateBroadcast();
        BZROpenShim::ShutdownFpTrapLog("plugin shutdown");
        BZROpenShim::ShutdownModeStressDriver();
        BZROpenShim::ShutdownUiController();
        BZROpenShim::ShutdownFrameLimiter();
        // Stops the speech worker and releases its voice; a no-op when
        // Menu Narration never spoke.
        BZROpenShim::MenuNarration::Shutdown();
        BZROpenShim::ShutdownThreadScheduling();
        BZROpenShim::ShutdownOpenShimAssetSync();
        BZROpenShim::ShutdownOpenShimUpdater();
        BZROpenShim::ShutdownShaderPrewarm();
        BZROpenShim::ShutdownAudioOutput();
        BZROpenShim::Hooks::ShutdownGogWorkshopDownload();
        BZROpenShim::ShutdownOpenShimSdkV2();
        BZROpenShim::ShutdownWalkerCockpitTrace();
        BZROpenShim::ShutdownPilotFpAnimationTrace();
        BZROpenShim::ShutdownOgreAnimationProfiler();
        // Stop the mutating presentation experiment before the read-only DX11
        // observer it can chain with, then release its private D3D resources.
        BZROpenShim::ShutdownDx11SceneDepth();
        BZROpenShim::ShutdownDx11EnhancedRefraction();
        BZROpenShim::ShutdownDx11Ssao();
        BZROpenShim::ShutdownDx11SoftParticles();
        BZROpenShim::ShutdownDx11EnhancedShadowPcf();
        BZROpenShim::ShutdownDx11CinematicLook();
        BZROpenShim::ShutdownDx11Brightness();
        BZROpenShim::ShutdownDx11Ssr();
        BZROpenShim::ShutdownDx11VolumetricFog();
        BZROpenShim::ShutdownDx11HdrPipeline();
        BZROpenShim::ShutdownDx11HdrOutput();
        BZROpenShim::ShutdownSharedSceneDepth();
        BZROpenShim::ShutdownDx11EnhancedFxaa();
        BZROpenShim::ShutdownDx11ColorSpaceDiagnostic();
        BZROpenShim::ShutdownTerrainProxyPhase2();
        BZROpenShim::ShutdownAutoSave();
        BZROpenShim::OdfUnusedLabels::FlushOdfUnusedLabelDiag("shutdown");
        BZROpenShim::Hooks::IsFractureCutRunning(INFINITE);
        BZROpenShim::Hooks::StopChunkPieceWarm(INFINITE);
        BZROpenShim::FlushChunkFragmentEventsForShutdown();
        // Stop the upper observation layer before the lower Winsock optimizer
        // it chains through, then let the existing optimizer flush its logs.
        BZROpenShim::ShutdownBzrNetInstrumentation();
        BZROpenShim::ShutdownNetworkOptimizer();
    }
}

namespace BZROpenShim::Plugin
{
    namespace
    {
        std::atomic<const OpenShimBootstrapApiV1*> g_BootstrapApi{nullptr};

        // Routes this module's formatted log lines to the bootstrap's sink,
        // which owns openshim.log. Only a finished UTF-8 string crosses.
        void __cdecl PluginLogSink(uint32_t level, const char* component,
                                   const char* message)
        {
            const OpenShimBootstrapApiV1* api =
                g_BootstrapApi.load(std::memory_order_acquire);
            if (api != nullptr && api->logMessage != nullptr)
                api->logMessage(level, component, message);
        }
    }

    const OpenShimBootstrapApiV1* BootstrapApi()
    {
        return g_BootstrapApi.load(std::memory_order_acquire);
    }

    bool AcquireBootstrapApi()
    {
        // winmm.dll is what loaded us, so it is in the module list already.
        // Never LoadLibrary here.
        const HMODULE proxy = GetModuleHandleW(L"winmm.dll");
        if (proxy == nullptr)
            return false;

        const auto getApi = reinterpret_cast<OpenShimBootstrap_GetApiFn>(
            GetProcAddress(proxy, "OpenShimBootstrap_GetApi"));
        if (getApi == nullptr)
            return false;

        const OpenShimBootstrapApiV1* api = getApi(OPENSHIM_BOOTSTRAP_API_V1);
        if (api == nullptr || api->structSize < sizeof(OpenShimBootstrapApiV1))
            return false;

        g_BootstrapApi.store(api, std::memory_order_release);
        return true;
    }
}

// ---- BZLoader plugin ABI ---------------------------------------------------

extern "C" BZLOADER_API int32_t BZLOADER_CALL BZPlugin_Query(
    uint32_t hostAbiVersion, BZPluginInfo* outInfo)
{
    if (!outInfo || hostAbiVersion != BZLOADER_ABI_VERSION) return 0;

    const uint32_t capacity = outInfo->structSize;
    if (capacity < BZLOADER_PLUGIN_INFO_V1_SIZE) return 0;
    const uint32_t written =
        capacity < sizeof(BZPluginInfo) ? capacity : (uint32_t)sizeof(BZPluginInfo);
    memset(outInfo, 0, written);

    outInfo->requiredLoaderAbi = BZLOADER_ABI_VERSION;
    outInfo->pluginId = "org.openshim.runtime";
    outInfo->pluginName = "OpenShim runtime";
    outInfo->pluginVersion = "5";
    // Redux only. Everything this module does is anchored to Battlezone 98
    // Redux addresses and Ogre build facts; loading it anywhere else would be
    // patching an unknown image.
    outInfo->supportedGameMask = BZ_GAME_MASK_BATTLEZONE_98_REDUX;

    if (written >= BZLOADER_FIELD_END(BZPluginInfo, loadPriority))
        outInfo->loadPriority = 0;

    outInfo->structSize = written;
    return 1;
}

extern "C" BZLOADER_API int32_t BZLOADER_CALL BZPlugin_Load(const BZHostApi* host)
{
    if (!host || host->structSize < BZLOADER_HOST_API_V1_SIZE ||
        host->abiVersion != BZLOADER_ABI_VERSION)
        return 0;

    // The bootstrap table first: without it nothing this module logs would go
    // anywhere, and the renderer runtime could not learn what the startup seam
    // already decided. A failure here is transactional -- nothing has been
    // installed yet, so returning 0 leaves the process exactly as it was.
    if (!BZROpenShim::Plugin::AcquireBootstrapApi())
        return 0;

    BZROpenShim::SetShimLogSink(&BZROpenShim::Plugin::PluginLogSink);
    BZROpenShim::LogShimA(BZROpenShim::LogLevel::Info, "plugin",
                          "OpenShim runtime loaded by BZLoader (game=%u)",
                          host->gameId);
    // The [BUILD] line (version tag + module path) is logged by the patch
    // worker at its start: the version-resource query measured 2.15 s on
    // this thread in the 2026-12-12 co-op session (#20), and the loader
    // thread should not wait on it.

    // Create the worker before anything is installed into winmm.dll, but do
    // not let it run yet. The provider tables below hand winmm.dll function
    // pointers that live inside this module; once they are installed the load
    // can no longer be undone, because a host that unloads us after a failed
    // BZPlugin_Load would leave the executable's CreateFile IAT entries
    // routed through unmapped memory. Making thread creation the last
    // fallible step keeps "return 0" transactional again.
    g_PatchThread = _beginthreadex(nullptr, 0, PatchThreadProc, nullptr, CREATE_SUSPENDED, nullptr);
    if (!g_PatchThread)
    {
        BZROpenShim::LogShimA(BZROpenShim::LogLevel::Error, "plugin",
                              "_beginthreadex failed (err=%lu); undoing load",
                              GetLastError());
        BZROpenShim::SetShimLogSink(nullptr);
        return 0;
    }

    // Providers for the two bootstrap seams, then the public SDK surface that
    // winmm.dll's export thunks forward into.
    BZROpenShim::InstallFileIoProvider();
    BZROpenShim::SdkProvider::InstallBuiltIn();

    BZROpenShim::InitializeOpenShimSdkV2();

    // OPENSHIM_NEVER_ACTIVATE hooks go in before the patch worker runs, so the
    // game window is created under them; a no-op unless the flag is set.
    BZROpenShim::InstallNeverActivateHooks();
    BZROpenShim::InstallWindowUnclampIfRequested();

    ResumeThread(reinterpret_cast<HANDLE>(g_PatchThread));
    return 1;
}

extern "C" BZLOADER_API void BZLOADER_CALL BZPlugin_Shutdown(void)
{
    // Deliberately does not touch BZLoader, the real WinMM, or the logger.
    // The loader owns this module's lifecycle and the bootstrap owns those
    // three; a plugin shutting down its own host would invert the dependency
    // graph. Logging still works throughout, because the bootstrap closes
    // openshim.log only after BZLoader returns from here.
    BZROpenShim::RuntimeShutdown();
    BZROpenShim::LogShimA(BZROpenShim::LogLevel::Info, "plugin",
                          "OpenShim runtime shutdown complete");
}

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID)
{
    // Minimal by contract: this module initialises only from BZPlugin_Load.
    // No DisableThreadLibraryCalls: the static CRT (/MT) needs the thread
    // notifications to set up and free its per-thread data.
    return TRUE;
}
