#include "native_hud_runtime.h"
#include "menu_theme.h"
#include "hud_feedback.h"
#include "contextual_hud.h"
#include "hud_palette.h"
#include "hud_visibility.h"
#include "geometry_contact_test.h"
#include "mesh_impact.h"
#include "bzr_hooks.h"
#include "env_switch_table.h"
#include "bool_token.h"
#include "bzr_object_layout.h"
#include "bzr_hooks_internal.h"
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
#include "planet_environment.h"
#include "gpu_instancing.h"
#include "gpu_skinning.h"
#include "local_damage.h"
#include "sp_player_paint.h"
#include "soak_telemetry.h"
#include "mode_stress_driver.h"
#include "mp_vehicle_preview_fix.h"
#include "steam_public_listing.h"
#include "steam_tunnel_join.h"
#include "shim_log.h"
#include "x86_length.h"
#include "ogre_shader_cache.h"
#include "ogre_script_import_cache.h"
#include "resource_walk_stat_cache.h"
#include "ogre_enhanced_light_selection.h"
#include "d3d11_constant_lookup_cache.h"
#include "d3d_compile_cache.h"
#include "render_effect_intent.h"
#include "render_profile_runtime.h"
#include "native_ui.h"
#include "../engine/native_ui_validation.h"
#include "ogre_animation_profiler.h"
#include "ogre_profiler_algorithms.h"
#include "weapon_convergence.h"
#include "weapon_presentation_hooks.h"
#include "weapon_presentation_native.h"
#include "scene_mutation_drain.h"
#include "headlight_falloff.h"
#include "shadow_far_distance.h"
#include "sun_flash.h"
#include "chunk_batch_invalidation.h"
#include "ai_range_policy.h"
#include "lcbench_safety_policy.h"
#include "hook_engine.h"
#include "memory_access.h"
#include "ui_performance.h"
#include "openshim_events.h"
#include "player_kill_trace.h"
#include "net_optimizer.h"
#include "os_version_handshake.h"
#include "pond_class_label.h"
#include "tracked_vehicle_class.h"
#include "walker_free_head.h"
#include "mru_class.h"
#include "handle_sequence_check_install.h"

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

    void* g_BzrnetHostObj   = nullptr;
    void* g_BzrnetClientObj = nullptr;

    uint32_t g_BanFlag = 0;
    float g_TurretAimPitchMultiplier = 0.5f;
    float g_TurretAimPitchMultiplierEnhanced = 0.95f;

    void* g_BzrFn_VehicleFixPre = nullptr;
    void* g_BzrFn_VehicleFixOrig = nullptr;

    BzrString g_BzrnetLabel1 = {};
    BzrString g_BzrnetLabel2 = {};
    BzrString g_BzrnetLabel3 = {};
    BzrString g_BzrnetLabel4 = {};

    using FnAutoLoadShellGame = int(__cdecl*)();
    using FnLoadGameByPath = int(__cdecl*)(const char* path, char* outName, int outNameLen);
    using FnFinalizeQueuedLoad = void(__cdecl*)();
    using FnChunkEffectSimulate = void(__thiscall*)(void* self, float dt);

    void** g_BzrPtr_945478 = nullptr;
    void** g_BzrPtr_94548C = nullptr;
    void** g_BzrPtr_94555C = nullptr;
    void** g_BzrPtr_9456D0 = nullptr;
    void** g_BzrPtr_94557C = nullptr;
    void** g_BzrPtr_920168 = nullptr;
    uint8_t* g_BzrPtr_CurrentUser = nullptr;

    FnVehicleListSet g_BzrFn_VehicleListSet = nullptr;      // 0x0076B7A0
    FnVehicleListFinalize g_BzrFn_VehicleListFinalize = nullptr; // 0x0076BA00
    FnVehicleListLoad g_BzrFn_VehicleListLoad = nullptr;    // 0x00766900
    FnVehicleListStep g_BzrFn_VehicleListRefresh1 = nullptr; // 0x007A3F80
    FnVehicleListStep g_BzrFn_VehicleListRefresh2 = nullptr; // 0x007A4070

    FnUiButtonCtor g_BzrFn_ButtonCtor = nullptr; // 0x007C2480
    FnUiLabelCtor g_BzrFn_LabelCtor  = nullptr; // 0x007CC390
    FnUiOverlayCtor g_BzrFn_OverlayCtor = nullptr; // 0x007D1CC0
    FnUiTextEntryCtor g_BzrFn_TextEntryCtor = nullptr; // 0x007CF410
    FnUiSelectlistCtor g_BzrFn_SelectlistCtor = nullptr; // 0x007C9DE0
    FnUiSelectlistSetItem g_BzrFn_SelectlistSetItem = nullptr; // 0x007CABF0
    FnUiSetCb g_BzrFn_TextEntrySetEnterCb = nullptr; // 0x007CF940
    FnUiSetStr g_BzrFn_TextEntryAppendText = nullptr; // 0x007CF980
    FnUiTextEntryAppendChar g_BzrFn_TextEntryAppendChar = nullptr; // 0x007CFA70
    FnUiTextEntryClear g_BzrFn_TextEntryClear = nullptr; // 0x007CF9F0
    void (__thiscall* g_BzrFn_TextEntrySetInputLimit)(void*, int) = nullptr; // 0x00795BD0
    FnUiSetCb g_BzrFn_SelectlistSetOnSelect = nullptr; // 0x007CB3E0
    FnUiSetStr g_BzrFn_SetTextureOff = nullptr; // 0x007D2870
    FnUiSetStr g_BzrFn_SetTextureOver = nullptr; // 0x007C2F10
    FnUiSetStr g_BzrFn_SetTextureOn = nullptr; // 0x007C2E80
    FnUiSetStr g_BzrFn_SetButtonLabel = nullptr; // 0x007C2950
    FnUiSetFloat g_BzrFn_SetButtonTextScale = nullptr; // 0x007C30E0 (stock options buttons use 1.3)
    FnUiSetStr g_BzrFn_SetTooltip = nullptr; // 0x007CC660
    FnUiSetInt g_BzrFn_LabelState = nullptr; // 0x007CC5C0
    FnUiSetCb g_BzrFn_SetOnClick = nullptr; // 0x007C23E0
    FnUiSetCb g_BzrFn_SetOnHover = nullptr; // 0x007C23C0
    FnUiSetActive g_BzrFn_UiSetActive = nullptr; // 0x007D3310
    FnUiAddChild g_BzrFn_AddChild = nullptr; // 0x007D2110
    FnUiDialogAction g_BzrFn_UiDialogSetEnabled = nullptr; // 0x007C9170
    FnUiDialogAction g_BzrFn_UiDialogAdvance = nullptr; // 0x007C7930

    FnGetSelected g_BzrFn_GetSelected = nullptr; // 0x007CB1A0
    FnCommandHandler g_BzrFn_CommandHandler = nullptr; // 0x006247A0
    FnHelpLog g_BzrFn_HelpLog = nullptr; // 0x00821390
    FnHelpUi g_BzrFn_HelpUi = nullptr;   // 0x007A47B0
    FnBanLookup g_BzrFn_BanLookup = nullptr; // 0x005771B0
    FnIsHost g_BzrFn_IsHost = nullptr; // 0x00572A60
    static FnAutoLoadShellGame g_BzrFn_AutoLoadShellGame = nullptr; // 0x004FDAB0
    static FnLoadGameByPath g_BzrFn_LoadGameByPath = nullptr; // 0x004FDFE0 (_load_bzone_game)
    FnLoadScreenPrep g_BzrFn_LoadScreenPrep = nullptr; // 0x0078BB00
    static FnFinalizeQueuedLoad g_BzrFn_FinalizeQueuedLoad = nullptr; // 0x005D4980
    FnSetShellState g_BzrFn_SetShellState = nullptr; // 0x00434170
    FnBzrStringCtorFromCStr g_BzrFn_BzrStringCtorFromCStr = nullptr; // 0x00416EF0
    FnBzrStringDtor g_BzrFn_BzrStringDtor = nullptr; // 0x00416F30
    FnLoadScreenClearSelection g_BzrFn_LoadScreenClearSelection = nullptr; // 0x00482860
    FnChunkResolve g_BzrFn_ChunkResolve = nullptr; // 0x004E3620
    FnGetLocalPlayerNetId g_BzrFn_GetLocalPlayerNetId = nullptr;
    FnNetPlayerSetData g_BzrFn_NetPlayerSetData = nullptr;
    FnNetPlayerSetFlagBuffer g_BzrFn_NetPlayerSetFlagBuffer = nullptr;
    FnSetMyFlag g_BzrFn_SetMyFlag = nullptr;
    FnBuildItemInit g_BzrFn_InitBuildItem = nullptr; // 0x0049F5C0
    FnBuildItemCleanup g_BzrFn_CleanupBuildItem = nullptr; // 0x0049F880
    FnEngineFlameAddFlame g_BzrFn_EngineFlameAddFlame = nullptr;
    FnEngineFlameControl g_BzrFn_EngineFlameControl = nullptr;
    FnEngineFlameSubmit g_BzrFn_EngineFlameSubmit = nullptr;
    FnEngineFlameResolveTexture g_BzrFn_EngineFlameResolveTexture = nullptr;
    FnHudSpriteLookup g_BzrFn_HudSpriteLookup = nullptr;
    FnGetTeamNum g_BzrFn_GetTeamNum = nullptr;
    static FnChunkEffectSimulate g_BzrFn_ChunkEffectSimulate = nullptr;
    FnLegacyWorldUpdateRenderQueue g_BzrFn_LegacyWorldUpdateRenderQueue = nullptr;
    // GameObject::GetHandle, resolved by ResolveBzrHooks from scripts/patches.json
    // ("GameObject::GetHandle"); 0 until then, and every caller stands down on 0.
    uintptr_t g_GameObjectGetHandleAddr = 0;

    // Resolved by ResolveBzrHooks from scripts/patches.json
    // ("GameObject::FromObj76"); null until then, and every caller checks.
    FnResolveObj76GameObject g_BzrFn_ResolveObj76GameObject = nullptr;
    FnKeyConfigSetKey g_BzrFn_KeyConfigSetKey = nullptr;
    static FnWriteInputMapKey g_BzrFn_WriteInputMapKey = nullptr;
    FnMapKeyNameFromCode g_BzrFn_MapKeyNameFromCode = nullptr;
    FnReloadGameKeyMap g_BzrFn_ReloadGameKeyMap = nullptr;
    FnAIBuildConstructionEnd g_BzrFn_AIBuildConstructionEnd = nullptr;
    FnAIBuildReservedAreaRemove g_BzrFn_AIBuildReservedAreaRemove = nullptr;
    FnAISpentCreditRefund g_BzrFn_AISpentCreditRefund = nullptr;
    FnUnitsSOrderStop g_BzrFn_UnitsSOrderStop = nullptr;
    FnAIBuildUnassignedCCAdd g_BzrFn_AIBuildUnassignedCCAdd = nullptr;
    BuildItem* g_BzrBuildMenuRoot = nullptr;
    bool g_IsSteamExe = false;

    // Formerly an anonymous namespace. A named one plus the using-directive
    // after its closing brace keeps every lookup identical, and lets the
    // translation units split out of this file (declared in
    // bzr_hooks_internal.h) share what they need. Anything meant to stay
    // file-local is `static`.
    namespace Hooks
    {

		constexpr long kQuakeReplayFadeSecondsMin = 1;
		constexpr long kQuakeReplayFadeSecondsMax = 60;

        constexpr ULONGLONG kSteamChunkCreateHookSettleDelayMs = 15000;

        static constexpr DWORD kVehicleSkinningTraceIntervalMsDefault = 5000;
        static constexpr DWORD kVehicleSkinningTraceIntervalMsMin = 100;
        static constexpr DWORD kVehicleSkinningTraceIntervalMsMax = 60000;
        static constexpr long kVehicleSkinningTraceBudgetDefault = 64;
        // Resolved by ResolveBzrHooks from scripts/patches.json
        // ("PlayGlobalSound"); null until then, and the caller checks.
        FnPlayGlobalSound g_BzrFn_PlayGlobalSound = nullptr;

        static uint32_t ClampChunkProxyCapacity(long value)
        {
            if (value < 8)
                return 8;
            if (value > 512)
                return 512;
            return static_cast<uint32_t>(value);
        }

        static float ClampChunkProxySize(float value)
        {
            if (value < 0.25f)
                return 0.25f;
            if (value > 20.0f)
                return 20.0f;
            return value;
        }

        static uint32_t ClampChunkTraceEntryLimit(long value)
        {
            if (value < 1)
                return 1;
            if (value > 32)
                return 32;
            return static_cast<uint32_t>(value);
        }

        static uint32_t ClampSatelliteVisibilityObjectLimit(long value)
        {
            if (value < 8)
                return 8;
            if (value > 256)
                return 256;
            return static_cast<uint32_t>(value);
        }

        static DWORD ClampSatelliteVisibilityLogInterval(long value)
        {
            if (value < 100)
                return 100;
            if (value > 10000)
                return 10000;
            return static_cast<DWORD>(value);
        }

        static constexpr long kDamageRevealTraceBudgetDefault = 400;

        static constexpr long kPlayerKillTraceBudgetDefault = 256;
        static constexpr long kPlayerKillTraceBudgetMax = 4096;

        // The event layer's per-frame driver. Order matters: session
        // transitions and derived kills are published first so they land in the
        // same drain as everything the engine published during this frame.
        static void TickOpenShimEventLayer()
        {
            TickCareerSessionState();
            TickAiBuildLedgerTrace();
            TickOdfIndexWorldEdge();
            TickCareerPendingVictims();
            DispatchPendingEvents();
        }

    }
    using namespace Hooks;

    // Puts every piece of per-process hook state back to its resting value
    // before ResolveBzrHooks binds addresses and reads configuration.
    // Also re-derives the pointers that come from already-installed detour
    // trampolines. Runs after g_IsSteamExe is set.
    void ResetBzrHookRuntimeState()
    {
        NativeHud::Runtime::SetAdapterCapabilities(0);
        ResetWeaponPresentationState();
        GeometryContactTest::Clear();
        MeshImpact::Clear();
        g_BzrFn_EngineFlameAddFlame = nullptr;
        g_BzrFn_EngineFlameControl = nullptr;
        g_BzrFn_EngineFlameSubmit = nullptr;
        g_BzrFn_EngineFlameResolveTexture = nullptr;
        g_BzrFn_GetTeamNum = nullptr;
        g_BzrFn_ChunkEffectSimulate = nullptr;
        g_BzrFn_DynamicGeometryPrepare = g_DynamicGeometryPrepareDetour.trampoline
            ? reinterpret_cast<FnDynamicGeometryPrepare>(
                g_DynamicGeometryPrepareDetour.trampoline)
            : nullptr;
        g_BzrFn_LegacyWorldUpdateRenderQueue = nullptr;
        g_BzrFn_GetPlayerHandle = nullptr;
        g_BzrFn_GameObjectGetObjByHandle = nullptr;
        g_BzrFn_PersonSimulate = nullptr;
        g_BzrFn_ShieldTowerSimulateOriginal = nullptr;
        g_BzrFn_MagnetMineSimulateOriginal = nullptr;
        g_BzrFn_ProximityMineSimulateOriginal = nullptr;
        g_BzrFn_MineSimulate = nullptr;
        g_BzrFn_BuildingSimulate = nullptr;
        g_BzrFn_SprayBuildingSimulateOriginal = nullptr;
        g_BzrFn_ShieldTowerPowerUpdate = nullptr;
        g_BzrFn_GameObjectFriendP = nullptr;
        g_BzrFn_GameObjectEnemyP = nullptr;
        g_BzrFn_MatrixInverse = nullptr;
        g_BzrFn_VectorTransform = nullptr;
        g_BzrFn_CollisionRangeSearch = nullptr;
        g_BzrFn_RangeResultsGetNext = nullptr;
        g_BzrFn_OverlayCtor = nullptr;
        g_BzrFn_UiSetActive = nullptr;
        ResetOptionsUiResolvedState();
        g_BzrFn_KeyConfigSetKey = nullptr;
        g_BzrFn_WriteInputMapKey = nullptr;
        g_BzrFn_MapKeyNameFromCode = nullptr;
        g_BzrFn_ReloadGameKeyMap = nullptr;
        g_BzrFn_RecordDeath = g_RecordDeathDetour.trampoline
            ? reinterpret_cast<FnRecordDeath>(g_RecordDeathDetour.trampoline)
            : nullptr;
        g_BzrFn_ChunkEffectCreateChunk = g_ChunkEffectCreateChunkDetour.trampoline
            ? reinterpret_cast<FnChunkEffectCreateChunk>(g_ChunkEffectCreateChunkDetour.trampoline)
            : nullptr;
        g_BzrFn_ChunkEffectCreateChunklet = g_ChunkEffectCreateChunkletDetour.trampoline
            ? reinterpret_cast<FnChunkEffectCreateChunklet>(g_ChunkEffectCreateChunkletDetour.trampoline)
            : nullptr;
        g_BzrFn_ChunkEffectPartialFragment = g_ChunkEffectPartialFragmentDetour.trampoline
            ? reinterpret_cast<FnChunkEffectFragmentObject>(g_ChunkEffectPartialFragmentDetour.trampoline)
            : nullptr;
        g_BzrFn_ChunkEffectFullFragment = g_ChunkEffectFullFragmentDetour.trampoline
            ? reinterpret_cast<FnChunkEffectFragmentObject>(g_ChunkEffectFullFragmentDetour.trampoline)
            : nullptr;
        g_JumpSnipeProbeInstalled = false;
        g_EngineFlamePrimaryManager = nullptr;
        g_EngineFlameSecondaryManager = nullptr;
        g_EngineFlameVtableHooksInstalled = false;
        g_BzrFn_FlagDisplaySubmitOriginal = nullptr;
        g_MultiplayerFlagRenderHookInstalled = false;
        g_MultiplayerFlagRenderHookFailureLogged = false;
        g_MultiplayerFlagRendererLoggedReady = false;
        g_MultiplayerFlagRenderSets.clear();
        g_EngineFlameVariantsInitialized = false;
        g_EngineFlameVariantsInitAttempted = false;
        g_EngineFlameSecondaryVariantsCloned = false;
        ResetEngineFlameOdfColors();
        g_EngineFlamePrimaryBlueTexture = 0;
        g_EngineFlamePrimaryRedTexture = 0;
        g_EngineFlamePrimaryGreenTexture = 0;
        g_EngineFlamePrimaryOrangeTexture = 0;
        g_EngineFlamePrimaryBlackDogTexture = 0;
        g_LoggedEngineFlameTargetFailure = false;
        g_LoggedEngineFlameVtableHook = false;
        g_BzrFn_InitBuildItem = nullptr;
        g_BzrFn_CleanupBuildItem = nullptr;
        g_BzrBuildMenuRoot = nullptr;
        g_BzrFn_GetLocalPlayerNetId = nullptr;
        g_BzrFn_NetPlayerSetData = nullptr;
        g_CareerStatsMpHookInstalled = (g_RecordDeathDetour.trampoline != nullptr);
        g_CareerStatsMpHookInstallAttempted = g_CareerStatsMpHookInstalled;
        g_CareerStatsMpHookMismatchLogged = false;
        g_CareerStatsMpHookFirstAttemptTick = 0;
        g_CareerStatsMpHookLastAttemptTick = 0;
        g_JumpSnipeProbeLogState = {};
        g_ProducerBuildMenuConfig = {};
        ResetProducerBuildMenuRuntime();
        g_AiTuningCache = {};
        g_ShieldTowerTeamFilterCache = {};
        g_MagnetMineTeamFilterCache = {};
        g_ProximityMineTeamFilterCache = {};
        g_CalcRangeCraftHookInstalled = false;
        g_ScrapPathScoreHookInstalled = false;
        g_BzrFn_RecycleTaskDoGotoScrap =
            g_RecycleTaskDoGotoScrapDetour.trampoline
                ? reinterpret_cast<FnRecycleTaskDoGotoScrap>(
                    g_RecycleTaskDoGotoScrapDetour.trampoline)
                : nullptr;
        g_ScrapRetargetHookInstalled =
            (g_BzrFn_RecycleTaskDoGotoScrap != nullptr);
        g_BzrFn_CalcRangeCraft = nullptr;
        g_BzrFn_AttackTaskDoState = g_AttackTaskDoStateDetour.trampoline
            ? reinterpret_cast<FnAttackTaskDoState>(g_AttackTaskDoStateDetour.trampoline)
            : nullptr;
        g_BzrFn_TerrainGetIntersection =
            g_BzrFn_AttackTaskDoState && TerrainGetIntersectionAddr() != 0
            ? reinterpret_cast<FnTerrainGetIntersection>(TerrainGetIntersectionAddr())
            : nullptr;
        g_AttackTaskDoStateHookInstalled =
            g_BzrFn_AttackTaskDoState && g_BzrFn_TerrainGetIntersection;
        g_RetargetPeriodHooksInstalled = false;
        g_ConstructorRemoteBuildFixMismatchLogged = false;
        g_BzrFn_OffensiveProcessDoSubTask = nullptr;
        g_BzrFn_GunTowerProcessDoSubTask = nullptr;
        g_BzrFn_TurretTankProcessDoSubTask = nullptr;
        g_BzrFn_GetGameTime = nullptr;
        g_BzrFn_FindPlanForObject = nullptr;
        g_BzrFn_AiPathGetLength = nullptr;
        g_BzrFn_AiPathDelete = nullptr;
        g_BzrFn_AIUnitRemove = nullptr;
        g_BzrFn_AIBuildConstructionEnd = nullptr;
        g_BzrFn_AIBuildReservedAreaRemove = nullptr;
        g_BzrFn_AISpentCreditRefund = nullptr;
        g_BzrFn_UnitsSOrderStop = nullptr;
        g_BzrFn_AIBuildUnassignedCCAdd = nullptr;
        g_ChunkEffectCreateHooksInstalled =
            g_ChunkEffectCreateChunkDetour.trampoline &&
            g_BzrFn_ChunkEffectCreateChunk &&
            g_ChunkEffectCreateChunkletDetour.trampoline &&
            g_BzrFn_ChunkEffectCreateChunklet;
        g_ChunkEffectCreateHooksLogged = false;
        g_AllowUnsafeSteamChunkCreateHooks =
            EnvFlagEnabled("OPENSHIM_UNSAFE_CHUNK_CREATE_HOOKS") ||
            EnvFlagEnabled("BZR_UNSAFE_CHUNK_CREATE_HOOKS");
        g_ChunkEffectCreateHooksWaitLogged = false;
        g_ChunkEffectCreateHooksMismatchLogged = false;
        g_ChunkEffectCreateHooksReadyTick =
            GetTickCount64() + (g_IsSteamExe ? kSteamChunkCreateHookSettleDelayMs : 0);
        g_ConstructorRemoteBuildFixInstalled = false;
        g_ShieldTowerSimulateHookInstalled = false;
        g_MagnetMineSimulateHookInstalled = false;
        g_ProximityMineSimulateHookInstalled = false;
        g_BzrFn_ScriptCanBuildOriginal = g_ScriptCanBuildDetour.trampoline
            ? reinterpret_cast<FnScriptProducerPredicate>(g_ScriptCanBuildDetour.trampoline)
            : nullptr;
        g_BzrFn_ScriptIsBusyOriginal = g_ScriptIsBusyDetour.trampoline
            ? reinterpret_cast<FnScriptProducerPredicate>(g_ScriptIsBusyDetour.trampoline)
            : nullptr;
        g_ProducerScriptPredicateHooksInstalled =
            g_BzrFn_ScriptCanBuildOriginal && g_BzrFn_ScriptIsBusyOriginal;
		g_BriefingPageStrideFixInstalled = false;
		g_MultiRenderCountClampLogBudget = 8;
		g_MagnetZeroRangeLogBudget = 8;
		g_QuakeReplayFadeInstalled = false;
		g_QuakeReplayArmed = 0;
		g_BzrFn_EarthQuakeSimulateOriginal = g_EarthQuakeSimulateDetour.trampoline
			? reinterpret_cast<FnEarthQuakeSimulate>(g_EarthQuakeSimulateDetour.trampoline)
			: nullptr;
		g_TargetCamSatelliteFixInstalled = false;
		g_TargetCamSatelliteLogBudget = 8;
		g_SniperEjectAimFixInstalled = false;
		g_SniperEjectAimLogCount = 0;
		g_CinematicSatelliteZoomFixInstalled = false;
		g_CinematicSatelliteZoomLogBudget = 8;
		g_SprayBuildingSimulateHookInstalled = false;
		g_BzrFn_SprayEmitterBuildOriginal = nullptr;
		g_TugCargoPostLoadFixInstalled = false;
		g_TugCargoPostLoadLogBudget = 16;
		g_ConstructorRecycleStaleTargetFixInstalled = false;
		g_ConstructorRecycleStaleTargetMismatchLogged = false;
		g_ConstructorRecycleStaleTargetLogBudget = 16;
		g_ConstructorBuildOrderPathFixInstalled = false;
		g_ConstructorBuildOrderGoalFixInstalled = false;
		g_ConstructorBuildOrderLogBudget = 16;
		g_ApcAlliedTargetDeployFixInstalled = false;
        g_AttackRevealTraceBudget = kAttackRevealTraceBudgetDefault;
        g_PilotCarrierNullLoggedObjects.clear();
        g_NeutralAttackOrderLogBudget = 16;
        g_AipResolveTraceBudget = 512;
        g_AipPrereqCensusEmitted = 0;
        g_AiExtraMakerPairs.clear();
        g_AiMultiProducerMakerLogBudget = 64;
        g_LastKnownQueuedMissionName[0] = '\0';
        g_HudSpriteRectTableBase = nullptr;
        g_HudSpriteRectTableDiscoveryAttempted = false;
        g_HudSpriteRectTableDiscoveryLastTick = 0;
        g_HudSpriteOriginalEntries.clear();
        g_HudSpriteHiddenEntries.clear();
        g_HudSpriteOriginalEntriesByAddress.clear();
        g_HudSpriteHiddenAddresses.clear();
        g_HudSpriteCachedPanelAddresses.clear();
        g_HudSpriteFallbackDiscoveryAttempted = false;
        g_HudSpriteFallbackDiscoveryLastTick = 0;
        g_HudSpriteRectTableDiscoveryBackoffMs = 0;
        g_HudSpriteFallbackDiscoveryBackoffMs = 0;
        g_LegacyTankAiEnabled = kLegacyTankAiEnabledDefault;
        g_HowitzerVolleyEnabled = kHowitzerVolleyEnabledDefault;
        g_HowitzerUndeployedRetaliationFixEnabled =
            !(EnvFlagEnabled("OPENSHIM_DISABLE_HOWITZER_DEPLOY_FIX") ||
              EnvFlagEnabled("BZR_DISABLE_HOWITZER_DEPLOY_FIX"));
        RefreshHowitzerUndeployedRetaliationFixState();
        g_OwnedObjectRevealFixEnabled = kOwnedObjectRevealFixEnabledDefault;
        RefreshOwnedObjectRevealFixState();
        g_OwnedObjectRevealTraceBudget = kOwnedObjectRevealTraceBudgetDefault;
        g_WeaponMaskCarrierBiasEnabled = kWeaponMaskCarrierBiasEnabledDefault;
        g_Turre