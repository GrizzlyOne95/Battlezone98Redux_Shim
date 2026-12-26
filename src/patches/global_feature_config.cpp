// global_feature_config.cpp
// BZR Open Shim - global feature configuration: the openshim.ini
// preference load (InitializeGlobalImprovementConfig), the per-feature
// single-player gate reconcilers and baseline reverts, and the feature
// registry that drives the multiplayer gate, split out of bzr_hooks.cpp.
#include "coop_gameplay_gate.h"
#include "os_version_handshake.h"
#include "session_gate_policy.h"
#include "bzr_hooks.h"
#include "hud_feedback.h"
#include "contextual_hud.h"
#include "hud_palette.h"
#include "bzr_object_layout.h"
#include "bzr_hooks_internal.h"
#include "intro_cockpit.h"
#include "modern_rts_ai.h"
#include "engine_globals.h"
#include "game_state.h"
#include "openshim_ini.h"
#include "openshim_preset_migration.h"
#include "openshim_assets.h"
#include "terrain_proxy.h"
#include "terrain_tile_blend.h"
#include "bzr_options_ui.h"
#include "remembered_mesh_bounds_table.h"
#include "patches.h"
#include "patcher.h"
#include "fog_wake_feature.h"
#include "mp_vehicle_preview_fix.h"
#include "service_depot.h"
#include "techbuilding.h"
#include "shim_log.h"
#include "steam_launcher_skip.h"
#include "audio_output.h"
#include "x86_length.h"
#include "ogre_shader_cache.h"
#include "ogre_enhanced_light_selection.h"
#include "render_effect_intent.h"
#include "render_profile_runtime.h"
#include "native_ui.h"
#include "../engine/native_ui_validation.h"
#include "ogre_animation_profiler.h"
#include "ogre_profiler_algorithms.h"
#include "weapon_convergence.h"
#include "headlight_falloff.h"
#include "shadow_far_distance.h"
#include "satellite_terrain_style.h"
#include "camera_shake.h"
#include "sun_flash.h"
#include "photo_mode.h"
#include "screen_flash.h"
#include "local_damage.h"
#include "sp_player_paint.h"
#include "dx11_ssao.h"
#include "dx11_cinematic_look.h"
#include "dx11_brightness.h"
#include "dx11_hdr_pipeline.h"
#include "dx11_hdr_output.h"
#include "dx11_volumetric_fog.h"
#include "dx11_soft_particles.h"
#include "dx11_ssr.h"
#include "chunk_batch_invalidation.h"
#include "ai_range_policy.h"
#include "lcbench_safety_policy.h"
#include "hook_engine.h"
#include "ui_performance.h"
#include "openshim_events.h"
#include "player_kill_trace.h"
#include "net_optimizer.h"
#include "pond_class_label.h"
#include "mesh_impact.h"
#include <Windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <array>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <intrin.h>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <climits>
#include <exception>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <unordered_set>
#include <unordered_map>
#include <vector>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            struct OptionHookFailure { const char* key; const char* why; };
            std::mutex g_OptionHookFailureLock;
            OptionHookFailure g_OptionHookFailures[16];
        }

        void MarkOptionHookFailed(const char* iniKey, const char* why)
        {
            if (!iniKey || !why) return;
            std::lock_guard<std::mutex> guard(g_OptionHookFailureLock);
            for (auto& entry : g_OptionHookFailures)
            {
                if (entry.key && std::strcmp(entry.key, iniKey) == 0)
                {
                    if (!entry.why)
                    {
                        entry.why = why;
                        Log(L"[OPTIONS] %hs marked unavailable: %hs\n", iniKey, why);
                    }
                    return;
                }
                if (!entry.key)
                {
                    entry.key = iniKey;
                    entry.why = why;
                    Log(L"[OPTIONS] %hs marked unavailable: %hs\n", iniKey, why);
                    return;
                }
            }
            Log(L"[OPTIONS] failure registry full; %hs not marked: %hs\n", iniKey, why);
        }

        void ClearOptionHookFailed(const char* iniKey)
        {
            if (!iniKey) return;
            std::lock_guard<std::mutex> guard(g_OptionHookFailureLock);
            for (auto& entry : g_OptionHookFailures)
            {
                if (entry.key && std::strcmp(entry.key, iniKey) == 0)
                {
                    if (entry.why) Log(L"[OPTIONS] %hs available again\n", iniKey);
                    entry.why = nullptr;
                    return;
                }
            }
        }

        const char* OptionHookFailureReason(const char* iniKey)
        {
            if (!iniKey) return nullptr;
            std::lock_guard<std::mutex> guard(g_OptionHookFailureLock);
            for (const auto& entry : g_OptionHookFailures)
                if (entry.key && std::strcmp(entry.key, iniKey) == 0) return entry.why;
            return nullptr;
        }

        int g_LegacyTankAiBaselineEnabled = kLegacyTankAiEnabledDefault;
        int g_LegacyTankAiEnabled = kLegacyTankAiEnabledDefault;
        bool g_LegacyTankAiActive = false;
        bool g_LegacyTankAiAiTeamsOnly = false;
        bool g_HowitzerUndeployedRetaliationFixEnabled =
            kHowitzerUndeployedRetaliationFixEnabledDefault;
        bool g_AiOdfGameplayTuningEnabled = kAiOdfGameplayTuningEnabledDefault;
        bool g_TurretAimPitchEnabled = kTurretAimPitchEnabledDefault;

        bool g_ShotConvergenceEnabled = true;

        bool g_ShotConvergenceBaselineEnabled = true;

        bool g_PlayerReticleShotConvergenceEnabled = true;

        bool g_PlayerReticleShotConvergenceBaselineEnabled = true;

        float g_SmartReticleRange = kSmartReticleRangeDefault;

        float g_SmartReticleRangeBaseline = kSmartReticleRangeDefault;

        // EXU/Lua (BZP, Reloaded, etc.) own the range when they call the
        // exported setter. The MP gate must not then force stock 200 over that
        // value -- those mods apply the longer reticle in network games on
        // purpose, and every peer in a matched lobby is doing the same.
        bool g_SmartReticleRangeOwnedByBridge = false;

        bool g_SmartScavengerPathingEnabled = false;

        static bool g_TurretAimPitchBaselineEnabled = true;

        bool g_ScrapPilotHudLegacyLayoutEnabled = true;
        bool g_LegacyMissionTimerEnabled = false;

        ULONGLONG g_ScrapPilotHudLastRefreshTick = 0;

        // [Fixes] multiplayer gate. Each of these seven corrects a confirmed
        // Redux defect, but all seven change simulation behaviour, and none of
        // them is negotiated with peers -- so in a lobby that mixes OpenShim and
        // stock clients the two machines would run different code for the same
        // object. The `Enabled` flag above stays the user's openshim.ini answer
        // and still decides whether the hook/patch is installed at all; the
        // `Active` flag below is that answer reconciled against the live net id
        // by the feature registry, and it is what each hook body tests. Install
        // is deliberately NOT gated on Active: the hook has to already be in
        // place when a mission goes from single-player to a network game.
        bool g_TugCargoPostLoadFixActive = true;

        bool g_ConstructorRecycleStaleTargetFixActive = true;

        bool g_ConstructorBuildOrderFixActive = true;

        bool g_SplinterUndeadFixActive = kSplinterUndeadFixEnabledDefault;

        bool g_ConstructorRemoteBuildFixActive = kConstructorRemoteBuildFixEnabledDefault;

        // Global single-player improvement. The exact-byte and live-net-id
        // guards still keep it off unsupported builds and multiplayer.
        static constexpr bool kJumpSnipeCrouchEnabledDefault = true;

        // Enhancement rather than a defect fix, and it changes projectile
        // physics for every shot in the world, so it ships OFF under the
        // [SinglePlayer] policy and is hard-disabled in network games.
        static constexpr bool kOrdnanceVelocityInheritanceDefault = false;

        bool g_AllowNeutralAttackOrders = kAllowNeutralAttackOrdersDefault;

        bool g_AipResolveTraceEnabled = kAipResolveTraceDefault;

        bool g_AiMultiProducerMakersEnabled = kAiMultiProducerMakersDefault;

        // See the [Fixes] multiplayer gate note above. Both hooks also re-read
        // the net id themselves: the maker table is built at mission load and
        // mission Lua can query producers before the first frame reconciles.
        bool g_AiMultiProducerMakersActive = kAiMultiProducerMakersDefault;
        bool g_ProducerScriptPredicatesActive = true;

        // See the [Fixes] multiplayer gate note above.
        bool g_HowitzerUndeployedRetaliationFixActive =
            kHowitzerUndeployedRetaliationFixEnabledDefault;

        bool g_AiWeaponMaskArtilleryEnabled = kAiWeaponMaskArtilleryEnabledDefault;

        bool g_AiWeaponMaskMinelayerEnabled = kAiWeaponMaskMinelayerEnabledDefault;

        static bool g_AiOdfGameplayTuningBaselineEnabled = kAiOdfGameplayTuningEnabledDefault;

        bool g_AiOdfGameplayTuningActive = false;

        static float ClampTurretAimPitchMultiplier(float value)
        {
            if (value < 0.0f)
                return 0.0f;
            if (value > 1.25f)
                return 1.25f;
            return value;
        }

        // --- Global user preferences (openshim.ini) ----------------------------
        // A single user-editable INI carrying global preferences applied to ALL
        // single-player content (the stock campaign, Instant Action, and any
        // mission that does not script the setting itself). Two sections encode
        // the multiplayer-safety rule directly in the file layout:
        //   [Display]      cosmetic/local settings; applied everywhere, incl. MP.
        //   [SinglePlayer] sim/gameplay settings; applied in SP only, never MP.
        // Precedence per feature: engine default -> this file (user baseline) ->
        // mission script (EXU bridge) wins. A scripted override reverts to the
        // baseline captured from this file, not the hardcoded default, when the
        // mission ends (ResetMissionHookOverrides).
        static constexpr char kUserConfigGameplaySection[] = "Gameplay";

        static constexpr char kUserConfigDiagnosticsSection[] = "Diagnostics";

        void RefreshTurretAimPitchState()
        {
            const bool active = g_TurretAimPitchEnabled && IsSinglePlayerSession();
            g_TurretAimPitchMultiplier = active ? g_TurretAimPitchMultiplierEnhanced : 0.5f;
        }

        void RefreshAiOdfGameplayTuningState()
        {
            g_AiOdfGameplayTuningActive =
                CoopGameplay::Sim(g_AiOdfGameplayTuningEnabled, CoopGameplay::AiOdfGameplayTuning);
        }

        static void RevertAiOdfGameplayTuningToBaseline()
        {
            g_AiOdfGameplayTuningEnabled = g_AiOdfGameplayTuningBaselineEnabled;
            RefreshAiOdfGameplayTuningState();
        }

        void RefreshLegacyTankAiState()
        {
            g_LegacyTankAiActive =
                CoopGameplay::Sim(g_LegacyTankAiEnabled != 0, CoopGameplay::LegacyTankAi);
            g_LegacyTankAiAiTeamsOnly =
                CoopGameplay::Sim(g_LegacyTankAiEnabled == 2, CoopGameplay::LegacyTankAiAiTeamsOnly);
        }

        static void RevertLegacyTankAiToBaseline()
        {
            g_LegacyTankAiEnabled = g_LegacyTankAiBaselineEnabled;
            RefreshLegacyTankAiState();
        }

        // --- [Fixes] multiplayer gate reconcilers ------------------------------
        // Six of the seven are plain flag tests inside an already-installed
        // hook, so reconciling them is just the net-id AND. The APC fix rewrites
        // two branch displacements and needs its bytes put back, so it gets its
        // own reconciler next to the writer (declared below, defined with the
        // installer).

        // Lazy installs from the Refresh functions below get one attempt each.
        // Each installer latches its own engine-row bind, so a failed bind
        // does not heal on a retry, and the installers log the failure. The
        // startup install steps and the deferred-hook retry still call the
        // installers directly, outside this guard.
        // Refresh runs about every 250 ms in a mission (TickMpGateReconcile),
        // so an unbounded retry would repeat that log line four times a second.
        static bool TakeLazyInstallAttempt(bool& tried)
        {
            if (tried)
                return false;
            tried = true;
            return true;
        }

        void RefreshSplinterUndeadFixState()
        {
            g_SplinterUndeadFixActive =
                CoopGameplay::Sim(g_SplinterUndeadFixEnabled, CoopGameplay::SplinterUndead);
            static bool s_lazyTried = false;
            if (g_SplinterUndeadFixActive && !g_SprayBuildingSimulateHookInstalled &&
                TakeLazyInstallAttempt(s_lazyTried))
                InstallSplinterUndeadFixIfPossible();
        }

        void RefreshTugCargoPostLoadFixState()
        {
            g_TugCargoPostLoadFixActive =
                CoopGameplay::Sim(g_TugCargoPostLoadFixEnabled, CoopGameplay::TugCargoPostLoad);
            static bool s_lazyTried = false;
            if (g_TugCargoPostLoadFixActive && !g_TugCargoPostLoadFixInstalled &&
                TakeLazyInstallAttempt(s_lazyTried))
                InstallTugCargoPostLoadFixIfPossible();
        }

        void RefreshConstructorRecycleStaleTargetFixState()
        {
            g_ConstructorRecycleStaleTargetFixActive =
                CoopGameplay::Sim(g_ConstructorRecycleStaleTargetFixEnabled, CoopGameplay::ConstructorRecycleStaleTarget);
            static bool s_lazyTried = false;
            if (g_ConstructorRecycleStaleTargetFixActive && !g_ConstructorRecycleStaleTargetFixInstalled &&
                TakeLazyInstallAttempt(s_lazyTried))
                InstallConstructorRecycleStaleTargetFixIfPossible();
        }

        void RefreshHowitzerUndeployedRetaliationFixState()
        {
            g_HowitzerUndeployedRetaliationFixActive =
                CoopGameplay::Sim(g_HowitzerUndeployedRetaliationFixEnabled, CoopGameplay::HowitzerUndeployedRetaliation);
        }

        void RefreshConstructorRemoteBuildFixState()
        {
            g_ConstructorRemoteBuildFixActive =
                CoopGameplay::Sim(g_ConstructorRemoteBuildFixEnabled, CoopGameplay::ConstructorRemoteBuild);
            static bool s_lazyTried = false;
            if (g_ConstructorRemoteBuildFixActive && !g_ConstructorRemoteBuildFixInstalled &&
                TakeLazyInstallAttempt(s_lazyTried))
                InstallConstructorRemoteBuildFixIfPossible();
        }

        bool RefreshAiMultiProducerMakersState()
        {
            g_AiMultiProducerMakersActive =
                CoopGameplay::Sim(g_AiMultiProducerMakersEnabled, CoopGameplay::AiMultiProducerMakers);
            return g_AiMultiProducerMakersActive;
        }

        bool RefreshProducerScriptPredicatesState()
        {
            g_ProducerScriptPredicatesActive =
                CoopGameplay::Sim(g_ProducerScriptPredicateHooksEnabled, CoopGameplay::ProducerScriptPredicates);
            static bool s_lazyTried = false;
            if (g_ProducerScriptPredicatesActive && !g_ProducerScriptPredicateHooksInstalled &&
                TakeLazyInstallAttempt(s_lazyTried))
                InstallProducerScriptPredicateHooksIfPossible();
            return g_ProducerScriptPredicatesActive;
        }

        static void RefreshAiMultiProducerMakersGate()
        {
            RefreshAiMultiProducerMakersState();
        }

        static void RefreshProducerScriptPredicatesGate()
        {
            RefreshProducerScriptPredicatesState();
        }


        void InitializeGlobalImprovementConfig()
        {
            bool value = true;

            // Display-only, so no multiplayer gate. [Display] LegacyHud is the one
            // switch for the whole BZ 1.5 HUD: status display, radar backdrop,
            // target cam, command panel, the 1.5 scrap/pilot gauge and the
            // mission timer at top center.
            g_LegacyHudEnabled = false;
            if (TryGetUserConfigBool(kUserConfigDisplaySection, "LegacyHud", value))
            {
                g_LegacyHudEnabled = value;
            }
            else
            {
                // Older configs: ScrapPilotHud and LegacyMissionTimer are no
                // longer rows or shipped keys. With no LegacyHud key, either
                // one asking for the legacy look turns the whole legacy HUD on.
                std::string layout;
                if (TryGetUserConfigString(kUserConfigDisplaySection, "ScrapPilotHud", layout))
                {
                    std::transform(layout.begin(), layout.end(), layout.begin(),
                        [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
                    if (layout == "legacy" || layout == "compact" || layout == "1" ||
                        layout == "on" || layout == "true")
                        g_LegacyHudEnabled = true;
                }
                if (TryGetUserConfigBool(kUserConfigDisplaySection, "LegacyMissionTimer", value) && value)
                    g_LegacyHudEnabled = true;
                if (g_LegacyHudEnabled)
                    Log(L"[HUD] LegacyHud on from an older ScrapPilotHud/LegacyMissionTimer key\n");
            }
            g_ScrapPilotHudLegacyLayoutEnabled = g_LegacyHudEnabled;
            g_LegacyMissionTimerEnabled = g_LegacyHudEnabled;

            value = false;
            TryGetUserConfigBool(kUserConfigDisplaySection, "IntroFilmCockpit", value);
            bool cleanView = false;
            TryGetUserConfigBool(kUserConfigDisplaySection, "IntroFilmCleanView", cleanView);
            IntroCockpit::Configure(value, cleanView);
            value = true;

            ReloadScrapPilotHudColors();
            g_ShotConvergenceBaselineEnabled = true;
            if (TryGetUserConfigBool(kUserConfigSinglePlayerSection, "WeaponConvergence", value))
                g_ShotConvergenceBaselineEnabled = value;
            g_ShotConvergenceEnabled = g_ShotConvergenceBaselineEnabled;

            g_PlayerReticleShotConvergenceBaselineEnabled = true;
            if (TryGetUserConfigBool(kUserConfigSinglePlayerSection, "PlayerReticleConvergence", value) ||
                TryGetUserConfigBool(kUserConfigSinglePlayerSection, "SmartReticleConvergence", value))
            {
                g_PlayerReticleShotConvergenceBaselineEnabled = value;
            }
            g_PlayerReticleShotConvergenceEnabled =
                g_PlayerReticleShotConvergenceBaselineEnabled;

            g_SmartReticleRangeBaseline = kSmartReticleRangeDefault;
            std::string reticleRangeText;
            if (TryGetUserConfigString(
                    kUserConfigSinglePlayerSection,
                    "SmartReticleRange",
                    reticleRangeText) ||
                TryGetUserConfigString(
                    kUserConfigSinglePlayerSection,
                    "ReticleRange",
                    reticleRangeText))
            {
                char* end = nullptr;
                const float parsed = std::strtof(reticleRangeText.c_str(), &end);
                if (end != reticleRangeText.c_str() && *end == '\0' && std::isfinite(parsed))
                {
                    g_SmartReticleRangeBaseline = ClampSmartReticleRange(parsed);
                }
                else
                {
                    Log(L"[RETICLE] Ignoring invalid SmartReticleRange=%hs\n",
                        reticleRangeText.c_str());
                }
            }
            g_SmartReticleRangeOwnedByBridge = false;
            g_SmartReticleRange = g_SmartReticleRangeBaseline;

            g_SmartScavengerPathingEnabled = false;
            if (TryGetUserConfigBool(kUserConfigSinglePlayerSection, "SmartScavengerPathing", value) ||
                TryGetUserConfigBool(kUserConfigSinglePlayerSection, "ScavengerPathing", value))
            {
                g_SmartScavengerPathingEnabled = value;
            }

            g_JumpSnipeCrouchBaselineEnabled = kJumpSnipeCrouchEnabledDefault;
            if (TryGetUserConfigBool(kUserConfigSinglePlayerSection, "JumpSnipeCrouch", value))
                g_JumpSnipeCrouchBaselineEnabled = value;
            g_JumpSnipeCrouchEnabled = g_JumpSnipeCrouchBaselineEnabled;

            g_OrdnanceVelocityInheritanceBaselineEnabled =
                kOrdnanceVelocityInheritanceDefault;
            if (TryGetUserConfigBool(kUserConfigSinglePlayerSection,
                                     "OrdnanceVelocityInheritance",
                                     value) ||
                TryGetUserConfigBool(kUserConfigSinglePlayerSection,
                                     "OrdnanceVelocInheritance",
                                     value))
            {
                g_OrdnanceVelocityInheritanceBaselineEnabled = value;
            }
            if (EnvFlagEnabled("OPENSHIM_DISABLE_ORDNANCE_VELOCITY_INHERITANCE"))
                g_OrdnanceVelocityInheritanceBaselineEnabled = false;
            g_OrdnanceVelocityInheritanceEnabled =
                g_OrdnanceVelocityInheritanceBaselineEnabled;

            g_RadarSizeScaleBaseline = 1.0f;
            std::string radarScaleText;
            if (TryGetUserConfigString(kUserConfigDisplaySection,
                                       "RadarSizeScale",
                                       radarScaleText))
            {
                char* end = nullptr;
                const float parsed = std::strtof(radarScaleText.c_str(), &end);
                if (end != radarScaleText.c_str() && *end == '\0' && std::isfinite(parsed))
                    g_RadarSizeScaleBaseline = ClampRadarSizeScaleSetting(parsed);
                else
                    Log(L"[RADAR] Ignoring invalid RadarSizeScale=%hs\n",
                        radarScaleText.c_str());
            }
            g_RadarSizeScale = g_RadarSizeScaleBaseline;

            g_SatelliteZoomOutMultiplierBaseline = 1.0f;
            std::string satelliteText;
            if (TryGetUserConfigString(kUserConfigSinglePlayerSection,
                                       "SatelliteZoomOut",
                                       satelliteText))
            {
                char* end = nullptr;
                const float parsed = std::strtof(satelliteText.c_str(), &end);
                if (end != satelliteText.c_str() && *end == '\0' && std::isfinite(parsed))
                    g_SatelliteZoomOutMultiplierBaseline = ClampSatelliteMultiplier(parsed);
                else
                    Log(L"[SATELLITE] Ignoring invalid SatelliteZoomOut=%hs\n",
                        satelliteText.c_str());
            }
            g_SatelliteZoomOutMultiplier = g_SatelliteZoomOutMultiplierBaseline;

            g_SatellitePanSpeedMultiplierBaseline = 1.0f;
            if (TryGetUserConfigString(kUserConfigSinglePlayerSection,
                                       "SatellitePanSpeed",
                                       satelliteText))
            {
                char* end = nullptr;
                const float parsed = std::strtof(satelliteText.c_str(), &end);
                if (end != satelliteText.c_str() && *end == '\0' && std::isfinite(parsed))
                    g_SatellitePanSpeedMultiplierBaseline = ClampSatelliteMultiplier(parsed);
                else
                    Log(L"[SATELLITE] Ignoring invalid SatellitePanSpeed=%hs\n",
                        satelliteText.c_str());
            }
            g_SatellitePanSpeedMultiplier = g_SatellitePanSpeedMultiplierBaseline;

            g_AllowNeutralAttackOrders = kAllowNeutralAttackOrdersDefault;
            if (TryGetUserConfigBool(
                    kUserConfigGameplaySection,
                    "AllowNeutralAttackOrders",
                    value))
            {
                g_AllowNeutralAttackOrders = value;
            }

            // [Gameplay] ProducerRallyPoints; re-read here so the Options row
            // applies live.
            ReloadProducerRallyPointsConfig();
            // [Gameplay] AutoGroupNewUnits, likewise.
            ReloadAutoGroupNewUnitsConfig();
            // [Gameplay] ExtendedUnitCap and GroupMemberMenu, likewise.
            ReloadOffenseOverflowConfig();
            // [Gameplay] PilotRegen / ScrapRegen, likewise.
            ResetTeamRegen();
            // [Fixes] PodWaitFix, likewise; the gate reconcile then hooks or
            // unhooks the slot.
            ResetServicePodWait();
            // [Fixes] AiMapCellSpots and AiSkipUnbuildableItems, likewise.
            ResetGatedStockFixes();
            // [Gameplay] NearestArmoryPods, likewise.
            ResetNearestArmory();
            // [Gameplay] Bz2ControlScheme: local UI/keybind control scheme parity.
            ReloadBz2ControlSchemeConfig();
            // [Gameplay] Rts* (RTS command extras), likewise.
            ReloadRtsCommandsConfig();
            // [Gameplay] GroupStrip, likewise.
            ReloadGroupStripConfig();
            // [Gameplay] RtsProducerBadges, likewise.
            ReloadProducerBadgesConfig();
            // [Gameplay] RtsCommandPings / RtsArtilleryRange, and the placement
            // aids RtsBuildGhost / RtsPendingBuildGhost / RtsPowerRange /
            // RtsWaypointLines, the under-attack rings RtsAttackMarks and the
            // radar rings RtsRadarPings, likewise.
            ReloadRtsMarkersConfig();
            // [Gameplay] RtsOrderQueue (Shift-queued orders), likewise.
            ReloadRtsOrderQueueConfig();
            // [Gameplay] ModernRtsAi (Attack-Move, Squads, Scav Threat/Stuck), likewise.
            ReloadModernRtsAiConfig();
            // [Gameplay] RtsBuildQueue (Recycler/Factory build queue), likewise.
            ReloadRtsBuildQueueConfig();
            // [Gameplay] UnitLoadouts (per-unit weapon loadouts), likewise.
            ReloadUnitLoadoutsConfig();

            g_AipResolveTraceEnabled = kAipResolveTraceDefault;
            if (TryGetUserConfigBool(
                    kUserConfigDiagnosticsSection,
                    "AipResolveTrace",
                    value))
            {
                g_AipResolveTraceEnabled = value;
            }

            g_AiMultiProducerMakersEnabled = kAiMultiProducerMakersDefault;
            if (TryGetUserConfigBool(
                    kUserConfigFixesSection,
                    "AiMultiProducerMakers",
                    value))
            {
                g_AiMultiProducerMakersEnabled = value;
            }
            if (EnvFlagEnabled("OPENSHIM_DISABLE_AI_MULTI_PRODUCER_MAKERS"))
                g_AiMultiProducerMakersEnabled = false;
            RefreshAiMultiProducerMakersState();

            g_TurretAimPitchBaselineEnabled = kTurretAimPitchEnabledDefault;
            if (TryGetUserConfigBool(kUserConfigSinglePlayerSection, "TurretAimPitch", value))
                g_TurretAimPitchBaselineEnabled = value;
            g_TurretAimPitchEnabled = g_TurretAimPitchBaselineEnabled;

            // AiWeaponMaskSelection is the retired single key. It is still
            // honoured as the starting value for both halves so an existing
            // config keeps working, and either specific key then overrides it.
            g_AiWeaponMaskArtilleryEnabled = kAiWeaponMaskArtilleryEnabledDefault;
            g_AiWeaponMaskMinelayerEnabled = kAiWeaponMaskMinelayerEnabledDefault;
            if (TryGetUserConfigBool(kUserConfigSinglePlayerSection, "AiWeaponMaskSelection", value))
            {
                g_AiWeaponMaskArtilleryEnabled = value;
                g_AiWeaponMaskMinelayerEnabled = value;
            }
            if (TryGetUserConfigBool(kUserConfigSinglePlayerSection, "AiWeaponMaskArtillery", value))
                g_AiWeaponMaskArtilleryEnabled = value;
            if (TryGetUserConfigBool(kUserConfigSinglePlayerSection, "AiWeaponMaskMinelayer", value))
                g_AiWeaponMaskMinelayerEnabled = value;

            g_LegacyTankAiBaselineEnabled = kLegacyTankAiEnabledDefault;
            std::string legacyAiText;
            if (TryGetUserConfigString(kUserConfigSinglePlayerSection, "LegacyTankAi", legacyAiText))
            {
                // 0/1/2 mode; true/false still read as 1/0 for older ini files.
                if (legacyAiText == "0" || legacyAiText == "1" || legacyAiText == "2")
                    g_LegacyTankAiBaselineEnabled = legacyAiText[0] - '0';
                else if (TryGetUserConfigBool(kUserConfigSinglePlayerSection, "LegacyTankAi", value))
                    g_LegacyTankAiBaselineEnabled = value ? 1 : 0;
                else
                    Log(L"[LEGACY] Ignoring invalid LegacyTankAi=%hs (expected 0, 1 or 2)\n",
                        legacyAiText.c_str());
            }
            g_LegacyTankAiEnabled = g_LegacyTankAiBaselineEnabled;
            RefreshLegacyTankAiState();

            g_AiOdfGameplayTuningBaselineEnabled = kAiOdfGameplayTuningEnabledDefault;
            if (TryGetUserConfigBool(kUserConfigSinglePlayerSection, "AiOdfGameplayTuning", value))
                g_AiOdfGameplayTuningBaselineEnabled = value;
            g_AiOdfGameplayTuningEnabled = g_AiOdfGameplayTuningBaselineEnabled;

            float configuredMultiplier = 0.95f;
            std::string multiplierText;
            if (TryGetUserConfigString(
                    kUserConfigSinglePlayerSection,
                    "TurretAimPitchMultiplier",
                    multiplierText))
            {
                char* end = nullptr;
                const float parsed = std::strtof(multiplierText.c_str(), &end);
                if (end != multiplierText.c_str() && *end == '\0' && std::isfinite(parsed))
                    configuredMultiplier = parsed;
                else
                    Log(L"[TURRET] Ignoring invalid TurretAimPitchMultiplier=%hs\n",
                        multiplierText.c_str());
            }

            // Environment variables remain the highest-priority compatibility
            // override for existing installs and automation.
            if (TryGetEnvFloat("OPENSHIM_TURRET_AIM_PITCH_MULTIPLIER", configuredMultiplier) ||
                TryGetEnvFloat("OPENSHIM_TURRET_PITCH_MULTIPLIER", configuredMultiplier))
            {
            }
            g_TurretAimPitchMultiplierEnhanced =
                ClampTurretAimPitchMultiplier(configuredMultiplier);

            g_ScrapPilotHudLastRefreshTick = 0;
            RefreshTurretAimPitchState();
            RefreshAiWeaponMaskArtilleryState();
            RefreshAiWeaponMaskMinelayerState();
            RefreshAiOdfGameplayTuningState();
            RefreshJumpSnipeCrouchPatchState();
            RefreshOrdnanceVelocityInheritanceState();
            RefreshRadarSizeScaleState();
            RefreshSatelliteViewState();
            RefreshShotConvergencePatchState();
            RefreshSmartReticleRangeState();
            RefreshScavengerInstantStartState();
            RefreshScrapPilotHudLayout();
            // Depot Multi-Service is registered live-applied (GlobalImprovement):
            // reload it here so toggling it (or Reset to Stock) applies now,
            // not at the next mission boundary (#1445).
            RefreshDepotMultiUnitServiceState();

            Log(L"[GLOBAL] scrapPilotHud=%hs legacyMissionTimer=%hs weaponConvergence=%hs playerReticleConvergence=%hs smartReticleRange=%.3f smartScavengerPathing=%hs jumpSnipeCrouch=%hs neutralAttackOrders=%hs turretAim=%hs multiplier=%.3f aiOdfTuning=%hs (SinglePlayer features remain SP-only)\n",
                g_ScrapPilotHudLegacyLayoutEnabled ? "legacy" : "stock",
                BoolText(g_LegacyMissionTimerEnabled),
                BoolText(g_ShotConvergenceBaselineEnabled),
                BoolText(g_PlayerReticleShotConvergenceBaselineEnabled),
                static_cast<double>(g_SmartReticleRangeBaseline),
                BoolText(g_SmartScavengerPathingEnabled),
                BoolText(g_JumpSnipeCrouchBaselineEnabled),
                BoolText(g_AllowNeutralAttackOrders),
                BoolText(g_TurretAimPitchBaselineEnabled),
                static_cast<double>(g_TurretAimPitchMultiplierEnhanced),
                BoolText(g_AiOdfGameplayTuningBaselineEnabled));
        }

        static void RevertTurretAimPitchToBaseline()
        {
            g_TurretAimPitchEnabled = g_TurretAimPitchBaselineEnabled;
            RefreshTurretAimPitchState();
        }

        // --- Global feature registry -------------------------------------------
        // One coordination point for the user-config / EXU-bridge driven features.
        // Each feature keeps its own apply/parse/baseline internals; the registry
        // only centralizes the two cross-cutting lifecycle actions so new features
        // are a single appended row instead of another open-coded call at every
        // reset/tick site:
        //   revertToBaseline  restore the post-mission resting state — the user's
        //                     openshim.ini baseline for Display features, the build
        //                     default for gameplay features. Run at hook startup
        //                     and by exu.ResetMissionHookOverrides(); a feature
        //                     that must revert on every mission exit also calls
        //                     its revert from the lifecycle_seams.cpp exit seam.
        //   refreshMpGate     reconcile a SinglePlayer-tier feature against the
        //                     live net id so it can never touch a network game.
        //                     Called on mission end and from the periodic sim tick.
        //                     A Display row may use it as a plain refresh driver.
        // Tier is advisory metadata today (it documents the [Display] vs
        // [SinglePlayer] openshim.ini section and whether refreshMpGate is required)
        // and is the hook future native features will read to auto-gate themselves.
        enum class FeatureTier
        {
            Display,       // cosmetic/local; applied everywhere, including MP.
            SinglePlayer,  // sim/gameplay; applied in SP only, hard-off in MP.
        };

        struct FeatureDescriptor
        {
            const char* name;
            FeatureTier tier;
            void (*revertToBaseline)();  // nullptr = nothing to revert
            void (*refreshMpGate)();     // nullptr = not multiplayer-gated
        };

        static const FeatureDescriptor g_FeatureRegistry[] = {
            { "UnderAttackAlert", FeatureTier::Display,
              &RevertUnderAttackAlertToBaseline, nullptr },
            { "TargetReticle", FeatureTier::Display,
              &RevertTargetReticlePopupToBaseline, nullptr },
            { "UnitVoFeedback", FeatureTier::Display,
              &RevertUnitVoToBaseline, nullptr },
            { "ScrapPilotHud", FeatureTier::Display,
              &RevertScrapPilotHudToBaseline, &RefreshScrapPilotHudLayout },
            { "WeaponConvergence", FeatureTier::SinglePlayer,
              &RevertShotConvergenceToBaseline, &RefreshShotConvergencePatchState },
            { "SmartReticleRange", FeatureTier::SinglePlayer,
              &RevertSmartReticleRangeToBaseline, &RefreshSmartReticleRangeState },
            { "TurretAimPitch", FeatureTier::SinglePlayer,
              &RevertTurretAimPitchToBaseline, &RefreshTurretAimPitchState },
            { "JumpSnipeCrouch", FeatureTier::SinglePlayer,
              &RevertJumpSnipeCrouchToBaseline, &RefreshJumpSnipeCrouchPatchState },
            { "OrdnanceVelocityInheritance", FeatureTier::SinglePlayer,
              &RevertOrdnanceVelocityInheritanceToBaseline,
              &RefreshOrdnanceVelocityInheritanceState },
            // Local HUD geometry; applied everywhere, including MP.
            { "RadarSizeScale", FeatureTier::Display,
              &RevertRadarSizeScaleToBaseline, nullptr },
            { "SatelliteView", FeatureTier::SinglePlayer,
              &RevertSatelliteViewToBaseline, &RefreshSatelliteViewState },
            { "GlobalTurbo", FeatureTier::SinglePlayer,
              &RevertGlobalTurboToBaseline, &RefreshGlobalTurboPatchState },
            // One static byte patch; refresh also restores stock bytes online.
            { "NoDamageSlowdown", FeatureTier::SinglePlayer,
              nullptr, &RefreshNoDamageSlowdownState },
            // Local Ogre lights; applied everywhere, including MP. The refresh
            // function is their per-tick driver, not a gate.
            { "Headlights", FeatureTier::Display,
              &RevertHeadlightsToBaseline, &RefreshHeadlightState },
            { "PilotFlashlight", FeatureTier::Display,
              &RevertPilotFlashlightToBaseline, &RefreshPilotFlashlightState },
            { "PilotTeamRestore", FeatureTier::SinglePlayer,
              &RevertPilotTeamRestoreToBaseline, &RefreshPilotTeamRestoreState },
            { "AiWeaponMaskArtillery", FeatureTier::SinglePlayer,
              &RevertAiWeaponMaskArtilleryToBaseline, &RefreshAiWeaponMaskArtilleryState },
            { "AiWeaponMaskMinelayer", FeatureTier::SinglePlayer,
              &RevertAiWeaponMaskMinelayerToBaseline, &RefreshAiWeaponMaskMinelayerState },
            { "AiOdfGameplayTuning", FeatureTier::SinglePlayer,
              &RevertAiOdfGameplayTuningToBaseline, &RefreshAiOdfGameplayTuningState },
            { "LegacyTankAi", FeatureTier::SinglePlayer,
              &RevertLegacyTankAiToBaseline, &RefreshLegacyTankAiState },
            // Mission-scripted only (no ini option): Follow as Formation, Defend
            // refresh and Hold. Revert switches them off at mission end.
            { "AiNativeOrders", FeatureTier::SinglePlayer,
              &ResetAiNativeOrders, &RefreshAiNativeOrdersState },
            // [SinglePlayer] TurretAttackOrders: ATTACK for turret tanks and
            // deploy/pack-up around it. Revert drops per-process tracks.
            { "TurretAttackOrders", FeatureTier::SinglePlayer,
              &ResetTurretAttackOrders, &RefreshTurretAttackOrdersState },
            // [SinglePlayer] HowitzerAttackApproach: a player-ordered howitzer
            // drives into reach of its target. Revert drops per-process tracks.
            { "HowitzerAttackApproach", FeatureTier::SinglePlayer,
              &ResetHowitzerAttackApproach, &RefreshHowitzerAttackApproachState },
            // [SinglePlayer] DaywreckerDefence: ATTACK on enemy Daywrecker/Comet,
            // radius scan and evasion. Revert drops the bomb registry and cooldowns.
            { "DaywreckerDefence", FeatureTier::SinglePlayer,
              &ResetDaywreckerDefence, &RefreshDaywreckerDefenceState },
            // [SinglePlayer] DepotMultiUnitService: Hangars, Supply Depots, and
            // Service Depots service all eligible friendly units in range per tick.
            // Network games ignore the ini value and require mission opt-in or
            // MpGateLiftActive().
            { "DepotMultiUnitService", FeatureTier::SinglePlayer,
              &ResetDepotMultiUnitService, &RefreshDepotMultiUnitServiceState },
            // classLabel = techbuilding: no ini option (the ODF opts in).
            // Network games need the mission opt-in or MpGateLiftActive(),
            // checked live. Revert drops per-mission state and the opt-in.
            { "TechBuilding", FeatureTier::SinglePlayer,
              &ResetTechBuildings, nullptr },
            // [Gameplay] ProducerRallyPoints: V/Shift+V rally points for
            // Recycler/Factory. Revert drops the rally table at mission end.
            // SinglePlayer tier, but a co-op mission can opt in (EXU
            // AllowRallyPoints): the refresh callback, not the tier, decides
            // network games.
            { "ProducerRallyPoints", FeatureTier::SinglePlayer,
              &ResetProducerRallyPoints, &RefreshProducerRallyPointsState },
            // [Gameplay] AutoGroupNewUnits: new Recycler/Factory units join a
            // F1-F7 group. No state of its own to revert.
            { "AutoGroupNewUnits", FeatureTier::SinglePlayer,
              &ResetAutoGroupNewUnits, &RefreshAutoGroupNewUnitsState },
            // [Gameplay] ExtendedUnitCap (and GroupMemberMenu, same refresh):
            // grouped offense units past the 10 team slots, group member
            // lists. Reset closes an open member list.
            { "ExtendedUnitCap", FeatureTier::SinglePlayer,
              &ResetOffenseOverflow, &RefreshOffenseOverflowState },
            // [Gameplay] ExtendedBuildingCap: structures past their team slots.
            // Same reset/refresh as the unit cap; the flags are read
            // independently in ReloadOffenseOverflowConfig.
            { "ExtendedBuildingCap", FeatureTier::SinglePlayer,
              &ResetOffenseOverflow, &RefreshOffenseOverflowState },
            // [Gameplay] PilotRegen / ScrapRegen: the tick checks single
            // player itself every pass, so there is no gate to refresh.
            { "TeamRegen", FeatureTier::SinglePlayer, &ResetTeamRegen, nullptr },
            // [Gameplay] Bz2ControlScheme: local UI & key map only (no sim/cap
            // changes). Group arrays, the order-menu remap and auto-grouping
            // live in the local ControlPanel; orders go out through the stock
            // ControlPanel dispatch; input_bz2.map is a local file. Nothing is
            // networked or CRC'd, so it stays on in multiplayer and co-op.
            // Auto-grouping new units is an edge over stock players, so the
            // tick skips it outside single player.
            { "Bz2ControlScheme", FeatureTier::Display,
              &ResetBz2ControlScheme, &RefreshBz2ControlSchemeState },
            // [Gameplay] Rts*: the menu, target and area parts pick which
            // selected units get a stock order and run online too; the refresh
            // stands Hold (native hold, single player only) down online.
            { "RtsCommands", FeatureTier::SinglePlayer,
              &ResetRtsCommands, &RefreshRtsCommandsState },
            // [Gameplay] RtsOrderQueue: queued orders per unit; single player
            // only (the refresh clears the table online). Revert clears it at
            // mission end.
            { "RtsOrderQueue", FeatureTier::SinglePlayer,
              &ResetRtsOrderQueue, &RefreshRtsOrderQueueState },
            // [Gameplay] ModernRtsAi: Attack-Move, Squad Formations/Combat AI/Focus Fire,
            // Scavenger Threat Avoidance, and Smart Stuck Recovery (each toggleable,
            // default off; single player or MpGateLiftActive).
            { "ModernRtsAi", FeatureTier::SinglePlayer,
              &ResetModernRtsAi, &RefreshModernRtsAiState },
            // [Gameplay] RtsBuildQueue: queued Recycler/Factory builds; single
            // player only (the refresh clears the table online). Revert clears
            // it at mission end.
            { "RtsBuildQueue", FeatureTier::SinglePlayer,
              &ResetRtsBuildQueue, &RefreshRtsBuildQueueState },
            // [Gameplay] UnitLoadouts: per-unit weapon loadouts with a build
            // surcharge; single player only (the refresh stands it down
            // online). Revert drops loadouts, menus and quotes at mission end.
            { "UnitLoadouts", FeatureTier::SinglePlayer,
              &ResetUnitLoadouts, &RefreshUnitLoadoutsState },
            { "AttackRevealPerceivedTeam", FeatureTier::SinglePlayer,
              &RevertAttackRevealToBaseline, &RefreshAttackRevealState },
            // Display tier: purely observational, writes only its own config
            // file, and must keep running in network games.
            { "CareerStats", FeatureTier::Display,
              &RevertCareerStatsToBaseline, nullptr },
            // Client-side only, so it cannot desync, and online it only hides
            // enemies from the shim player; applied everywhere, including MP.
            { "SatelliteVisibilityFix", FeatureTier::Display,
              nullptr, &RefreshSatelliteVisibilityFixState },
            // [SinglePlayer] SmartScavengerPathing also turns InitState's age
            // jbe into a jmp so built scavengers start at once, and points the
            // WAIT delay at a 0.5f floor; the stock bytes go back online and
            // at mission end, before the next mission's gate has run.
            { "ScavengerInstantStart", FeatureTier::SinglePlayer,
              &RevertScavengerInstantStartToBaseline, &RefreshScavengerInstantStartState },
            // [Fixes] engine-defect corrections. They are bug fixes rather than
            // enhancements and stay on for normal single-player play, but every
            // one of them changes simulation behaviour and none is negotiated
            // with peers, so they stand down for the duration of a network game
            // and a mixed OpenShim/stock lobby stays behaviourally identical.
            // There is no baseline to revert: the openshim.ini answer is read
            // once at startup and never scripted, so the gate is all they need.
            { "ApcAlliedTargetDeploy", FeatureTier::SinglePlayer,
              nullptr, &RefreshApcAlliedTargetDeployFixState },
            // Gameplay trial only; the visual tier is Display and needs no gate.
            { "MeshAccurateHits", FeatureTier::SinglePlayer,
              nullptr, &MeshImpact::RefreshGate },
            { "SplinterUndead", FeatureTier::SinglePlayer,
              nullptr, &RefreshSplinterUndeadFixState },
            { "HowitzerUndeployedRetaliation", FeatureTier::SinglePlayer,
              nullptr, &RefreshHowitzerUndeployedRetaliationFixState },
            // [Fixes] PodWaitFix (off by default): co-op takes the host's
            // pick (CoopGameplay::PodWaitFix); other network games stock.
            // Reset re-reads the key and clears the pending pickups.
            { "PodWaitFix", FeatureTier::SinglePlayer,
              &ResetServicePodWait, &RefreshServicePodWaitState },
            // Launch spread (always on) and [Fixes] AiMapCellSpots and
            // AiSkipUnbuildableItems (off by default; co-op takes the host's
            // pick). Byte edits: stock bytes go back online.
            { "GatedStockFixes", FeatureTier::SinglePlayer,
              &ResetGatedStockFixes, &RefreshGatedStockFixes },
            // [Gameplay] NearestArmoryPods (off by default): single player and
            // co-op maps, each player's own ini; other network games stock.
            { "NearestArmoryPods", FeatureTier::SinglePlayer,
              &ResetNearestArmory, &RefreshNearestArmory },
            { "SniperEjectAimFix", FeatureTier::SinglePlayer,
              nullptr, &RefreshSniperEjectAimFixState },
            { "OwnedObjectReveal", FeatureTier::SinglePlayer,
              nullptr, &RefreshOwnedObjectRevealFixState },
            // Removes Redux's disguised-searcher cover check from the three
            // target scans (1.5 targeting). Byte patch: stock bytes go back
            // online and at mission end.
            { "PerceivedTeamTargeting", FeatureTier::SinglePlayer,
              &RevertPerceivedTeamTargetingFixToBaseline, &RefreshPerceivedTeamTargetingFixState },
            { "TugCargoPostLoad", FeatureTier::SinglePlayer,
              nullptr, &RefreshTugCargoPostLoadFixState },
            { "ConstructorRecycleStaleTarget", FeatureTier::SinglePlayer,
              nullptr, &RefreshConstructorRecycleStaleTargetFixState },
            { "ConstructorBuildOrderFix", FeatureTier::SinglePlayer,
              nullptr, &RefreshConstructorBuildOrderFixState },
            { "ConstructorRemoteBuild", FeatureTier::SinglePlayer,
              nullptr, &RefreshConstructorRemoteBuildFixState },
            // Rewrites the float sim step every frame (precise_timestep.cpp);
            // peers integrate the stock step, so it stands down online. The
            // same refresh gates [SinglePlayer] GameSpeed, which shares the
            // wrapper.
            { "PreciseTimestep", FeatureTier::SinglePlayer,
              nullptr, &RefreshPreciseTimestepState },
            // Defers AttackTask's NearestVehicle scan to its readers. Shown
            // exact in single player only; peers run the stock order.
            { "AttackTaskLazyNearest", FeatureTier::SinglePlayer,
              nullptr, &RefreshAttackTaskLazyNearestState },
            // Extra makers change which producer the AI builds from, and the
            // wider CanBuild / IsBusy answers change what mission Lua branches
            // on. Peers run the stock answers, so both stand down online.
            { "AiMultiProducerMakers", FeatureTier::SinglePlayer,
              nullptr, &RefreshAiMultiProducerMakersGate },
            { "ProducerScriptPredicates", FeatureTier::SinglePlayer,
              nullptr, &RefreshProducerScriptPredicatesGate },
        };

        // Restore every registered feature to its resting state (mission end).
        void RevertRegisteredFeaturesToBaseline()
        {
            for (const auto& feature : g_FeatureRegistry)
            {
                if (feature.revertToBaseline)
                    feature.revertToBaseline();
            }
        }

        // Reconcile every multiplayer-gated feature against the current net id.
        static void RefreshRegisteredMpGatedFeatures()
        {
            for (const auto& feature : g_FeatureRegistry)
            {
                if (feature.refreshMpGate)
                    feature.refreshMpGate();
            }
        }

        // Whether the gate tick below has run for the mission in progress.
        // False from the mission-exit seam (and from startup) until a pass
        // runs with the simulation started; a hook that can run in between,
        // which means while a mission loads, asks the session directly
        // through the helpers below instead of trusting its cached flag
        // (#1661, include/session_gate_policy.h).
        static bool g_MpGateReconciledThisMission = false;
        // Set at the seam so the first tick of the next mission's simulation
        // is not held back by the re-assert throttle. Only a tick made with
        // the simulation started spends it: the frames right after the seam
        // still belong to the session being left, and an unthrottled pass
        // there would re-arm the patches the seam has just reverted.
        static bool g_MpGateReconcileDue = false;
        // One log line per mission when ODF-keyed or local-file behaviour
        // stands down online. Game thread only, like the gate itself.
        static bool g_SessionGateStandDownLogged = false;

        void NoteMpGateMissionLeft()
        {
            g_MpGateReconciledThisMission = false;
            g_MpGateReconcileDue = true;
            g_SessionGateStandDownLogged = false;
        }

        static void LogSessionGateStandDownOnce()
        {
            // Not before the gate has classified the session: a co-op
            // mission reads as an ordinary network game until then.
            if (g_SessionGateStandDownLogged || !g_MpGateReconciledThisMission)
                return;
            g_SessionGateStandDownLogged = true;
            Log(L"[MPGATE] network game with no co-op map and no gate lift: ODF teamFilter, legacyAI and "
                L"producer build menus take the stock path\n");
        }

        static bool SimFeatureActiveNow(bool cachedActive, bool localEnabled, CoopGameplay::Bit bit)
        {
            if (g_MpGateReconciledThisMission)
                return cachedActive;
            // In a network game this reads false for the whole load: the
            // version handshake resets the co-op session while the session
            // is not in game, so no mask is latched yet. Every machine gets
            // the same answer, stock, until the first tick; the co-op mask
            // takes over from there.
            const bool singlePlayer = CoopGameplay::SinglePlayer();
            return SessionGatePolicy::SimFeatureActive(
                false, cachedActive, singlePlayer, localEnabled,
                !singlePlayer && CoopGameplay::SessionAllows(bit));
        }

        bool TugCargoPostLoadFixActiveNow()
        {
            return SimFeatureActiveNow(g_TugCargoPostLoadFixActive, g_TugCargoPostLoadFixEnabled,
                                       CoopGameplay::TugCargoPostLoad);
        }

        bool AiOdfGameplayTuningActiveNow()
        {
            return SimFeatureActiveNow(g_AiOdfGameplayTuningActive, g_AiOdfGameplayTuningEnabled,
                                       CoopGameplay::AiOdfGameplayTuning);
        }

        bool OdfKeyedGameplayAllowed()
        {
            // Cheapest first: the co-op flag is one atomic load.
            if (CoopGameplay::CoopSession())
                return true;
            const bool singlePlayer = CoopGameplay::SinglePlayer();
            const bool allowed = SessionGatePolicy::OdfKeyedAllowed(
                singlePlayer, false, !singlePlayer && OsVersionHandshake::MpGateLiftActive());
            if (!allowed)
                LogSessionGateStandDownOnce();
            return allowed;
        }

        bool LocalFileGameplayAllowed()
        {
            const bool singlePlayer = CoopGameplay::SinglePlayer();
            const bool allowed = SessionGatePolicy::LocalFileGameplayAllowed(
                singlePlayer, !singlePlayer && OsVersionHandshake::MpGateLiftActive());
            // A co-op session legitimately runs the ODF-keyed half, so the
            // stand-down line would mislead there.
            if (!allowed && !CoopGameplay::CoopSession())
                LogSessionGateStandDownOnce();
            return allowed;
        }

        // Slow re-assert cadence for the gate. A net id change reconciles
        // immediately regardless; this only bounds how long a patch site the
        // engine rewrote underneath us can stay out of sync.
        constexpr ULONGLONG kMpGateReassertMs = 250;

        // The gate's driver. Until now the only caller of
        // RefreshRegisteredMpGatedFeatures was ChunkEffectSimulateHook, which
        // runs only while debris is simulating -- so a byte-patched
        // SinglePlayer feature armed before a network game started stayed armed
        // until that match's first explosion. This is called from the Ogre
        // world-queue update as well, which runs every rendered frame whether or
        // not anything has blown up, and reconciles the instant the net id moves.
        void TickMpGateReconcile()
        {
            static uint16_t s_LastNetId = 0;
            static ULONGLONG s_LastReconcileTick = 0;

            // Only reconcile while a mission world exists. Some registry
            // entries write executable bytes (the crouch branch, the turbo
            // hooks), and this must not pull those writes earlier than the
            // chunk-effect driver already did: on Steam a .text write before
            // the runtime has settled trips SteamStub's integrity check. The
            // net id is deliberately NOT sampled into s_LastNetId here, so a
            // change that happened in the shell still reconciles on the first
            // frame of the mission that follows.
            if (!SatelliteWorldIsLive())
                return;

            const uint16_t netId = ReadLocalPlayerNetIdValue();
            const ULONGLONG now = GetTickCount64();
            const bool netIdChanged = netId != s_LastNetId;

            int runState = 0;
            const bool simulationStarted =
                TryReadBzrRunState(runState) && runState == kBzrRunStateStarted;
            const bool firstPassOfMission = g_MpGateReconcileDue && simulationStarted;

            if (!netIdChanged &&
                !firstPassOfMission &&
                s_LastReconcileTick != 0 &&
                now - s_LastReconcileTick < kMpGateReassertMs)
            {
                return;
            }

            if (netIdChanged)
            {
                Log(L"[MPGATE] net id %u -> %u; reconciling SinglePlayer-tier features (%hs)\n",
                    static_cast<unsigned>(s_LastNetId),
                    static_cast<unsigned>(netId),
                    netId == 0 ? "single-player" : "network game");
            }

            s_LastNetId = netId;
            s_LastReconcileTick = now;
            RefreshMpGatedFeaturesNow();
            // Only a pass made while the simulation runs counts for the
            // mission: a pass in the frames after the exit seam still sees
            // the session that is ending.
            if (simulationStarted)
            {
                g_MpGateReconcileDue = false;
                g_MpGateReconciledThisMission = true;
            }
        }

        // One classified pass: the co-op gate is classified before the
        // refreshes read it, and the host latches what they recorded after.
        void RefreshMpGatedFeaturesNow()
        {
            CoopGameplay::BeginRefreshPass();
            RefreshRegisteredMpGatedFeatures();
            CoopGameplay::EndRefreshPass();
        }
    }

    using namespace Hooks;

    // Re-apply the feature behind a settings row from the freshly written
    // ini. Latched initializers get their latch cleared and re-run, which
    // deliberately preserves the documented precedence chain (legacy cfg and
    // env overrides still win over the ini baseline).
    void ApplyShimSettingLive(ShimSettingApplyGroup group)
    {
        switch (group)
        {
        case ShimSettingApplyGroup::GlobalImprovement:
            InitializeGlobalImprovementConfig();
            break;
        case ShimSettingApplyGroup::UnderAttackAlert:
            g_UnderAttackAlertConfigInitialized = false;
            InitializeUnderAttackAlertConfig();
            break;
        case ShimSettingApplyGroup::TargetReticle:
            g_TargetReticlePopupConfigInitialized = false;
            InitializeTargetReticlePopupConfig();
            break;
        case ShimSettingApplyGroup::JetFlames:
            g_JetFlamesConfigInitialized = false;
            InitializeJetFlamesConfig();
            break;
        case ShimSettingApplyGroup::UnitVo:
            g_UnitVoConfigInitialized = false;
            InitializeUnitVoConfig();
            break;
        case ShimSettingApplyGroup::GlobalTurbo:
            g_GlobalTurboConfigInitialized = false;
            InitializeGlobalTurboConfig();
            break;
        case ShimSettingApplyGroup::NoDamageSlowdown:
            ReloadNoDamageSlowdownConfig();
            break;
        case ShimSettingApplyGroup::Headlights:
            ReapplyHeadlightConfigFromUserConfig();
            break;
        case ShimSettingApplyGroup::PilotFlashlight:
            g_PilotFlashlightConfigInitialized = false;
            InitializePilotFlashlightConfig();
            break;
        case ShimSettingApplyGroup::HudFeedback:
            HudFeedback::ReloadConfig();
            break;
        case ShimSettingApplyGroup::ContextualHud:
            ContextualHud::ReloadConfig();
            break;
        case ShimSettingApplyGroup::HudPalette:
            HudPalette::ReloadConfig();
            break;
        case ShimSettingApplyGroup::BzrNetRoute:
            // Only the route preference re-applies live; the port is latched on
            // the first pass because the engine overwrites that variable with
            // the port it actually bound.
            InitializeBzrNetConfig();
            break;
        case ShimSettingApplyGroup::RenderProfile:
            RenderProfiles::ReloadRenderProfileConfig();
            break;
        case ShimSettingApplyGroup::LiveEngineToggle:
            InitializeHopOutAttackAlertConfig();
            AudioOutput::ReloadConfig();
            InitializeSatelliteVisibilityFixConfig(false);
            SunFlash::ReloadConfig();
            ScreenFlash::ReloadConfig();
            SatelliteTerrain::ReloadConfig();
            CameraShake::ReloadConfig();
            ReloadLaserSightConfig();
            LocalDamage::RequestReload();
            SpPlayerPaint::RequestReload();
            ReloadGameSpeedConfig();
            ReloadFrameLimitConfig();
            ReloadDx11SsaoConfig();
            ReloadDx11CinematicLookConfig();
            ReloadDx11BrightnessConfig();
            ReloadDx11HdrPipelineConfig();
            ReloadDx11HdrOutputConfig();
            PhotoMode::ReloadConfig();
            ReloadDx11VolumetricFogConfig();
            ReloadDx11SoftParticlesConfig();
            ReloadDx11SsrConfig();
            break;
        case ShimSettingApplyGroup::SteamLauncher:
            SyncSteamLauncherProxy();
            break;
        case ShimSettingApplyGroup::CustomizeShip:
            SpPlayerPaint::RequestReload();
            break;
        case ShimSettingApplyGroup::ReadOnNextUse:
        case ShimSettingApplyGroup::RestartRequired:
        case ShimSettingApplyGroup::MenuAccessibility: // applied by the Options screens themselves
            break;
        }
    }
}
