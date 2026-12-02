// ai_stranded_credit.cpp
// BZR Open Shim - AIStrandedCredit ([Fixes], default ON; single player, or co-op by mission opt-in):
// ends the AIP build stall (typically 30-45 minutes in) that re-calling SetAIP
// clears, by moving credit stranded in accounts whose wants are met to the
// accounts whose build-list nodes cannot be paid for.
//
// Mechanism (GOG decompile, battlezone98redux.exe-6777ca):
//   - The planner tick FUN_006927b0(ai) (called once per AI team from
//     AI_Process FUN_0068f970) rebuilds the node list (FUN_00690e80) and buys
//     nodes through FUN_00690fc0, which consumes a node only when
//     cost <= credit[node account] (FUN_00690fc0.c:37-39) and debits only that
//     account and the total credit[0] (FUN_0068ff30.c:12-13).
//   - Income is split across accounts 1..31 by budget (FUN_00692ba0 ->
//     FUN_00692c40, remainder FUN_00692ce0). Nothing moves credit between
//     accounts except SetAIP's CreditDistribute FUN_00692990 (zero all, re-add
//     the total, FUN_00692990.c:11-15).
//   - Once team scrap sits at its cap, Team::AddScrap (FUN_005e1010.c:12-13,25)
//     feeds no new credit, and accounts below cost stay there forever.
//
// Fix: detour the planner tick. After the original runs, if the team has gone
// 60 s of game time without a purchase (spent +0xB8 unchanged), move credit
// from accounts with no pending node into pending nodes it makes affordable
// (AiStrandedCreditPolicy::Compute), at most once per 60 s per team. Only
// credit[1..31] (+0xBC + a*4) is written; their sum, credit[0], the plan
// (+0x60/+0xB4), the node list (+0x264/+0x26C), the counters and unit records
// are read-only here.
//
// Multiplayer: AI planning is part of the simulation and every peer runs it, so
// the fix stands down in a network game unless the running mission opts in on
// every machine (SDK OpenShimSetAiStrandedCreditAllowedInNetwork, mission
// scoped, cleared at mission end and by the EXU mission-hook reset). The user's
// [Fixes] AIStrandedCredit still decides.
#include "ai_stranded_credit_policy.h"
#include "bzr_hooks.h"
#include "hook_engine.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "patcher.h"
#include "shim_log.h"

