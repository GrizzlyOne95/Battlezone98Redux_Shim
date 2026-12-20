// unit_behavior_fixes.cpp
// BZR Open Shim - stock unit behaviour fixes: base Producer script
// predicates, the Splinter undead gate, tug cargo post-load deploy, the
// constructor recycle stale target, APC allied-target deploy and the
// constructor remote-build death cleanup, split out of bzr_hooks.cpp.
#include "bzr_hooks.h"
#include "coop_gameplay_gate.h"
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

        constexpr int kAiTeamCount = 16;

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
            // No local-enabled gate: co-op guests install lazily from Refresh
            // when the host's mask turns the feature on (hooks check Active).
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
                                       sizeof(kExpectedPredicateEntry), BZROpenShim::PublishTrampolineSlot(g_BzrFn_ScriptCanBuildOriginal)))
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
                                       sizeof(kExpectedPredicateEntry), BZROpenShim::PublishTrampolineSlot(g_BzrFn_ScriptIsBusyOriginal)))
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
                // Does nothing outside a network game. Not gated on the undead
                // fix: that is also active on co-op maps, where kills must sync.
                if (damageDeath)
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
                current = *reinterpret_cast<void**>(slotAddr);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                current = nullptr;
            }

            if (current != reinterpret_cast<void*>(SprayBuildingSimulateUndeadFixHook) &&
                current != reinterpret_cast<void*>(g_SprayBuildingSimulateAddr))
            {
                Log(L"[SPLINTER] SprayBuilding::Simulate vtable mismatch slot=0x%08X current=0x%08X expected=0x%08X\n",
                    static_cast<uint32_t>(slotAddr),
                    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(current)),
                    g_SprayBuildingSimulateAddr);
                return;
            }

            const bool patched =
                (current == reinterpret_cast<void*>(SprayBuildingSimulateUndeadFixHook)) ||
                WritePointerValue(slotAddr,
                                  reinterpret_cast<void*>(SprayBuildingSimulateUndeadFixHook));
            g_SprayBuildingSimulateHookInstalled =
                patched &&
                g_BzrFn_SprayBuildingSimulateOriginal &&
                g_BzrFn_BuildingSimulate;

            if (g_SprayBuildingSimulateHookInstalled)
            {
                Log(L"[SPLINTER] Installed splinter undead fix slot=0x%08X original=0x%08X base=0x%08X trace=%hs\n",
                    static_cast<uint32_t>(slotAddr),
                    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_BzrFn_SprayBuildingSimulateOriginal)),
                    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_BzrFn_BuildingSimulate)),
                    BoolText(ShouldTraceSplinterUndeadFix()));
            }
		}

		bool __fastcall TugPostLoadCargoDeployFixHook(void* thisPtr, void* /*edx*/)
		{
			const bool loaded = g_BzrFn_TugPostLoadOriginal
				? g_BzrFn_TugPostLoadOriginal(thisPtr)
				: false;

			// PostLoad runs while the mission loads, before the gate tick has
			// reconciled g_TugCargoPostLoadFixActive for it, so ask through
			// the helper: a single-player answer left by the last mission
			// must not arm the deploy on this peer alone (#1661).
			if (!loaded || !thisPtr || !TugCargoPostLoadFixActiveNow())
				return loaded;

			bool armedDeploy = false;
			__try
			{
				auto* tug = static_cast<uint8_t*>(thisPtr);
				const bool hasCargo =
					*reinterpret_cast<void**>(tug + kTugCargoOffset) != nullptr;
				const uint32_t state =
					*reinterpret_cast<const uint32_t*>(tug + kTugDeployStateOffset);
				auto* control =
					*reinterpret_cast<uint8_t**>(tug + kTugControlBlockOffset);

				// Craft::Deploy only arms control.deploy while UNDEPLOYED (state 0).
				// Let Tug::Simulate perform the stock animation and state transition.
				if (hasCargo && state == 0 && control)
				{
					*reinterpret_cast<uint32_t*>(control + kTugControlDeployOffset) = 1;
					armedDeploy = true;
				}
			}
			__except (EXCEPTION_EXECUTE_HANDLER)
			{
				armedDeploy = false;
			}

			if (armedDeploy)
			{
				const long remaining = InterlockedDecrement(&g_TugCargoPostLoadLogBudget);
				if (remaining >= 0)
					Log(L"[TUGCARGO] Armed stock deploy transition after cargo PostLoad remaining=%ld tug=0x%08X\n",
						remaining,
						static_cast<uint32_t>(reinterpret_cast<uintptr_t>(thisPtr)));
			}

			return loaded;
		}

		// RigProcess::CleanUState2. Runs whenever the constructor leaves its
		// unbuild state. Stock cancels the unbuild here but never undeploys, and
		// the only undeploy on the recycle path lives in UnBuild::DoNear's
		// completion branch -- which a rig whose target died first never reaches,
		// because this teardown removes its task before it is ticked again.
		//
		// Scoped deliberately to the one case that is broken: the recycle target
		// no longer resolves. Every other way of leaving this state -- finishing
		// the unbuild, or the player replacing the order -- is left stock.
		void __fastcall RigProcessCleanUState2FixHook(void* process)
		{
			bool undeployed = false;
			uint32_t targetHandle = 0;
			void* rig = nullptr;

			if (g_ConstructorRecycleStaleTargetFixActive && process &&
				g_BzrFn_GameObjectHandleGetObj)
			{
				__try
				{
					auto* bytes = static_cast<uint8_t*>(process);
					rig = *reinterpret_cast<void**>(bytes + kRigProcessCraftOffset);
					targetHandle = *reinterpret_cast<uint32_t*>(
						bytes + kRigProcessUnbuildTargetHandleOffset);

					if (rig && targetHandle != 0 &&
						g_BzrFn_GameObjectHandleGetObj(targetHandle) == nullptr)
					{
						const uint32_t deployState = *reinterpret_cast<uint32_t*>(
							static_cast<uint8_t*>(rig) + kCraftDeployStateOffsetEarly);

						// Only a rig that is deployed or still deploying has an
						// undeploy to ask for. One already undeploying (3) or
						// undeployed (0) is left alone, so the rig that finished
						// its unbuild normally is never touched.
						if (deployState == kCraftDeployStateDeployed ||
							deployState == kCraftDeployStateDeploying)
						{
							auto** vtable = *reinterpret_cast<void***>(rig);
							auto undeploy = reinterpret_cast<FnCraftUndeploy>(
								vtable[kCraftUndeployVtableIndex]);
							undeploy(rig);
							undeployed = true;
						}
					}
				}
				__except (EXCEPTION_EXECUTE_HANDLER)
				{
					undeployed = false;
				}
			}

			if (g_BzrFn_RigProcessCleanUState2Original)
				g_BzrFn_RigProcessCleanUState2Original(process);

			if (undeployed)
			{
				const long remaining =
					InterlockedDecrement(&g_ConstructorRecycleStaleTargetLogBudget);
				if (remaining >= 0)
					Log(L"[RIGRECYCLE] Undeployed constructor whose recycle target vanished remaining=%ld process=0x%08X rig=0x%08X handle=0x%08X\n",
						remaining,
						static_cast<uint32_t>(reinterpret_cast<uintptr_t>(process)),
						static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rig)),
						targetHandle);
			}
		}

		static bool ConstructorRecycleAddressesBound()
		{
			static const bool bound = [] {
				const HookEngine::EngineRow rows[] = {
					{ "RigProcessCleanUState2", &g_RigProcessCleanUState2Addr },
					{ "GameObjectHandleGetObj", &g_GameObjectHandleGetObjAddr },
				};
				return HookEngine::BindEngineRows("Constructor recycle undeploy fix", rows);
			}();
			return bound;
		}

		void InstallConstructorRecycleStaleTargetFixIfPossible()
		{
			if (g_ConstructorRecycleStaleTargetFixInstalled)
				return;

			// Identity is the RigProcessCleanUState2 row guard, which runs past
			// the entry prologue (shared by thousands of functions) into the
			// body: the load of the craft at +0x34 feeding the call to
			// ConstructionRig::CancelUnbuild, and the load of the task pointer
			// at +0x38 that this function exists to destroy. The
			// GameObjectHandleGetObj row guards GetObj's __cdecl prologue.
			if (!ConstructorRecycleAddressesBound())
				return;

			static const uint8_t kExpectedEntryBytes[kRigProcessCleanUState2DetourLen] =
			{
				0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10
			};

			const uintptr_t entry = g_RigProcessCleanUState2Addr;
			if (!g_BzrFn_GameObjectHandleGetObj)
				g_BzrFn_GameObjectHandleGetObj =
					reinterpret_cast<FnGameObjectHandleGetObj>(g_GameObjectHandleGetObjAddr);

			if (!InstallInlineDetour32(g_RigProcessCleanUState2Detour,
									   entry,
									   reinterpret_cast<void*>(RigProcessCleanUState2FixHook),
									   kRigProcessCleanUState2DetourLen,
									   kExpectedEntryBytes,
									   sizeof(kExpectedEntryBytes), BZROpenShim::PublishTrampolineSlot(g_BzrFn_RigProcessCleanUState2Original)))
			{
				Log(L"[RIGRECYCLE] Failed installing RigProcess::CleanUState2 detour at 0x%08X\n",
					static_cast<uint32_t>(entry));
				return;
			}

			g_BzrFn_RigProcessCleanUState2Original =
				reinterpret_cast<FnRigProcessCleanUState2>(
					g_RigProcessCleanUState2Detour.trampoline);
			g_ConstructorRecycleStaleTargetFixInstalled =
				(g_BzrFn_RigProcessCleanUState2Original != nullptr);

			if (g_ConstructorRecycleStaleTargetFixInstalled)
			{
				g_ConstructorRecycleStaleTargetMismatchLogged = false;
				Log(L"[RIGRECYCLE] Installed constructor recycle undeploy fix entry=0x%08X trampoline=0x%08X getObj=0x%08X\n",
					static_cast<uint32_t>(entry),
					static_cast<uint32_t>(reinterpret_cast<uintptr_t>(
						g_RigProcessCleanUState2Detour.trampoline)),
					g_GameObjectHandleGetObjAddr);
			}
		}

		// ---- Constructor build-order path fix (issue #1056) -------------------
		//
		// Picking a building from a constructor's menu runs
		// ConstructionRig::SetActiveMode (0x0049D0E0), which queues CMD_BUILD
		// (0x15) with the building class and *no* destination. On the next AI
		// tick RigProcess::ChangesState (0x0049DC90) sees the where-less BUILD
		// and, like its CMD_NO_DROPOFF (9) branch, calls GameObject::GetWhat
		// (0x004DBB40) and returns 0, so the process stays in its current state.
		// GetWhat releases the current command's AiPath (GameObject +0xB4)
		// through 0x00460600 -- deleted outright for every player-issued path --
		// before copying the pending record over it.
		//
		// But the task the process is still running holds that same AiPath:
		// UnitProcess::ChangeState (0x005FB1E0) / RigProcess::ChangeState
		// (0x0049DEB0) copy +0xB4 into process +0x10, and InitGoto (0x005FB500) /
		// RigProcess::InitUState (0x0049E940) hand it to GotoTask / BuildGoto,
		// which keep the raw pointer at task +0x134 with release byte +0x13C = 0.
		// Every time the task reaches the end of a plan segment, GotoTask::DoState
		// (0x004E69CC..0x004E6AC2) re-reads path->count (+4), path->type (+0x10)
		// and path->points (+8)[i], copies the point into its goto point and
		// re-plans. Once the freed block is reused, the constructor re-plans to a
		// garbage destination (the "warp" across the map) or faults on a garbage
		// pointer (the Lifeline crash). BZ 1.5 has the identical code
		// (RigProcess::ChangesState LAB_0041081c), so this is an original defect.
		//
		// Fix: on exactly those two GetWhat branches, when the running task is a
		// GotoTask/BuildGoto (RTTI-checked vtable rows) still borrowing the
		// current command's path, detach the path from the command record and
		// set the task's release byte, so GetWhat no longer frees it and the
		// task's own destructor (0x004E5A70) releases it instead. process +0x10
		// is cleared too when it holds the same pointer; it is only read when a
		// GOTO task is created (0x005FB500) and stock clears it on CleanGoto /
		// task completion (0x005FB720 / 0x005FB794). Everything else, including
		// the command record GetWhat writes, stays stock.
		//
		// Second, independent stock defect in the same flow: BuildGoto::
		// DoStateProlog (0x0049E3D0) stage 0, the "rig starts inside the
		// footprint, back off to radius + 5" branch, writes the new X and then
		// the new Z both to the task's goal point X (+0x34). The Z store at
		// 0x0049E582 is F3 0F 11 42 34 (movss [edx+0x34]); it should be +0x3C
		// (UnitTask::InitGoto 0x00601070 lays the goal point out as +0x34/+0x38/
		// +0x3C). The patch rewrites that one displacement byte.
		static uint32_t g_RigProcessChangesStateAddr = 0;

		static uint32_t g_BuildGotoVtableAddr = 0;

		static uint32_t g_GotoTaskVtableAddr = 0;

		static uint32_t g_BuildGotoBackoffGoalZStoreAddr = 0;

		static InlineDetour32 g_RigProcessChangesStateDetour = {};

		using FnRigProcessChangesState = uint32_t(__thiscall*)(void* process, int command);

		static FnRigProcessChangesState g_BzrFn_RigProcessChangesStateOriginal = nullptr;

		constexpr size_t kRigProcessChangesStateDetourLen = 6; // push ebp; mov ebp,esp; sub esp,0Ch

		constexpr int kAiCmdNoDropoff = 9;

		constexpr int kAiCmdBuild = 0x15;

		constexpr size_t kRigProcessTaskOffset = 0x38;

		constexpr size_t kUnitProcessWhereOffset = 0x10;

		constexpr size_t kGameObjectCurrentWhereOffset = 0xB4; // curCmd.where

		constexpr size_t kGameObjectPendingWhereOffset = 0xD4; // nextCmd.where

		constexpr size_t kGotoTaskPathOffset = 0x134;

		constexpr size_t kGotoTaskReleaseOffset = 0x13C;

		// movss [edx+disp8]; the displacement byte is the fifth byte.
		constexpr size_t kGoalZStoreDispOffset = 4;

		constexpr uint8_t kGoalZStoreStockDisp = 0x34;

		constexpr uint8_t kGoalZStoreFixedDisp = 0x3C;

		static bool g_ConstructorBuildOrderGoalPatchActive = false;

		uint32_t __fastcall RigProcessChangesStateFixHook(void* process, void* /*edx*/, int command)
		{
			bool transferred = false;
			void* rig = nullptr;
			void* task = nullptr;
			void* path = nullptr;

			if (g_ConstructorBuildOrderFixActive && process &&
				(command == kAiCmdBuild || command == kAiCmdNoDropoff))
			{
				__try
				{
					auto* proc = static_cast<uint8_t*>(process);
					rig = *reinterpret_cast<void**>(proc + kRigProcessCraftOffset);
					task = *reinterpret_cast<void**>(proc + kRigProcessTaskOffset);
					if (rig && task)
					{
						auto* rigBytes = static_cast<uint8_t*>(rig);
						const void* pendingWhere =
							*reinterpret_cast<void**>(rigBytes + kGameObjectPendingWhereOffset);

						// The two branches that reach GetWhat without changing
						// state: NO_DROPOFF always, BUILD only without a where
						// (BUILD with a where switches state, and the stock
						// Execute destroys the task before calling GetWhat).
						const bool getWhatBranch =
							command == kAiCmdNoDropoff || pendingWhere == nullptr;

						path = *reinterpret_cast<void**>(rigBytes + kGameObjectCurrentWhereOffset);
						if (getWhatBranch && path)
						{
							auto* taskBytes = static_cast<uint8_t*>(task);
							const uint32_t vtable = *reinterpret_cast<uint32_t*>(task);
							const bool gotoFamily =
								(g_GotoTaskVtableAddr != 0 && vtable == g_GotoTaskVtableAddr) ||
								(g_BuildGotoVtableAddr != 0 && vtable == g_BuildGotoVtableAddr);
							void* taskPath = *reinterpret_cast<void**>(taskBytes + kGotoTaskPathOffset);
							uint8_t& release = *(taskBytes + kGotoTaskReleaseOffset);

							if (gotoFamily && taskPath == path && release == 0)
							{
								*reinterpret_cast<void**>(rigBytes + kGameObjectCurrentWhereOffset) = nullptr;
								release = 1;
								void*& processWhere =
									*reinterpret_cast<void**>(proc + kUnitProcessWhereOffset);
								if (processWhere == path)
									processWhere = nullptr;
								transferred = true;
							}
						}
					}
				}
				__except (EXCEPTION_EXECUTE_HANDLER)
				{
					transferred = false;
				}
			}

			const uint32_t result = g_BzrFn_RigProcessChangesStateOriginal
				? g_BzrFn_RigProcessChangesStateOriginal(process, command)
				: 0u;

			if (transferred)
			{
				const long remaining = InterlockedDecrement(&g_ConstructorBuildOrderLogBudget);
				if (remaining >= 0)
					Log(L"[RIGBUILDPATH] Kept running task's path alive across %hs remaining=%ld process=0x%08X rig=0x%08X task=0x%08X path=0x%08X\n",
						command == kAiCmdBuild ? "where-less BUILD" : "NO_DROPOFF",
						remaining,
						static_cast<uint32_t>(reinterpret_cast<uintptr_t>(process)),
						static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rig)),
						static_cast<uint32_t>(reinterpret_cast<uintptr_t>(task)),
						static_cast<uint32_t>(reinterpret_cast<uintptr_t>(path)));
			}
			return result;
		}

		static bool WriteBuildGotoGoalZDisp(bool patched)
		{
			const uint8_t disp = patched ? kGoalZStoreFixedDisp : kGoalZStoreStockDisp;
			if (WritePatchBytes(g_BuildGotoBackoffGoalZStoreAddr + kGoalZStoreDispOffset, &disp, 1))
				return true;
			Log(L"[RIGBUILDPATH] Failed writing BuildGoto goal-Z displacement patched=%hs\n",
				BoolText(patched));
			return false;
		}

		// Multiplayer gate. The detour tests g_ConstructorBuildOrderFixActive on
		// every call; the goal-point byte has to be put back for the duration of
		// a network game, like the APC branch patch.
		void RefreshConstructorBuildOrderFixState()
		{
			g_ConstructorBuildOrderFixActive =
				CoopGameplay::Sim(g_ConstructorBuildOrderFixEnabled, CoopGameplay::ConstructorBuildOrder);

			// Lazily install for a co-op guest whose local ini is off but the
			// host's mask is on. Guarded: Install ends in this Refresh, and a
			// partial install must not recurse. One attempt only: startup has
			// already tried once, and this Refresh runs about every 250 ms in a
			// mission, so a failed install must not be retried on every tick.
			if (g_ConstructorBuildOrderFixActive &&
				!(g_ConstructorBuildOrderPathFixInstalled && g_ConstructorBuildOrderGoalFixInstalled))
			{
				static bool s_lazyTried = false;
				if (!s_lazyTried)
				{
					s_lazyTried = true;
					InstallConstructorBuildOrderFixIfPossible();
				}
			}

			if (!g_ConstructorBuildOrderGoalFixInstalled)
				return;
			const bool wantActive = g_ConstructorBuildOrderFixActive;
			if (wantActive == g_ConstructorBuildOrderGoalPatchActive)
				return;
			if (!WriteBuildGotoGoalZDisp(wantActive))
				return;
			g_ConstructorBuildOrderGoalPatchActive = wantActive;
			Log(L"[RIGBUILDPATH] BuildGoto goal-Z store %hs (%hs)\n",
				wantActive ? "fixed" : "reverted to stock",
				wantActive ? "single-player" : "network game");
		}

		static bool ConstructorBuildOrderAddressesBound()
		{
			static const bool bound = [] {
				const HookEngine::EngineRow rows[] = {
					{ "RigProcessChangesState", &g_RigProcessChangesStateAddr },
					{ "GotoTaskVtable", &g_GotoTaskVtableAddr },
					{ "BuildGotoVtable", &g_BuildGotoVtableAddr },
					{ "BuildGotoBackoffGoalZStore", &g_BuildGotoBackoffGoalZStoreAddr },
				};
				return HookEngine::BindEngineRows("Constructor build-order fix", rows);
			}();
			return bound;
		}

		void InstallConstructorBuildOrderFixIfPossible()
		{
			if (g_ConstructorBuildOrderPathFixInstalled && g_ConstructorBuildOrderGoalFixInstalled)
				return;
			if (!ConstructorBuildOrderAddressesBound())
				return;

			// The vtable rows are data rows; prove them by RTTI before the hook
			// compares task vtables against them.
			if (!VtableTypeNameMatches(g_GotoTaskVtableAddr, ".?AVGotoTask@@") ||
				!VtableTypeNameMatches(g_BuildGotoVtableAddr, ".?AVBuildGoto@@"))
			{
				Log(L"[RIGBUILDPATH] GotoTask/BuildGoto RTTI mismatch goto=0x%08X build=0x%08X; fix skipped\n",
					g_GotoTaskVtableAddr, g_BuildGotoVtableAddr);
				return;
			}

			if (!g_ConstructorBuildOrderPathFixInstalled)
			{
				// Identity: the RigProcessChangesState row guard runs past the
				// prologue into the command switch (cmp [ebp-8],15h / ja).
				static const uint8_t kExpectedEntryBytes[kRigProcessChangesStateDetourLen] =
				{
					0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C
				};
				const uintptr_t entry = g_RigProcessChangesStateAddr;
				if (InstallInlineDetour32(g_RigProcessChangesStateDetour,
										  entry,
										  reinterpret_cast<void*>(RigProcessChangesStateFixHook),
										  kRigProcessChangesStateDetourLen,
										  kExpectedEntryBytes,
										  sizeof(kExpectedEntryBytes), BZROpenShim::PublishTrampolineSlot(g_BzrFn_RigProcessChangesStateOriginal)))
				{
					g_BzrFn_RigProcessChangesStateOriginal =
						reinterpret_cast<FnRigProcessChangesState>(
							g_RigProcessChangesStateDetour.trampoline);
					g_ConstructorBuildOrderPathFixInstalled =
						(g_BzrFn_RigProcessChangesStateOriginal != nullptr);
				}
				if (g_ConstructorBuildOrderPathFixInstalled)
					Log(L"[RIGBUILDPATH] Installed RigProcess::ChangesState path-lifetime fix entry=0x%08X trampoline=0x%08X\n",
						static_cast<uint32_t>(entry),
						static_cast<uint32_t>(reinterpret_cast<uintptr_t>(
							g_RigProcessChangesStateDetour.trampoline)));
				else
					Log(L"[RIGBUILDPATH] Failed installing RigProcess::ChangesState detour at 0x%08X\n",
						static_cast<uint32_t>(entry));
			}

			if (!g_ConstructorBuildOrderGoalFixInstalled)
			{
				// The row guard has matched the full stock store; accept either
				// displacement byte so a re-resolve with the patch in place
				// seeds the active flag instead of misreading it as stock.
				uint8_t disp = 0;
				if (HookEngine::ReadMemory(g_BuildGotoBackoffGoalZStoreAddr + kGoalZStoreDispOffset, &disp, 1) &&
					(disp == kGoalZStoreStockDisp || disp == kGoalZStoreFixedDisp))
				{
					g_ConstructorBuildOrderGoalPatchActive = (disp == kGoalZStoreFixedDisp);
					g_ConstructorBuildOrderGoalFixInstalled = true;
				}
				else
				{
					Log(L"[RIGBUILDPATH] BuildGoto goal-Z store byte unexpected at 0x%08X; goal fix skipped\n",
						g_BuildGotoBackoffGoalZStoreAddr + static_cast<uint32_t>(kGoalZStoreDispOffset));
				}
			}

			RefreshConstructorBuildOrderFixState();
		}

		static bool TugCargoAddressesBound()
		{
			static const bool bound = [] {
				const HookEngine::EngineRow rows[] = {
					{ "TugVtable", &g_TugVtableAddr },
					{ "TugPostLoad", &g_TugPostLoadAddr },
				};
				return HookEngine::BindEngineRows("Tug cargo PostLoad fix", rows);
			}();
			return bound;
		}

		void InstallTugCargoPostLoadFixIfPossible()
		{
			if (g_TugCargoPostLoadFixInstalled)
				return;
			if (!TugCargoAddressesBound())
				return;

			if (!VtableTypeNameMatches(g_TugVtableAddr, ".?AVTug@@"))
			{
				Log(L"[TUGCARGO] Tug RTTI mismatch vtable=0x%08X; cargo PostLoad fix skipped\n",
					g_TugVtableAddr);
				return;
			}
			const uintptr_t slotAddr = g_TugVtableAddr + kTugPostLoadVtableIndex * sizeof(void*);

			void* current = nullptr;
			__try { current = *reinterpret_cast<void**>(slotAddr); }
			__except (EXCEPTION_EXECUTE_HANDLER) { current = nullptr; }

			if (current != reinterpret_cast<void*>(TugPostLoadCargoDeployFixHook) &&
				current != reinterpret_cast<void*>(g_TugPostLoadAddr))
			{
				Log(L"[TUGCARGO] Tug::PostLoad vtable mismatch slot=0x%08X current=0x%08X expected=0x%08X\n",
					static_cast<uint32_t>(slotAddr),
					static_cast<uint32_t>(reinterpret_cast<uintptr_t>(current)),
					g_TugPostLoadAddr);
				return;
			}

			if (!g_BzrFn_TugPostLoadOriginal)
				g_BzrFn_TugPostLoadOriginal =
					reinterpret_cast<FnTugPostLoad>(g_TugPostLoadAddr);

			g_TugCargoPostLoadFixInstalled =
				(current == reinterpret_cast<void*>(TugPostLoadCargoDeployFixHook)) ||
				WritePointerValue(slotAddr,
					reinterpret_cast<void*>(TugPostLoadCargoDeployFixHook));

			if (g_TugCargoPostLoadFixInstalled)
			{
				Log(L"[TUGCARGO] Installed cargo PostLoad deploy-state fix slot=0x%08X original=0x%08X\n",
					static_cast<uint32_t>(slotAddr),
					g_TugPostLoadAddr);
			}
		}

		// Writes both APC relation branches together. A half-applied pair leaves
		// one relation test rewritten and the other stock, which is neither the
		// fixed behaviour nor the stock one, so both writes are reported as one.
		static bool WriteApcAlliedTargetDeployBranches(bool patched)
		{
			const bool firstOk = WritePatchBytes(
				g_ApcActualTeamRejectBranchAddr,
				patched ? g_ApcActualTeamRejectPatched
				        : g_ApcActualTeamRejectOriginal,
				kApcRejectBranchLen);
			const bool secondOk = WritePatchBytes(
				g_ApcPerceivedTeamRejectBranchAddr,
				patched ? g_ApcPerceivedTeamRejectPatched
				        : g_ApcPerceivedTeamRejectOriginal,
				kApcRejectBranchLen);

			if (firstOk && secondOk)
				return true;

			Log(L"[APCDEPLOY] Failed writing allied-target deployment branches patched=%hs first=%hs second=%hs\n",
				BoolText(patched), BoolText(firstOk), BoolText(secondOk));
			return false;
		}

		// Multiplayer gate. Unlike the other four [Fixes] entries this one is two
		// rewritten branch displacements rather than a flag inside a hook, so the
		// stock bytes have to go back for the duration of a network game. Only
		// touches .text when the wanted state actually differs.
		void RefreshApcAlliedTargetDeployFixState()
		{
			const bool wantActive =
				CoopGameplay::Sim(g_ApcAlliedTargetDeployFixEnabled, CoopGameplay::ApcAlliedTargetDeploy);

			// Lazily install for a co-op guest whose local ini is off but the
			// host's mask is on. Install seeds PatchActive and re-enters this
			// Refresh with Installed already true, so no loop. One attempt only,
			// for the same reason as the constructor build-order fix above.
			static bool s_lazyTried = false;
			if (wantActive && !g_ApcAlliedTargetDeployFixInstalled && !s_lazyTried)
			{
				s_lazyTried = true;
				InstallApcAlliedTargetDeployFixIfPossible();
			}
			if (!g_ApcAlliedTargetDeployFixInstalled)
				return;
			if (wantActive == g_ApcAlliedTargetDeployPatchActive)
				return;

			if (!WriteApcAlliedTargetDeployBranches(wantActive))
				return;

			g_ApcAlliedTargetDeployPatchActive = wantActive;
			Log(L"[APCDEPLOY] Allied-target deployment branches %hs (%hs)\n",
				wantActive ? "applied" : "reverted to stock",
				wantActive ? "single-player" : "network game");
		}

		// The patched form of a stock jz rel32: same opcode, retargeted at the
		// no-target scan. The row guard has just matched the stock bytes.
		static bool BuildApcRejectBranchPair(uint32_t branchAddr,
		                                     uint8_t (&original)[kApcRejectBranchLen],
		                                     uint8_t (&patched)[kApcRejectBranchLen])
		{
			if (!HookEngine::ReadMemory(branchAddr, original, kApcRejectBranchLen) ||
				original[0] != 0x0F || original[1] != 0x84)
				return false;
			const int32_t rel = static_cast<int32_t>(
				g_ApcNoTargetScanAddr - (branchAddr + kApcRejectBranchLen));
			std::memcpy(patched, original, 2);
			std::memcpy(patched + 2, &rel, sizeof(rel));
			return true;
		}

		static bool ApcAlliedTargetAddressesBound()
		{
			static const bool bound = [] {
				const HookEngine::EngineRow rows[] = {
					{ "ApcActualTeamRejectBranch", &g_ApcActualTeamRejectBranchAddr },
					{ "ApcPerceivedTeamRejectBranch", &g_ApcPerceivedTeamRejectBranchAddr },
					{ "ApcNoTargetScan", &g_ApcNoTargetScanAddr },
				};
				return HookEngine::BindEngineRows("APC allied-target deploy fix", rows) &&
				       BuildApcRejectBranchPair(g_ApcActualTeamRejectBranchAddr,
				                                g_ApcActualTeamRejectOriginal,
				                                g_ApcActualTeamRejectPatched) &&
				       BuildApcRejectBranchPair(g_ApcPerceivedTeamRejectBranchAddr,
				                                g_ApcPerceivedTeamRejectOriginal,
				                                g_ApcPerceivedTeamRejectPatched);
			}();
			return bound;
		}

		void InstallApcAlliedTargetDeployFixIfPossible()
		{
			if (g_ApcAlliedTargetDeployFixInstalled)
				return;
			if (!ApcAlliedTargetAddressesBound())
				return;

			const bool firstPatched = ExpectedBytesMatchAt(
				g_ApcActualTeamRejectBranchAddr,
				g_ApcActualTeamRejectPatched,
				kApcRejectBranchLen);
			const bool secondPatched = ExpectedBytesMatchAt(
				g_ApcPerceivedTeamRejectBranchAddr,
				g_ApcPerceivedTeamRejectPatched,
				kApcRejectBranchLen);

			// Both guards passed, so the site is ours to drive. Seed the active
			// flag from what the bytes already say before handing the write to the
			// gate: a re-resolve with the patch already in place must not read as
			// "not applied yet" and then skip the revert a network game needs.
			g_ApcAlliedTargetDeployPatchActive = firstPatched && secondPatched;
			g_ApcAlliedTargetDeployFixInstalled = true;
			RefreshApcAlliedTargetDeployFixState();
			if (g_ApcAlliedTargetDeployPatchActive)
			{
				Log(L"[APCDEPLOY] Allied targets now fall through to stock nearby-enemy deployment scan (SP-only)\n");
			}
		}

        bool ShouldTraceConstructorRemoteBuildFix()
        {
            return EnvFlagEnabled("OPENSHIM_TRACE_CONSTRUCTOR_REMOTE_BUILD") ||
                   EnvFlagEnabled("OPENSHIM_TRACE_CONSTRUCTOR_BUILD_CLEANUP") ||
                   EnvFlagEnabled("BZR_TRACE_CONSTRUCTOR_REMOTE_BUILD");
        }

        static void TraceConstructorRemoteBuildEvent(const char* action,
                                                     const char* reason,
                                                     void* unitPtr,
                                                     const ConstructorCleanupSnapshot* snapshot)
        {
            if (!ShouldTraceConstructorRemoteBuildFix())
                return;

            const long remaining = InterlockedDecrement(&g_ConstructorRemoteBuildTraceBudget);
            if (remaining < 0)
                return;

            const ConstructorCleanupSnapshot empty = {};
            const ConstructorCleanupSnapshot& current = snapshot ? *snapshot : empty;
            Log(L"[AICONSTRUCT] trace remaining=%ld action=%hs reason=%hs team=%d teamPtr=0x%08X unit=0x%08X constructType=%u cost=%u constructing=%u account=%u reservedArea=%u helpers=end:%hs reserved:%hs refund:%hs add:%hs stop:%hs\n",
                remaining,
                action ? action : "unknown",
                reason ? reason : "unspecified",
                current.teamId,
                static_cast<uint32_t>(reinterpret_cast<uintptr_t>(current.teamPtr)),
                static_cast<uint32_t>(reinterpret_cast<uintptr_t>(unitPtr)),
                current.constructType,
                current.constructCost,
                current.constructing,
                current.account,
                current.reservedArea,
                BoolText(g_BzrFn_AIBuildConstructionEnd != nullptr),
                BoolText(g_BzrFn_AIBuildReservedAreaRemove != nullptr),
                BoolText(g_BzrFn_AISpentCreditRefund != nullptr),
                BoolText(g_BzrFn_AIBuildUnassignedCCAdd != nullptr),
                BoolText(g_BzrFn_UnitsSOrderStop != nullptr));
        }

        static bool TryCaptureConstructorCleanupSnapshot(void* unitPtr,
                                                        ConstructorCleanupSnapshot& outSnapshot,
                                                        const char** outReason)
        {
            outSnapshot = {};
            if (outReason)
                *outReason = "unknown";
            if (!unitPtr)
            {
                if (outReason)
                    *outReason = "null_unit";
                return false;
            }

            __try
            {
                if (*reinterpret_cast<const uint32_t*>(g_AiGameInitialisedAddr) == 0)
                {
                    if (outReason)
                        *outReason = "ai_not_ready";
                    return false;
                }

                auto* unitBytes = reinterpret_cast<const uint8_t*>(unitPtr);
                const int teamId =
                    static_cast<int>(*reinterpret_cast<const int8_t*>(unitBytes + kUnitTeamOffset));
                if (teamId < 0 || teamId >= kAiTeamCount)
                {
                    if (outReason)
                        *outReason = "team_invalid";
                    return false;
                }

                auto* teamAicontrol =
                    reinterpret_cast<const uint8_t*>(g_AiTeamDataBaseAddr + (teamId * kAiTeamDataStride));
                if (*teamAicontrol == 0)
                {
                    if (outReason)
                        *outReason = "team_not_ai";
                    return false;
                }

                // AiTeamTable (0x00920F04) is a pointer variable holding a
                // pointer to the per-team record pointers (#1594, as
                // ai_construction_counter_repair.cpp reads it). Indexing
                // the variable itself read whatever sits next to it.
                if (g_AiTeamTableAddr == 0)
                {
                    if (outReason)
                        *outReason = "team_table_missing";
                    return false;
                }
                const uint32_t teamTableAddr =
                    *reinterpret_cast<const uint32_t*>(g_AiTeamTableAddr);
                if (teamTableAddr == 0)
                {
                    if (outReason)
                        *outReason = "team_table_missing";
                    return false;
                }
                outSnapshot.teamPtr =
                    reinterpret_cast<void* const*>(teamTableAddr)[teamId];
                if (!outSnapshot.teamPtr)
                {
                    if (outReason)
                        *outReason = "team_ptr_missing";
                    return false;
                }

                void* typePtr = *reinterpret_cast<void* const*>(unitBytes + kUnitTypeOffset);
                if (!typePtr)
                {
                    if (outReason)
                        *outReason = "missing_type";
                    return false;
                }

                const uint32_t abilities =
                    *reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(typePtr) +
                                                       kUnitTypeAbilitiesOffset);
                if ((abilities & kConstructorAbilityMask) == 0)
                {
                    if (outReason)
                        *outReason = "not_constructor";
                    return false;
                }

                outSnapshot.teamId = teamId;
                outSnapshot.constructType =
                    *reinterpret_cast<const uint32_t*>(unitBytes + kUnitAiConstructTypeOffset);
                outSnapshot.constructCost =
                    *reinterpret_cast<const uint32_t*>(unitBytes + kUnitAiConstructCostOffset);
                outSnapshot.constructing =
                    *reinterpret_cast<const uint32_t*>(unitBytes + kUnitAiConstructingOffset);
                outSnapshot.reservedArea =
                    *reinterpret_cast<const uint32_t*>(unitBytes + kUnitAiReservedAreaOffset);
                outSnapshot.account =
                    *reinterpret_cast<const uint32_t*>(unitBytes + kUnitAiAccountOffset);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                outSnapshot = {};
                if (outReason)
                    *outReason = "access_fault";
                return false;
            }

            if (outReason)
                *outReason = "eligible";
            return true;
        }

        static bool TryApplyConstructorRemoteBuildDeathCleanup(void* unitPtr,
                                                               ConstructorCleanupSnapshot& outSnapshot,
                                                               const char** outReason)
        {
            outSnapshot = {};
            if (outReason)
                *outReason = "unknown";

            if (!g_ConstructorRemoteBuildFixActive ||
                !g_BzrFn_AIBuildConstructionEnd ||
                !g_BzrFn_AIBuildReservedAreaRemove ||
                !g_BzrFn_AISpentCreditRefund ||
                !g_BzrFn_AIBuildUnassignedCCAdd ||
                !unitPtr)
            {
                if (outReason)
                    *outReason = !g_ConstructorRemoteBuildFixActive
                        ? (g_ConstructorRemoteBuildFixEnabled ? "network_game" : "fix_disabled")
                        : (!unitPtr ? "null_unit" : "helpers_missing");
                return false;
            }

            if (!TryCaptureConstructorCleanupSnapshot(unitPtr, outSnapshot, outReason))
                return false;

            if (outSnapshot.constructType == 0)
            {
                if (outReason)
                    *outReason = "construct_type_zero";
                return false;
            }

            if (outSnapshot.constructing == 0)
            {
                if (outReason)
                    *outReason = "constructing_zero";
                return false;
            }

            g_BzrFn_AIBuildConstructionEnd(outSnapshot.teamId, static_cast<int>(outSnapshot.constructType));
            g_BzrFn_AIBuildReservedAreaRemove(outSnapshot.teamId, static_cast<int>(outSnapshot.reservedArea));
            g_BzrFn_AISpentCreditRefund(outSnapshot.teamId, nullptr, unitPtr);
            if (outSnapshot.teamPtr)
                g_BzrFn_AIBuildUnassignedCCAdd(outSnapshot.teamPtr, unitPtr);
            if (g_BzrFn_UnitsSOrderStop)
                g_BzrFn_UnitsSOrderStop(unitPtr);

            auto* unitBytes = reinterpret_cast<uint8_t*>(unitPtr);
            *reinterpret_cast<uint32_t*>(unitBytes + kUnitAiConstructTypeOffset) = 0;
            *reinterpret_cast<uint32_t*>(unitBytes + kUnitAiConstructCostOffset) = 0;
            *reinterpret_cast<uint32_t*>(unitBytes + kUnitAiConstructingOffset) = 0;
            *reinterpret_cast<uint32_t*>(unitBytes + kUnitAiAccountOffset) = 0;
            *reinterpret_cast<uint32_t*>(unitBytes + kUnitAiReservedAreaOffset) = 0;

            Log(L"[AICONSTRUCT] Applied constructor death cleanup action=death_cleanup team=%d teamPtr=0x%08X unit=0x%08X constructType=%u cost=%u constructing=%u account=%u reservedArea=%u end=0x%08X reserved=0x%08X refund=0x%08X add=0x%08X stop=0x%08X\n",
                outSnapshot.teamId,
                static_cast<uint32_t>(reinterpret_cast<uintptr_t>(outSnapshot.teamPtr)),
                static_cast<uint32_t>(reinterpret_cast<uintptr_t>(unitPtr)),
                outSnapshot.constructType,
                outSnapshot.constructCost,
                outSnapshot.constructing,
                outSnapshot.account,
                outSnapshot.reservedArea,
                static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_BzrFn_AIBuildConstructionEnd)),
                static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_BzrFn_AIBuildReservedAreaRemove)),
                static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_BzrFn_AISpentCreditRefund)),
                static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_BzrFn_AIBuildUnassignedCCAdd)),
                static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_BzrFn_UnitsSOrderStop)));

            if (outReason)
                *outReason = "applied";
            TraceConstructorRemoteBuildEvent("death_cleanup", "applied", unitPtr, &outSnapshot);

            return true;
        }

        void __cdecl AIUnitRemoveConstructorCleanupHook(void* unitPtr)
        {
            ConstructorCleanupSnapshot snapshot = {};
            const char* reason = nullptr;
            const bool applied = TryApplyConstructorRemoteBuildDeathCleanup(unitPtr, snapshot, &reason);

            TraceConstructorRemoteBuildEvent(applied ? "forward_after_cleanup" : "fallback", reason, unitPtr, &snapshot);
            if (g_BzrFn_AIUnitRemove)
                g_BzrFn_AIUnitRemove(unitPtr);
        }

        static bool ConstructorRemoteBuildAddressesBound()
        {
            static const bool bound = [] {
                const HookEngine::EngineRow rows[] = {
                    { "AIUnitRemove", &g_AIUnitRemoveAddr },
                    { "AiGameInitialised", &g_AiGameInitialisedAddr },
                    { "AiTeamTable", &g_AiTeamTableAddr },
                    { "AiTeamData", &g_AiTeamDataBaseAddr },
                };
                return HookEngine::BindEngineRows("Constructor remote-build cleanup", rows);
            }();
            return bound;
        }

        void InstallConstructorRemoteBuildFixIfPossible()
        {
            if (g_ConstructorRemoteBuildFixInstalled)
                return;

            if (g_AIUnitRemoveDetour.trampoline && g_BzrFn_AIUnitRemove)
            {
                g_ConstructorRemoteBuildFixInstalled = true;
                return;
            }

            if (!ConstructorRemoteBuildAddressesBound())
                return;

            // push ebp; mov ebp,esp; push ecx; cmp dword [AiGameInitialised],0.
            // The AIUnitRemove row guard covers these bytes, so the copy taken
            // here is the stock entry of whichever build the row was made for.
            uint8_t expectedAIUnitRemoveBytes[kAIUnitRemoveDetourLen] = {};
            if (!HookEngine::ReadMemory(g_AIUnitRemoveAddr, expectedAIUnitRemoveBytes,
                                        sizeof(expectedAIUnitRemoveBytes)))
            {
                if (!g_ConstructorRemoteBuildFixMismatchLogged)
                {
                    Log(L"[AICONSTRUCT] AI_UnitRemove entry unreadable at 0x%08X; deferring constructor death cleanup hook\n",
                        g_AIUnitRemoveAddr);
                    g_ConstructorRemoteBuildFixMismatchLogged = true;
                }
                return;
            }

            if (!InstallInlineDetour32(g_AIUnitRemoveDetour,
                                       g_AIUnitRemoveAddr,
                                       reinterpret_cast<void*>(AIUnitRemoveConstructorCleanupHook),
                                       kAIUnitRemoveDetourLen,
                                       expectedAIUnitRemoveBytes,
                                       sizeof(expectedAIUnitRemoveBytes), BZROpenShim::PublishTrampolineSlot(g_BzrFn_AIUnitRemove)))
            {
                Log(L"[AICONSTRUCT] Failed installing AI_UnitRemove cleanup hook at 0x%08X\n",
                    g_AIUnitRemoveAddr);
                return;
            }

            g_BzrFn_AIUnitRemove =
                reinterpret_cast<FnAIUnitRemove>(g_AIUnitRemoveDetour.trampoline);
            g_ConstructorRemoteBuildFixInstalled = (g_BzrFn_AIUnitRemove != nullptr);
            if (g_ConstructorRemoteBuildFixInstalled)
            {
                g_ConstructorRemoteBuildFixMismatchLogged = false;
                Log(L"[AICONSTRUCT] Installed AI_UnitRemove cleanup hook entry=0x%08X trampoline=0x%08X trace=%hs\n",
                    g_AIUnitRemoveAddr,
                    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_AIUnitRemoveDetour.trampoline)),
                    BoolText(ShouldTraceConstructorRemoteBuildFix()));
            }
        }
    }

}
