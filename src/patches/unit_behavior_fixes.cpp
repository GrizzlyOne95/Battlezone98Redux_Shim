// unit_behavior_fixes.cpp
// BZR Open Shim - stock unit behaviour fixes: base Producer script
// predicates, the Splinter undead gate, tug cargo post-load deploy, the
// constructor recycle stale target, APC allied-target deploy and the
// constructor remote-build death cleanup, split out of bzr_hooks.cpp.
#include "bzr_hooks.h"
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
#include "mp_vehicle_preview_fix.h"
#include "shim_log.h"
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
#include "sun_flash.h"
#include "chunk_batch_invalidation.h"
#include "ai_range_policy.h"
#include "lcbench_safety_policy.h"
#include "hook_engine.h"
#include "mp_splinter_sync_install.h"
#include "ui_performance.h"
#include "openshim_events.h"
#include "player_kill_trace.h"
#include "net_optimizer.h"
#include "pond_class_label.h"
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
	FnSprayBuildingSimulate g_BzrFn_SprayBuildingSimulateOriginal = nullptr;
    FnAIUnitRemove g_BzrFn_AIUnitRemove = nullptr;

	using FnCraftUndeploy = void(__fastcall*)(void* craft);

    using FnProducerPredicate = bool(__thiscall*)(void* thisPtr);

	static FnTugPostLoad g_BzrFn_TugPostLoadOriginal = nullptr;

	static FnRigProcessCleanUState2 g_BzrFn_RigProcessCleanUState2Original = nullptr;

	static FnGameObjectHandleGetObj g_BzrFn_GameObjectHandleGetObj = nullptr;

    namespace Hooks
    {
        bool g_ConstructorRemoteBuildFixInstalled = false;
        bool g_ConstructorRemoteBuildFixMismatchLogged = false;
        InlineDetour32 g_ScriptCanBuildDetour = {};
        InlineDetour32 g_ScriptIsBusyDetour = {};
        FnScriptProducerPredicate g_BzrFn_ScriptCanBuildOriginal = nullptr;
        FnScriptProducerPredicate g_BzrFn_ScriptIsBusyOriginal = nullptr;
        bool g_ProducerScriptPredicateHooksInstalled = false;
        // [Fixes] ProducerScriptPredicates. Extends the script-facing CanBuild /
        // IsBusy predicates to base producers. Default on; switchable because it
        // changes what mission Lua observes. Single player only: in a network
        // game the hooks return the stock answer so every peer's script
        // branches the same way.
        bool g_ProducerScriptPredicateHooksEnabled = true;
		bool g_SprayBuildingSimulateHookInstalled = false;
		bool g_TugCargoPostLoadFixInstalled = false;
		bool g_TugCargoPostLoadFixEnabled = true;
		volatile long g_TugCargoPostLoadLogBudget = 16;
		bool g_ApcAlliedTargetDeployFixInstalled = false;
		bool g_ApcAlliedTargetDeployFixEnabled = true;
		bool g_ConstructorRecycleStaleTargetFixInstalled = false;
		bool g_ConstructorRecycleStaleTargetFixEnabled = true;
		bool g_ConstructorRecycleStaleTargetMismatchLogged = false;
		volatile long g_ConstructorRecycleStaleTargetLogBudget = 16;
		bool g_ConstructorBuildOrderFixEnabled = true;
		bool g_ConstructorBuildOrderPathFixInstalled = false;
		bool g_ConstructorBuildOrderGoalFixInstalled = false;
		volatile long g_ConstructorBuildOrderLogBudget = 16;
        bool g_SplinterUndeadFixEnabled = kSplinterUndeadFixEnabledDefault;
        volatile long g_SplinterUndeadTraceBudget = kSplinterUndeadTraceBudgetDefault;
        bool g_ConstructorRemoteBuildFixEnabled = kConstructorRemoteBuildFixEnabledDefault;
        volatile long g_ConstructorRemoteBuildTraceBudget = kConstructorRemoteBuildTraceBudgetDefault;

        // ScriptUtils::CanBuild/IsBusy accept the four legacy producer
        // signatures but omit the base Producer signature (PROD). The two
        // functions are adjacent in settled Redux 2.2.301 and are identical
        // on GOG and the settled Steam image. Addresses are engine_addresses
        // rows, bound when the hooks install.
        static uint32_t g_ScriptCanBuildAddr = 0;

        static uint32_t g_ScriptIsBusyAddr = 0;

        static uint32_t g_ProducerCanBuildAddr = 0;

        static uint32_t g_ProducerIsBusyAddr = 0;

        constexpr uint32_t kProducerClassSignature = 0x50524F44u; // 'PROD'

        constexpr size_t kScriptProducerPredicateDetourLen = 9;

        // Splinter (spraybomb) undead bug (#46). SprayBuilding::Simulate keeps
        // spinning its payload fire loop after the deployed splinter is damaged
        // below zero because it overrides Building::Simulate without preserving
        // the base destroyed/remove gate. GOG addresses re-derived via RTTI on
        // the live 2.2.301 exe (advisory-PDB VA 0x005242F0 had drifted):
        // Simulate is slot 15 of the SprayBuilding vtable (rows
        // SprayBuildingVtable, SprayBuildingSimulate, BuildingSimulate).
        constexpr size_t kSprayBuildingSimulateVtableIndex = 15;

        static uint32_t g_SprayBuildingVtableAddr = 0;

        static uint32_t g_SprayBuildingSimulateAddr = 0;

        static uint32_t g_BuildingSimulateAddr = 0;

		// Tug::PostLoad restores the cargo relationship but does not reconcile a
		// newly created/loaded tug's deployment state.  With cargo attached and
		// state==UNDEPLOYED, a later Deploy command starts the *load* transition
		// instead of the drop transition.  This is the native equivalent of the
		// long-standing Lua workaround `if HasCargo(tug) then Deploy(tug) end`.
		// PostLoad is slot 22 of the Tug primary vtable (rows TugVtable,
		// TugPostLoad).
		constexpr size_t kTugPostLoadVtableIndex = 22;

		static uint32_t g_TugVtableAddr = 0;

		static uint32_t g_TugPostLoadAddr = 0;

		constexpr size_t kTugDeployStateOffset = 0x228;

		constexpr size_t kTugControlBlockOffset = 0x230;

		constexpr size_t kTugControlDeployOffset = 0xE0;

		constexpr size_t kTugCargoOffset = 0x300;

		// Constructor recycle leaves the losing rig permanently deployed. Two
		// Constructors ordered onto the same building each run their own unbuild
		// countdown; the first to expire deletes the building, and the other is
		// left deployed for the rest of the mission, accepting orders it can never
		// act on.
		//
		// The only undeploy on the recycle path is in UnBuild::DoNear's completion
		// branch (0x0049EC50), reached when ConstructionRig::IsUnbuilding goes
		// false. A rig whose target died first never reaches it: the task reports
		// itself done on the next AI tick, RigProcess leaves the unbuild state, and
		// RigProcess::CleanUState2 (0x0049EE10) destroys the task before DoNear is
		// ticked again. CleanUState2 calls ConstructionRig::CancelUnbuild
		// (0x0049CDB0), so the unbuild handle is cleared correctly -- but nothing
		// undeploys the craft.
		//
		// The detour asks for the undeploy that the completion branch would have
		// asked for, and only when the recycle target no longer resolves, so every
		// other way of leaving this state stays stock.
		//
		// Reproduced with controls by reverse_engineering/run_lcroad_recycle.ps1.
		static uint32_t g_RigProcessCleanUState2Addr = 0;

		static uint32_t g_GameObjectHandleGetObjAddr = 0;

		constexpr size_t kRigProcessCleanUState2DetourLen = 6;

		constexpr size_t kRigProcessCraftOffset = 0x34;

		constexpr size_t kRigProcessUnbuildTargetHandleOffset = 0x3C;

		// Craft deploy state, same field as kCraftDeployStateOffset further down
		// this file; declared here because this fix sits above that declaration.
		constexpr size_t kCraftDeployStateOffsetEarly = 0x228;

		constexpr uint32_t kCraftDeployStateDeploying = 1;

		constexpr uint32_t kCraftDeployStateDeployed = 2;

		// Craft::Undeploy, vtable byte offset 0x64 (index 25). Confirmed live: the
		// slot resolves to 0x004AE330, which asks the control block for an undeploy
		// only while the craft is deployed (2) or still deploying (1).
		constexpr size_t kCraftUndeployVtableIndex = 0x64 / sizeof(void*);

		// APC::Simulate checks a selected target before its existing nearby-enemy
		// scan.  If that target is allied, both relation failures jump straight to
		// the "cannot deploy" result.  Retarget those two stock branches to the
		// existing no-target scan so a selected ally does not mask nearby enemies.
		// Rows ApcActualTeamRejectBranch / ApcPerceivedTeamRejectBranch guard
		// the stock jz rel32 bytes; ApcNoTargetScan is the new jump target.
		static uint32_t g_ApcActualTeamRejectBranchAddr = 0;

		static uint32_t g_ApcPerceivedTeamRejectBranchAddr = 0;

		static uint32_t g_ApcNoTargetScanAddr = 0;

		constexpr size_t kApcRejectBranchLen = 6; // jz rel32

		static uint8_t g_ApcActualTeamRejectOriginal[kApcRejectBranchLen] = {};

		static uint8_t g_ApcActualTeamRejectPatched[kApcRejectBranchLen] = {};

		static uint8_t g_ApcPerceivedTeamRejectOriginal[kApcRejectBranchLen] = {};

		static uint8_t g_ApcPerceivedTeamRejectPatched[kApcRejectBranchLen] = {};

        // Building::Simulate reads flags at [[this+0xF4]+0x14] and early-outs on
        // destroyed (0x1000000) / marked-for-remove (0x200) by dispatching the
        // stock explode/remove virtuals.
        constexpr size_t kBuildingStateBlockOffset = 0xF4;

        constexpr size_t kBuildingStateFlagsOffset = 0x14;

        constexpr uint32_t kBuildingDestroyedOrRemoveMask = 0x01000200u;

        constexpr size_t kAIUnitRemoveDetourLen = 11;

        static uint32_t g_AIUnitRemoveAddr = 0;

        static uint32_t g_AiGameInitialisedAddr = 0;

        static uint32_t g_AiTeamTableAddr = 0;

        static uint32_t g_AiTeamDataBaseAddr = 0;

        constexpr size_t kAiTeamDataStride = 0x1E0;

        constexpr size_t kUnitTypeOffset = 0x08;

        constexpr size_t kUnitTeamOffset = 0x10;

        constexpr size_t kUnitTypeAbilitiesOffset = 0x70;

        constexpr size_t kUnitAiConstructTypeOffset = 0x30;

        constexpr size_t kUnitAiConstructCostOffset = 0x34;

        constexpr size_t kUnitAiConstructingOffset = 0x38;

        constexpr size_t kUnitAiReservedAreaOffset = 0x3C;

        constexpr size_t kUnitAiAccountOffset = 0x40;

        constexpr uint32_t kConstructorAbilityMask = 0x2;

        struct ConstructorCleanupSnapshot
        {
            int teamId = 0;
            void* teamPtr = nullptr;
            uint32_t constructType = 0;
            uint32_t constructCost = 0;
            uint32_t constructing = 0;
            uint32_t reservedArea = 0;
            uint32_t account = 0;
        };

        static InlineDetour32 g_AIUnitRemoveDetour = {};

        static InlineDetour32 g_RigProcessCleanUState2Detour = {};

        static bool g_ApcAlliedTargetDeployPatchActive = false;

        static bool TryGetGameObjectClassSignature(void* objectPtr, uint32_t& outSignature)
        {
            outSignature = 0;
            if (!objectPtr)
                return false;

            using FnGetObjectClass = void* (__thiscall*)(void* classInterface);
            __try
            {
                void* classInterface =
                    reinterpret_cast<uint8_t*>(objectPtr) + 0x18;
                void** vtable = *reinterpret_cast<void***>(classInterface);
                if (!vtable || !vtable[0])
                    return false;

                void* objectClass =
                    reinterpret_cast<FnGetObjectClass>(vtable[0])(classInterface);
                if (!objectClass)
                    return false;

                outSignature = *reinterpret_cast<const uint32_t*>(
                    reinterpret_cast<const uint8_t*>(objectClass) + 0x14);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        static bool CallProducerPredicateForBaseProducer(int handle,
                                                         FnProducerPredicate predicate)
        {
            if (!predicate)
                return false;

            void* objectPtr = GameObjectFromHandleGog(handle);
            uint32_t signature = 0;
            if (!objectPtr ||
                !TryGetGameObjectClassSignature(objectPtr, signature) ||
                signature != kProducerClassSignature)
            {
                return false;
            }

            __try
            {
                return predicate(objectPtr);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        static bool __cdecl ScriptCanBuildProducerHook(int handle)
        {
            if (g_BzrFn_ScriptCanBuildOriginal &&
                g_BzrFn_ScriptCanBuildOriginal(handle))
            {
                return true;
            }
            if (!RefreshProducerScriptPredicatesState())
                return false;

            return CallProducerPredicateForBaseProducer(
                handle,
                reinterpret_cast<FnProducerPredicate>(g_ProducerCanBuildAddr));
        }

        static bool __cdecl ScriptIsBusyProducerHook(int handle)
        {
            if (g_BzrFn_ScriptIsBusyOriginal &&
                g_BzrFn_ScriptIsBusyOriginal(handle))
            {
                return true;
            }
            if (!RefreshProducerScriptPredicatesState())
                return false;

            return CallProducerPredicateForBaseProducer(
                handle,
                reinterpret_cast<FnProducerPredicate>(g_ProducerIsBusyAddr));
        }

        static bool ProducerPredicateAddressesBound()
        {
            static const bool bound = [] {
                const HookEngine::EngineRow rows[] = {
                    { "ScriptCanBuild", &g_ScriptCanBuildAddr },
                    { "ScriptIsBusy", &g_ScriptIsBusyAddr },
                    { "ProducerCanBuild", &g_ProducerCanBuildAddr },
                    { "ProducerIsBusy", &g_ProducerIsBusyAddr },
                };
                return HookEngine::BindEngineRows("Producer script predicates", rows);
            }();
            return bound;
        }

        void InstallProducerScriptPredicateHooksIfPossible()
        {
            if (!g_ProducerScriptPredicateHooksEnabled)
                return;

            if (g_ProducerScriptPredicateHooksInstalled)
                return;

            // The rows guard both Producer methods and both predicate entries.
            if (!ProducerPredicateAddressesBound())
                return;

            static const uint8_t kExpectedPredicateEntry[
                kScriptProducerPredicateDetourLen] =
            {
                0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x8B, 0x45, 0x08
            };
            if (!g_ScriptCanBuildDetour.trampoline &&
                !InstallInlineDetour32(g_ScriptCanBuildDetour,
                                       g_ScriptCanBuildAddr,
                                       reinterpret_cast<void*>(ScriptCanBuildProducerHook),
                                       kScriptProducerPredicateDetourLen,
                                       kExpectedPredicateEntry,
                                       sizeof(kExpectedPredicateEntry)))
            {
                return;
            }
            g_BzrFn_ScriptCanBuildOriginal =
                reinterpret_cast<FnScriptProducerPredicate>(
                    g_ScriptCanBuildDetour.trampoline);

            if (!g_ScriptIsBusyDetour.trampoline &&
                !InstallInlineDetour32(g_ScriptIsBusyDetour,
                                       g_ScriptIsBusyAddr,
                                       reinterpret_cast<void*>(ScriptIsBusyProducerHook),
                                       kScriptProducerPredicateDetourLen,
                                       kExpectedPredicateEntry,
                                       sizeof(kExpectedPredicateEntry)))
            {
                return;
            }
            g_BzrFn_ScriptIsBusyOriginal =
                reinterpret_cast<FnScriptProducerPredicate>(
                    g_ScriptIsBusyDetour.trampoline);

            g_ProducerScriptPredicateHooksInstalled =
                g_BzrFn_ScriptCanBuildOriginal && g_BzrFn_ScriptIsBusyOriginal;
            if (g_ProducerScriptPredicateHooksInstalled)
            {
                Log(L"[PRODSCRIPT] Added PROD support to ScriptUtils CanBuild/IsBusy canBuild=0x%08X isBusy=0x%08X\n",
                    g_ScriptCanBuildAddr,
                    g_ScriptIsBusyAddr);
            }
        }

        static bool ShouldTraceSplinterUndeadFix()
        {
            return EnvFlagEnabled("OPENSHIM_TRACE_SPLINTER_UNDEAD") ||
                   EnvFlagEnabled("BZR_TRACE_SPLINTER_UNDEAD");
        }

        // Splinter (spraybomb) undead fix (#46): a deployed splinter that has
        // been damaged below zero is still marked dead by Building::DamageAlloc
        // (flags |= 0x1000200), but SprayBuilding::Simulate overrides
        // Building::Simulate without preserving the base destroyed/remove gate,
        // so it keeps spawning payload ordnance until ammo depletion. Restore the
        // missing gate: when the object is destroyed/marked-for-remove, route the
        // frame through stock Building::Simulate (which dispatches the explode /
        // remove virtuals and returns) instead of the payload fire loop.
        static void RunSprayBuildingSimulateWithDeadGate(void* sprayPtr, float dt)
        {
            if (!sprayPtr || !g_BzrFn_SprayBuildingSimulateOriginal)
            {
                if (g_BzrFn_SprayBuildingSimulateOriginal)
                    g_BzrFn_SprayBuildingSimulateOriginal(sprayPtr, dt);
                return;
            }

            // Single player, or a network game with [Fixes] SplinterSync active:
            // the sync needs this gate so a remotely killed splinter stops
            // firing, and reports a damage death to the other peers.
            const bool deadGateActive =
                g_SplinterUndeadFixActive ||
                (g_SplinterUndeadFixEnabled && SplinterSync::IsActive());
            bool routeToBase = false;
            bool damageDeath = false;
            if (deadGateActive && g_BzrFn_BuildingSimulate)
            {
                __try
                {
                    auto* stateBlock = *reinterpret_cast<void* const*>(
                        reinterpret_cast<const uint8_t*>(sprayPtr) + kBuildingStateBlockOffset);
                    if (stateBlock)
                    {
                        const uint32_t flags = *reinterpret_cast<const uint32_t*>(
                            reinterpret_cast<const uint8_t*>(stateBlock) + kBuildingStateFlagsOffset);
                        routeToBase = (flags & kBuildingDestroyedOrRemoveMask) != 0;
                        // 0x01000000 is set only by Building::DamageAlloc;
                        // ammo exhaustion sets 0x200 alone.
                        damageDeath = (flags & 0x01000000u) != 0;
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    routeToBase = false;
                }
            }

            if (routeToBase)
            {
                if (ShouldTraceSplinterUndeadFix())
                {
                    const long remaining = InterlockedDecrement(&g_SplinterUndeadTraceBudget);
                    if (remaining >= 0)
                        Log(L"[SPLINTER] Dead splinter routed to base Building::Simulate remaining=%ld unit=0x%08X\n",
                            remaining,
                            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sprayPtr)));
                }
                if (damageDeath && !g_SplinterUndeadFixActive)
                    SplinterSync::OnSplinterDead(sprayPtr);
                g_BzrFn_BuildingSimulate(sprayPtr, dt);
                return;
            }

            g_BzrFn_SprayBuildingSimulateOriginal(sprayPtr, dt);
        }

        void __fastcall SprayBuildingSimulateUndeadFixHook(void* thisPtr, void* /*edx*/, float dt)
        {
            RunSprayBuildingSimulateWithDeadGate(thisPtr, dt);
        }

		static bool SplinterUndeadAddressesBound()
		{
			static const bool bound = [] {
				const HookEngine::EngineRow rows[] = {
					{ "SprayBuildingVtable", &g_SprayBuildingVtableAddr },
					{ "SprayBuildingSimulate", &g_SprayBuildingSimulateAddr },
					{ "BuildingSimulate", &g_BuildingSimulateAddr },
				};
				return HookEngine::BindEngineRows("Splinter undead fix", rows);
			}();
			return bound;
		}

		void InstallSplinterUndeadFixIfPossible()
        {
            if (!g_SplinterUndeadFixEnabled)
                return;
            if (g_SprayBuildingSimulateHookInstalled)
                return;
            if (!SplinterUndeadAddressesBound())
                return;
            if (!VtableTypeNameMatches(g_SprayBuildingVtableAddr, ".?AVSprayBuilding@@"))
            {
                Log(L"[SPLINTER] SprayBuilding RTTI mismatch vtable=0x%08X; splinter undead fix skipped\n",
                    g_SprayBuildingVtableAddr);
                return;
            }
            const uintptr_t slotAddr =
                g_SprayBuildingVtableAddr + kSprayBuildingSimulateVtableIndex * sizeof(void*);

            if (!g_BzrFn_SprayBuildingSimulateOriginal)
                g_BzrFn_SprayBuildingSimulateOriginal =
                    reinterpret_cast<FnSprayBuildingSimulate>(g_SprayBuildingSimulateAddr);
            if (!g_BzrFn_BuildingSimulate)
                g_BzrFn_BuildingSimulate =
                    reinterpret_cast<FnShieldTowerSimulate>(g_BuildingSimulateAddr);

            void* current = nullptr;
            __try
            {
       