#include <windows.h>
#include <atomic>
#include <cstdint>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            namespace Policy = AiStrandedCreditPolicy;

            constexpr int kTeamCount = 16;
            constexpr uintptr_t kAiTeam = 0x00;         // int team number
            constexpr uintptr_t kAiSpent = 0xB8;        // int, += cost per consumed node
            constexpr uintptr_t kAiCredits = 0xBC;      // int [32], account 0 = team total
            constexpr uintptr_t kAiBudgetValid = 0x240; // int, 0 = no split (FUN_00692d70)
            constexpr uintptr_t kAiNodeCount = 0x264;   // int
            constexpr uintptr_t kAiNodes = 0x26C;       // {remaining, type, account, mode, ptr}
            constexpr uintptr_t kAiNodeStride = 20;
            // The node array is inline up to the next field the tick uses (+0x58C).
            constexpr int kMaxNodes = static_cast<int>((0x58C - kAiNodes) / kAiNodeStride);

            using FnPlannerTick = void(__cdecl*)(void* ai);
            using FnCostOfObject = int(__cdecl*)(unsigned type);
            using FnGetGameTime = float(__cdecl*)();

            // push ebp; mov ebp,esp; sub esp,8; mov eax,[ebp+8] (next: push eax; call rel32).
            const uint8_t kPlannerTickPrologue[9] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x8B, 0x45, 0x08 };
            const uint8_t kCostOfObjectPrologue[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08 };

            bool g_ConfigRead = false;
            bool g_Enabled = false;
            bool g_Installed = false;
            std::atomic<bool> g_MissionAllowsNetwork{ false };

            FnCostOfObject g_Cost = nullptr;
            FnGetGameTime g_GameTime = nullptr;
            InlineDetour32 g_TickDetour;
            FnPlannerTick g_OrigTick = nullptr;

            // Game thread only (AI_Process).
            Policy::TeamClock g_Clock[kTeamCount];
            uintptr_t g_ClockAi[kTeamCount] = {};

            bool Active()
            {
                return g_Enabled && g_Installed &&
                       (IsSinglePlayerSession() || g_MissionAllowsNetwork.load(std::memory_order_acquire));
            }

            void FormatMask(uint32_t mask, char* out, size_t len)
            {
                size_t w = 0;
                out[0] = 0;
                for (int a = 0; a < Policy::kAccounts && w + 4 < len; ++a)
                {
                    if (!(mask & (1u << a)))
                        continue;
                    const int k = _snprintf_s(out + w, len - w, _TRUNCATE, w ? ",%d" : "%d", a);
                    if (k < 0)
                        break;
                    w += static_cast<size_t>(k);
                }
            }

            // Reads the nodes and credits, plans, and applies the move. SEH-guarded:
            // the node array's allocation is inferred, not pinned.
            bool Rebalance(uint8_t* ai, Policy::Plan& plan)
            {
                __try
                {
                    if (*reinterpret_cast<const int*>(ai + kAiBudgetValid) == 0)
                        return false;
                    const int count = *reinterpret_cast<const int*>(ai + kAiNodeCount);
                    if (count <= 0 || count > kMaxNodes)
                        return false;
                    Policy::Node nodes[kMaxNodes];
                    for (int i = 0; i < count; ++i)
                    {
                        const int* raw = reinterpret_cast<const int*>(ai + kAiNodes + static_cast<uintptr_t>(i) * kAiNodeStride);
                        nodes[i].remaining = raw[0];
                        nodes[i].account = raw[2];
                        nodes[i].cost = raw[0] > 0 && Policy::IsSpendAccount(raw[2])
                                            ? g_Cost(static_cast<unsigned>(raw[1]))
                                            : 0;
                    }
                    int* credit = reinterpret_cast<int*>(ai + kAiCredits);
                    int snapshot[Policy::kAccounts];
                    for (int a = 0; a < Policy::kAccounts; ++a)
                        snapshot[a] = credit[a];
                    plan = Policy::Compute(snapshot, nodes, count);
                    if (plan.moved <= 0)
                        return false;
                    for (int a = 1; a < Policy::kAccounts; ++a)
                        credit[a] += plan.delta[a];
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            void __cdecl PlannerTickHook(void* aiPtr)
            {
                auto* ai = static_cast<uint8_t*>(aiPtr);
                if (!ai || !Active())
                {
                    g_OrigTick(aiPtr);
                    return;
                }
                const int spentBefore = *reinterpret_cast<const int*>(ai + kAiSpent);
                g_OrigTick(aiPtr);
                const int team = *reinterpret_cast<const int*>(ai + kAiTeam);
                if (team < 0 || team >= kTeamCount)
                    return;
                // Same team slot owned by a new AI object: new mission or SetAIP rebuild.
                if (g_ClockAi[team] != reinterpret_cast<uintptr_t>(ai))
                {
                    g_ClockAi[team] = reinterpret_cast<uintptr_t>(ai);
                    g_Clock[team] = Policy::TeamClock{};
                }
                const bool purchased = *reinterpret_cast<const int*>(ai + kAiSpent) != spentBefore;
                // Simulation time, not wall time: every peer of an opted-in network
                // game must decide on the same tick, and a pause must not count.
                const float gameTime = g_GameTime();
                const uint64_t nowMs = gameTime > 0.0f ? static_cast<uint64_t>(gameTime * 1000.0f) : 0;
                if (!Policy::OnPlannerTick(g_Clock[team], nowMs, purchased))
                    return;
                Policy::Plan plan;
                if (!Rebalance(ai, plan))
                    return;
                Policy::OnMoved(g_Clock[team]);
                char from[128], to[128];
                FormatMask(plan.fromMask, from, sizeof(from));
                FormatMask(plan.toMask, to, sizeof(to));
                Log(L"[AICREDIT] team=%d moved=%d from=[%hs] to=[%hs]\n", team, plan.moved, from, to);
            }

            bool InstallHooks()
            {
                uint32_t fnTick = 0, fnCost = 0, fnTime = 0;
                const HookEngine::EngineRow rows[] = {
                    { "AiBuildPlannerTick", &fnTick },
                    { "AiBuildCostOfObject", &fnCost },
                    { "GetGameTime", &fnTime },
                };
                if (!HookEngine::BindEngineRows("AI stranded credit", rows))
                    return false;
                if (!ExpectedBytesMatchAt(fnCost, kCostOfObjectPrologue, sizeof(kCostOfObjectPrologue)))
                {
                    Log(L"[AICREDIT] AIBuild_CostOfObject bytes differ; fix stands down\n");
                    return false;
                }
                g_Cost = reinterpret_cast<FnCostOfObject>(fnCost);
                g_GameTime = reinterpret_cast<FnGetGameTime>(fnTime);
                if (!InstallInlineDetour32(g_TickDetour, fnTick, reinterpret_cast<void*>(PlannerTickHook),
                                           sizeof(kPlannerTickPrologue), kPlannerTickPrologue, sizeof(kPlannerTickPrologue),
                                           reinterpret_cast<void* volatile*>(&g_OrigTick)))
                {
                    Log(L"[AICREDIT] Planner tick detour failed; fix disabled\n");
                    return false;
                }
                g_Installed = true;
                return true;
            }
        }

        bool SetAiStrandedCreditNetworkAllowed(bool allowed)
        {
            g_MissionAllowsNetwork.store(allowed, std::memory_order_release);
            Log(L"[AICREDIT] network-game opt-in %hs by the mission (enabled=%hs installed=%hs)\n",
                allowed ? "set" : "cleared", g_Enabled ? "yes" : "no", g_Installed ? "yes" : "no");
            return true;
        }

        // Game thread (mission end seam / EXU reset); the planner tick runs on the
        // same thread, so the clocks need no lock.
        void ResetAiStrandedCreditMission()
        {
            if (g_MissionAllowsNetwork.exchange(false, std::memory_order_acq_rel))
                Log(L"[AICREDIT] network-game opt-in cleared (mission reset)\n");
            for (int team = 0; team < kTeamCount; ++team)
            {
                g_Clock[team] = Policy::TeamClock{};
                g_ClockAi[team] = 0;
            }
        }

        void InitializeAiStrandedCreditConfig()
        {
            if (g_ConfigRead)
                return;
            g_ConfigRead = true;

            // Bug fix: default ON when the key is absent. Read once at startup.
            bool cfg = true;
            g_Enabled = !TryGetUserConfigBool(kUserConfigFixesSection, "AIStrandedCredit", cfg) || cfg;
            if (EnvFlagEnabled("OPENSHIM_DISABLE_AI_STRANDED_CREDIT"))
                g_Enabled = false;
            if (g_Enabled && !InstallHooks())
                g_Enabled = false;
            Log(L"[AICREDIT] AI stranded credit fix %hs (single player, or a network game the mission opts in; after 60 s without an AI purchase, moves idle account credit to unaffordable build-list nodes, at most once per 60 s per team)\n",
                g_Enabled ? "active" : "off");
        }
    }
}
