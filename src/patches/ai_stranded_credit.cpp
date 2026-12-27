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
// 60 s of game time without a purchase, move credit
// from accounts with no pending node into pending nodes it makes affordable
// (AiStrandedCreditPolicy::Compute), at most once per 60 s per team. Only
// credit[1..31] (+0xBC + a*4) is written; their sum, credit[0], the plan
// (+0x60/+0xB4), the node list (+0x264/+0x26C), the counters and unit records
// are read-only here.
//
// Purchase signal: the credit debit AIBuild_CreditDebit FUN_0068ff30(team,
// account, cost) is detoured and counts one purchase per call. Its sole caller is
// the node purchase FUN_00690fc0.c:46, once per consumed node, and that function
// runs only inside the planner tick (FUN_006927b0.c:23-25 -> 00692700 / 006925e0 /
// 00691a60 -> 006919a0). The AI struct's +0xB8 is NOT a purchase signal: it is the
// "Prespent Allowance" (FUN_006928f0.c:13), += cost per consumed node
// (FUN_00690fc0.c:48) and -= cost when the build starts (FUN_0068ffb0.c:9, from
// Build_ConstructUnit 006a4230.c:34 / Build 006a4380.c:34) in the same tick, so a
// unit purchase nets 0 there. AIBuild_ConstructionBegin 0x00690570 fires at the same
// point (FUN_00690fc0.c:45) but is detoured only by the opt-in TraceAIBuildLedger
// diagnostic; the debit has no other detour.
//
// Multiplayer: AI planning is part of the simulation and every peer runs it, so
// the fix stands down in a network game unless the running mission opts in on
// every machine (SDK OpenShimSetAiStrandedCreditAllowedInNetwork, mission
// scoped, cleared at mission end and by the EXU mission-hook reset). Once a
// mission opts in, the mission decides and each player's [Fixes]
// AIStrandedCredit is ignored, so every peer runs the same rule. Everything the
// decision reads is simulation state: game time (GetGameTime), debit calls, credits,
// the node list, and a per-team clock reset by SetAIP's CreditDistribute
// (0x00692990, reached from AI_Team::SetPlan FUN_00695560 via FUN_00692d70.c:26),
// by the opt-in call and at the mission seams. No heap pointer is compared.
//
// AiCreditResync ([Fixes], default OFF, single player only; from
// OpenShim-Extended's AiCreditResync): the same expired stall clock also
// catches a team whose credit TOTAL credit[0] has fallen below its real
// scrap. Producer::StartBuild failures are swallowed by Build_ConstructUnit /
// Build (R:006a4230.c:33-36, candidate 3 in
// reverse_engineering/notes/ai_long_game_build_stall_20261109.md): the credit
// is debited, the scrap is not spent. With scrap at the cap no new credit
// arrives, so the team can hold 40/40 scrap with credit 0 and never build
// again (seen live in OpenShim-Extended, 2026-12-12). Moving credit between
// accounts cannot help then. The resync raises credit[0] to the team's scrap
// and re-splits it with the engine's own CreditDistribute (which also restarts
// the stall clock). It only raises, never lowers, and runs only when the
// stall clock has expired. It stands down in every network game, opted in or
// not, so peers of an opted-in game keep running the same rule.
//
// Pilot gate (same switch and scope): the planner pays for a unit as soon as its
// account covers the scrap, but Producer::StartBuild also needs pilots and its
// refusal is swallowed, so an AI without pilots pays for units that never appear
// until its credit is gone. With scrap at the cap no new credit arrives, and the
// AI builds nothing for the rest of the match, even after pilots return. While
// the planner tick runs, the node cost getter AIBuild_CostOfObject reports a unit
// the team has too few pilots for as unbuildable. The planner then skips it, keeps
// the credit, and buys it once pilots are back. Pilots and costs are read through
// the engine's own getters, the ones StartBuild compares. Buildings take no pilot
// and are never gated.
//
// Lost orders (same switch, skirmish AI teams only: a campaign mission may count on
// a destroyed factory staying gone, or on the rows below it going on): a NUMBER_TO_HAVE row adds the team's "under
// construction" count to the live count. That count is never ended for a finished
// building or for an order whose producer died, so a destroyed factory looked as if
// one were already on its way and was never replaced. The row count call subtracts
// such orders (Policy::LostOrders) and leaves the order counters as they are.
//
// Recount (skirmish AI teams only, same reason): the engine adds a building to the
// AI's live count and never takes it out, so a destroyed factory still counts. After a
// save is loaded it adds every object twice, so the AI believes it has double what it
// has. Once a second, before a planner tick, the team's live counts are counted afresh with the
// engine's own object walk.
#include "ai_stranded_credit_policy.h"
#include "bzr_hooks.h"
#include "hook_engine.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "patcher.h"
#include "skirmish.h"
#include "shim_log.h"

#include <windows.h>
#include <atomic>
#include <cstdint>
#include <unordered_map>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            namespace Policy = AiStrandedCreditPolicy;

            constexpr int kTeamCount = 16;
            constexpr uintptr_t kAiTeam = 0x00;         // int team number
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
            using FnUnitPilotCost = int(__cdecl*)(int team, void* unitClass);
            using FnTeamPilots = int(__thiscall*)(void* team);
            using FnCreditDistribute = void(__cdecl*)(int team);
            using FnCreditDebit = void(__cdecl*)(int team, int account, int cost);

            // push ebp; mov ebp,esp; sub esp,8; mov eax,[ebp+8] (next: push eax; call rel32).
            const uint8_t kPlannerTickPrologue[9] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x8B, 0x45, 0x08 };
            const uint8_t kCostOfObjectPrologue[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08 };
            // push ebp; mov ebp,esp; sub esp,0Ch; mov eax,[ebp+8] (next: mov ecx,[0x00920F04]).
            const uint8_t kCreditDistributePrologue[9] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0x8B, 0x45, 0x08 };
            // push ebp; mov ebp,esp; push ecx; mov eax,[ebp+8] (next: mov ecx,[0x00920F04]).
            const uint8_t kCreditDebitPrologue[7] = { 0x55, 0x8B, 0xEC, 0x51, 0x8B, 0x45, 0x08 };

            bool g_ConfigRead = false;
            bool g_IniEnabled = false; // [Fixes] AIStrandedCredit; decides in single player only
            bool g_KillSwitch = false; // OPENSHIM_DISABLE_AI_STRANDED_CREDIT
            bool g_ResyncIni = false;  // [Fixes] AiCreditResync; single player only
            uint32_t g_TeamTable = 0;  // Team* [16] (TeamPointerTable); 0 = resync unavailable
            constexpr uintptr_t kTeamScrap = 0x16C;      // xor 0x33333333 (FUN_005E10B0)
            constexpr uint32_t kTeamScrapXor = 0x33333333u;
            bool g_Installed = false;
            bool g_GateComplete = false; // pilot gate and row redirect both installed
            std::atomic<bool> g_MissionAllowsNetwork{ false };

            FnCostOfObject g_Cost = nullptr;
            FnGetGameTime g_GameTime = nullptr;
            InlineDetour32 g_TickDetour;
            FnPlannerTick g_OrigTick = nullptr;
            InlineDetour32 g_DistributeDetour;
            FnCreditDistribute g_OrigDistribute = nullptr;
            InlineDetour32 g_DebitDetour;
            FnCreditDebit g_OrigDebit = nullptr;
            InlineDetour32 g_CostDetour;
            FnCostOfObject g_OrigCost = nullptr;

            // Pilot gate inputs, bound with the hooks.
            constexpr uintptr_t kPrereqStride = 0x9C;
            constexpr uintptr_t kPrereqRecord = 0x04; // unit record; its first int is the unit class index
            uint32_t g_PrereqTable = 0;  // holds the prereq table pointer
            uint32_t g_PrereqCount = 0;
            uint32_t g_UnitVector = 0;   // {begin, end, ...} of pointers whose first dword is the class
            uint32_t g_PilotTeams = 0;   // Team* [16]
            FnUnitPilotCost g_UnitPilotCost = nullptr;
            FnTeamPilots g_TeamPilots = nullptr;
            using FnTypeCount = int(__cdecl*)(unsigned type, int team);
            FnTypeCount g_TypeCount = nullptr;
            constexpr uint32_t kHaveRowCallOffset = 0xC; // row start -> E8 of the count call
            using FnTypeAdd = void(__cdecl*)(unsigned type, int team);
            using FnAttachmentNext = const uint8_t*(__cdecl*)(void* iterator);
            FnTypeAdd g_TypeAdd = nullptr;
            FnAttachmentNext g_NextUnit = nullptr;
            FnAttachmentNext g_NextBuilding = nullptr;
            uint32_t g_AiInitialised = 0;
            uint32_t g_TypeTableReady = 0;
            bool g_RecountFailed = false;
            float g_RecountTime[kTeamCount] = {};
            constexpr int kMaxCountedTypes = 1024;
            constexpr int kPrereqLive = 0x1C; // int per team in a type record (AiTypeCount)
            uint32_t g_OrderCounts = 0;    // int* [16] by team, indexed by type; 0 = unavailable
            uint32_t g_OrderAllocated = 0; // int [16], 1 while the team's table exists
            std::unordered_map<uint32_t, Policy::OrderTrack> g_Orders; // (team << 16) | type
            int g_GateTeam = -1;         // team whose planner tick is running, else -1
            constexpr float kPilotLogSeconds = 60.0f;
            float g_PilotLogTime[kTeamCount] = {}; // game time of the last pilot line per team, 0 = none

            // Game thread only (AI_Process).
            Policy::TeamClock g_Clock[kTeamCount];
            Policy::NoMoveLog g_NoMoveLog[kTeamCount];
            uint32_t g_Debits[kTeamCount] = {}; // credit debits (purchases) per team, wraps

            void ResetAllClocks()
            {
                for (int team = 0; team < kTeamCount; ++team)
                {
                    g_Clock[team] = Policy::TeamClock{};
                    g_NoMoveLog[team] = Policy::NoMoveLog{};
                    g_PilotLogTime[team] = 0.0f;
                }
                g_Orders.clear();
                g_GateTeam = -1;
            }

            // The engine's order count for a type, and whether it is a building.
            bool ReadOrders(int team, unsigned type, int& ordered, bool& building)
            {
                __try
                {
                    const unsigned id = type & 0xFFFF;
                    if (!g_OrderCounts || !g_OrderAllocated)
                        return false;
                    const int count = *reinterpret_cast<const int*>(static_cast<uintptr_t>(g_PrereqCount));
                    const auto* table = *reinterpret_cast<const uint8_t* const*>(static_cast<uintptr_t>(g_PrereqTable));
                    if (!table || count <= 0 || id >= static_cast<unsigned>(count))
                        return false;
                    if (reinterpret_cast<const int*>(static_cast<uintptr_t>(g_OrderAllocated))[team] != 1)
                        return false;
                    const int* orders = reinterpret_cast<const int* const*>(static_cast<uintptr_t>(g_OrderCounts))[team];
                    if (!orders)
                        return false;
                    ordered = orders[id];
                    building = table[id * kPrereqStride] == 1;
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            int LostOrders(int team, unsigned type, int count)
            {
                int ordered = 0;
                bool building = false;
                if (!ReadOrders(team, type, ordered, building))
                    return 0;
                const float now = g_GameTime();
                Policy::OrderTrack& track = g_Orders[(static_cast<uint32_t>(team) << 16) | (type & 0xFFFF)];
                const int before = track.lost;
                const int lost = Policy::LostOrders(track, building, count, ordered,
                                                    now > 0.0f ? static_cast<uint64_t>(now * 1000.0f) : 0);
                if (lost > before && !building)
                    Log(L"[AICREDIT] team=%d type=%u: an order was lost (%d of %d); it can be ordered again\n",
                        team, type & 0xFFFF, lost, ordered);
                return lost;
            }

            // Pilots short for this build-list type. Anything that cannot be read, and
            // every building, counts as not short, which leaves the stock purchase.
            bool UnitLacksPilots(int team, unsigned type, int& need, int& have)
            {
                __try
                {
                    const unsigned id = type & 0xFFFF;
                    const int count = *reinterpret_cast<const int*>(static_cast<uintptr_t>(g_PrereqCount));
                    const auto* table = *reinterpret_cast<const uint8_t* const*>(static_cast<uintptr_t>(g_PrereqTable));
                    if (!table || count <= 0 || id >= static_cast<unsigned>(count))
                        return false;
                    const uint8_t* entry = table + id * kPrereqStride;
                    if (entry[0] != 0) // 0 = unit, 1 = building
                        return false;
                    const auto* record = *reinterpret_cast<const int* const*>(entry + kPrereqRecord);
                    const auto* const* const* vec = reinterpret_cast<const uint32_t* const* const*>(static_cast<uintptr_t>(g_UnitVector));
                    if (!record || !vec[0] || record[0] < 0 || record[0] >= vec[1] - vec[0] || !vec[0][record[0]])
                        return false;
                    void* unitClass = reinterpret_cast<void*>(static_cast<uintptr_t>(*vec[0][record[0]]));
                    void* teamPtr = reinterpret_cast<void* const*>(static_cast<uintptr_t>(g_PilotTeams))[team];
                    if (!unitClass || !teamPtr)
                        return false;
                    need = g_UnitPilotCost(team, unitClass);
                    have = g_TeamPilots(teamPtr);
                    return Policy::LacksPilots(need, have);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            int __cdecl CostOfObjectHook(unsigned type)
            {
                const int cost = g_OrigCost(type);
                const int team = g_GateTeam;
                if (team < 0)
                    return cost;
                int need = 0, have = 0;
                if (!UnitLacksPilots(team, type, need, have))
                    return cost;
                const float now = g_GameTime();
                if (g_PilotLogTime[team] == 0.0f || now - g_PilotLogTime[team] >= kPilotLogSeconds)
                {
                    g_PilotLogTime[team] = now;
                    Log(L"[AICREDIT] team=%d waits for pilots (has %d, next unit needs %d); its build credit is kept\n", team, have, need);
                }
                return Policy::kUnbuildableCost;
            }

            // The engine's object iterator (AiAttachmentIterNext / AiBuildingIterNext):
            // position, kind (0 units, 1 buildings), team filter. The engine reads the
            // first three ints; the rest is slack.
            struct AttachmentIter
            {
                int index;
                int kind;
                int team;
                int slack[5];
            };

            // One pass over the team's units and buildings. count = false only makes the
            // engine create attachments that are missing, whose constructors add to the
            // live count themselves.
            void WalkTeam(int team, bool count)
            {
                AttachmentIter units = { 0, 0, team };
                while (const uint8_t* record = g_NextUnit(&units))
                {
                    const auto* type = *reinterpret_cast<const uint8_t* const*>(record + 8);
                    if (count && record[0x10] == team && type)
                        g_TypeAdd(*reinterpret_cast<const uint16_t*>(type + 0x5A), team);
                }
                AttachmentIter buildings = { 0, 1, team };
                while (const uint8_t* record = g_NextBuilding(&buildings))
                {
                    const auto* type = *reinterpret_cast<const uint16_t* const*>(record + 0x14);
                    if (count && record[0] == team && type)
                        g_TypeAdd(*type, team);
                }
            }

            // Counts what the team really has into the engine's live counts, with the
            // engine's own walk and add function (what it does when it builds the table).
            // The last count to rise from zero refreshes what the team can build.
            void RecountTeam(int team)
            {
                if (!g_TypeAdd || g_RecountFailed)
                    return;
                const int types = *reinterpret_cast<const int*>(static_cast<uintptr_t>(g_PrereqCount));
                auto* table = *reinterpret_cast<uint8_t* const*>(static_cast<uintptr_t>(g_PrereqTable));
                if (*reinterpret_cast<const int*>(static_cast<uintptr_t>(g_AiInitialised)) != 1 ||
                    *reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(g_TypeTableReady)) != 1 ||
                    !table || types <= 0 || types > kMaxCountedTypes)
                    return;
                static int before[kMaxCountedTypes];
                const auto live = [&](int type) -> int& {
                    return *reinterpret_cast<int*>(table + type * kPrereqStride + kPrereqLive + team * sizeof(int));
                };
                bool cleared = false;
                __try
                {
                    WalkTeam(team, false);
                    for (int type = 0; type < types; ++type)
                        before[type] = live(type);
                    cleared = true;
                    for (int type = 0; type < types; ++type)
                        live(type) = 0;
                    WalkTeam(team, true);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    g_RecountFailed = true;
                    if (cleared)
                        for (int type = 0; type < types; ++type)
                            live(type) = before[type];
                    Log(L"[AICREDIT] recount failed; the AI's live counts are left as the engine keeps them\n");
                    return;
                }
                for (int type = 0; type < types; ++type)
                    if (live(type) != before[type])
                        Log(L"[AICREDIT] team=%d type=%d: the AI counted %d, it has %d\n", team, type, before[type], live(type));
            }

            // Replaces the live-count call of the NUMBER_TO_HAVE row loop (cdecl, args
            // type and team, result in eax; the caller pops 8 bytes).
            int __cdecl HaveRowCountHook(unsigned type, int team)
            {
                const int count = g_TypeCount(type, team);
                const int gate = g_GateTeam;
                if (gate < 0)
                    return count;
                int need = 0, have = 0;
                // Tracked on every call, so a change is not missed while pilots are short.
                const int lost = Skirmish::RunsAiTeam(gate) ? LostOrders(gate, type, count) : 0;
                return Policy::RowCount(count - lost, UnitLacksPilots(gate, type, need, have));
            }

            // Why an expired stall moved nothing (NoMoveLog reasons; 0 is reserved).
            enum NoMoveReason : int
            {
                kMoved = 0,
                kBudgetNotSplit = 1,
                kNodeCountOutOfRange = 2,
                kNoDeficit = 3,
                kReadFault = 4,
            };

            const char* NoMoveReasonText(int reason)
            {
                switch (reason)
                {
                case kBudgetNotSplit: return "budget not split (+0x240 = 0)";
                case kNodeCountOutOfRange: return "node count out of range";
                case kNoDeficit: return "no deficit (no idle credit, or no pending node it can fund)";
                case kReadFault: return "read fault";
                default: return "?";
                }
            }

            bool ResyncActive()
            {
                return g_Installed && g_ResyncIni && g_TeamTable != 0 && IsSinglePlayerSession();
            }

            // credit[0] below the team's real scrap: returns the scrap to raise it to,
            // or 0 when no resync is due. SEH-guarded reads of engine state.
            int ResyncTarget(const uint8_t* ai, int team, int& total)
            {
                total = 0;
                __try
                {
                    const uint32_t teamPtr = reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(g_TeamTable))[team];
                    if (teamPtr == 0)
                        return 0;
                    const int scrap = static_cast<int>(
                        *reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(teamPtr) + kTeamScrap) ^ kTeamScrapXor);
                    total = *reinterpret_cast<const int*>(ai + kAiCredits);
                    return (scrap > 0 && total < scrap) ? scrap : 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return 0;
                }
            }

            bool WriteTotal(uint8_t* ai, int value)
            {
                __try
                {
                    *reinterpret_cast<int*>(ai + kAiCredits) = value;
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            bool Active()
            {
                if (!g_Installed)
                    return false;
                // In a network game the mission's opt-in decides alone, so every peer
                // applies the same rule whatever its own INI says.
                if (!IsSinglePlayerSession())
                    return g_MissionAllowsNetwork.load(std::memory_order_acquire);
                return g_IniEnabled;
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
            // the node array's allocation is inferred, not pinned. Returns kMoved or
            // the reason nothing moved; count gets the node count read.
            int Rebalance(uint8_t* ai, Policy::Plan& plan, int& count)
            {
                count = 0;
                __try
                {
                    if (*reinterpret_cast<const int*>(ai + kAiBudgetValid) == 0)
                        return kBudgetNotSplit;
                    count = *reinterpret_cast<const int*>(ai + kAiNodeCount);
                    if (count <= 0 || count > kMaxNodes)
                        return kNodeCountOutOfRange;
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
                        return kNoDeficit;
                    for (int a = 1; a < Policy::kAccounts; ++a)
                        credit[a] += plan.delta[a];
                    return kMoved;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return kReadFault;
                }
            }

            void __cdecl CreditDistributeHook(int team);

            void __cdecl PlannerTickHook(void* aiPtr)
            {
                auto* ai = static_cast<uint8_t*>(aiPtr);
                const bool rebalance = Active();
                const bool resync = ResyncActive();
                if (!ai || !(rebalance || resync))
                {
                    g_OrigTick(aiPtr);
                    return;
                }
                const int team = *reinterpret_cast<const int*>(ai + kAiTeam);
                if (team < 0 || team >= kTeamCount)
                {
                    g_OrigTick(aiPtr);
                    return;
                }
                // Every debit of this team happens inside this call (see the header).
                const uint32_t debitsBefore = g_Debits[team];
                if (rebalance && Skirmish::RunsAiTeam(team))
                {
                    // The planner runs up to 60 times a second; a recount recomputes what
                    // the team can build. Either direction: a loaded save moves time back.
                    const float now = g_GameTime();
                    if (now - g_RecountTime[team] >= 1.0f || now < g_RecountTime[team])
                    {
                        g_RecountTime[team] = now;
                        RecountTeam(team);
                    }
                }
                g_GateTeam = rebalance ? team : -1;
                g_OrigTick(aiPtr);
                g_GateTeam = -1;
                const bool purchased = g_Debits[team] != debitsBefore;
                if (purchased)
                    Policy::ClearNoMoveLog(g_NoMoveLog[team]);
                // Simulation time, not wall time: every peer of an opted-in network
                // game must decide on the same tick, and a pause must not count.
                const float gameTime = g_GameTime();
                const uint64_t nowMs = gameTime > 0.0f ? static_cast<uint64_t>(gameTime * 1000.0f) : 0;
                if (!Policy::OnPlannerTick(g_Clock[team], nowMs, purchased))
                    return;
                if (resync)
                {
                    int total = 0;
                    const int scrap = ResyncTarget(ai, team, total);
                    if (scrap > 0 && WriteTotal(ai, scrap))
                    {
                        // Re-split the raised total over the accounts by budget (zero all,
                        // re-add the total); the hook above also restarts the clock.
                        CreditDistributeHook(team);
                        Log(L"[AICREDIT] team=%d resync: credit total %d raised to team scrap %d\n", team, total, scrap);
                        return;
                    }
                }
                if (!rebalance)
                {
                    Policy::OnMoved(g_Clock[team]);
                    return;
                }
                Policy::Plan plan;
                int count = 0;
                g_GateTeam = team; // no credit moves to a unit the team has no pilots for
                const int reason = Rebalance(ai, plan, count);
                g_GateTeam = -1;
                if (reason != kMoved)
                {
                    // Decision log: the stall expired but nothing moved. Change-only,
                    // at most once per 60 s per team.
                    if (Policy::ShouldLogNoMove(g_NoMoveLog[team], nowMs, reason))
                        Log(L"[AICREDIT] team=%d stalled %llus, moved=0: %hs (nodes=%d)\n", team,
                            static_cast<unsigned long long>(g_Clock[team].stalledMs / 1000), NoMoveReasonText(reason), count);
                    return;
                }
                Policy::OnMoved(g_Clock[team]);
                Policy::ClearNoMoveLog(g_NoMoveLog[team]);
                char from[128], to[128];
                FormatMask(plan.fromMask, from, sizeof(from));
                FormatMask(plan.toMask, to, sizeof(to));
                Log(L"[AICREDIT] team=%d moved=%d from=[%hs] to=[%hs]\n", team, plan.moved, from, to);
            }

            // SetAIP (AI_Team::SetPlan) pools the team's credit here; a new plan starts
            // a fresh stall clock, as the stock workaround does.
            void __cdecl CreditDistributeHook(int team)
            {
                g_OrigDistribute(team);
                if (team >= 0 && team < kTeamCount)
                {
                    g_Clock[team] = Policy::TeamClock{};
                    g_NoMoveLog[team] = Policy::NoMoveLog{};
                }
            }

            // AIBuild_CreditDebit: one call per purchased node (FUN_00690fc0.c:46).
            void __cdecl CreditDebitHook(int team, int account, int cost)
            {
                g_OrigDebit(team, account, cost);
                if (team >= 0 && team < kTeamCount)
                    ++g_Debits[team];
            }

            bool InstallHooks()
            {
                uint32_t fnTick = 0, fnCost = 0, fnTime = 0, fnDistribute = 0, fnDebit = 0;
                uint32_t fnUnitTypeAt = 0, fnPilotCost = 0, fnPilots = 0, fnTypeCount = 0, haveRow = 0;
                const HookEngine::EngineRow rows[] = {
                    { "AiBuildPlannerTick", &fnTick },
                    { "AiBuildCostOfObject", &fnCost },
                    { "GetGameTime", &fnTime },
                    { "AiBuildCreditDistribute", &fnDistribute },
                    { "AiBuildCreditDebit", &fnDebit },
                };
                const HookEngine::EngineRow gateRows[] = {
                    { "AiPrereqTable", &g_PrereqTable },
                    { "AiPrereqCount", &g_PrereqCount },
                    { "AiUnitTypeAt", &fnUnitTypeAt },
                    { "TeamPointerTable", &g_PilotTeams },
                    { "BuildPilotCost", &fnPilotCost },
                    { "HudFadeGetPilots", &fnPilots },
                    { "AiTypeCount", &fnTypeCount },
                    { "AiBuildHaveRowCountCall", &haveRow },
                };
                const HookEngine::EngineRow orderRows[] = {
                    { "AiConstructionCounts", &g_OrderCounts },
                    { "AiConstructionAllocated", &g_OrderAllocated },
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
                // Clock reset first: without it the tick detour must not run.
                if (!InstallInlineDetour32(g_DistributeDetour, fnDistribute, reinterpret_cast<void*>(CreditDistributeHook),
                                           sizeof(kCreditDistributePrologue), kCreditDistributePrologue,
                                           sizeof(kCreditDistributePrologue),
                                           reinterpret_cast<void* volatile*>(&g_OrigDistribute)))
                {
                    Log(L"[AICREDIT] CreditDistribute detour failed; fix disabled\n");
                    return false;
                }
                // Purchase signal next: without it every tick would read as a stall.
                if (!InstallInlineDetour32(g_DebitDetour, fnDebit, reinterpret_cast<void*>(CreditDebitHook),
                                           sizeof(kCreditDebitPrologue), kCreditDebitPrologue, sizeof(kCreditDebitPrologue),
                                           reinterpret_cast<void* volatile*>(&g_OrigDebit)))
                {
                    Log(L"[AICREDIT] CreditDebit detour failed; fix disabled\n");
                    return false;
                }
                // Before the tick: it passes every call through until the tick hook sets a team.
                // Without the gate the credit moves below still work.
                if (HookEngine::BindEngineRows("AI pilot gate", gateRows))
                {
                    // The unit class vector is the operand of the guarded mov ecx, imm32.
                    g_UnitVector = *reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(fnUnitTypeAt) + 8);
                    g_UnitPilotCost = reinterpret_cast<FnUnitPilotCost>(fnPilotCost);
                    g_TeamPilots = reinterpret_cast<FnTeamPilots>(fnPilots);
                    if (!InstallInlineDetour32(g_CostDetour, fnCost, reinterpret_cast<void*>(CostOfObjectHook),
                                               sizeof(kCostOfObjectPrologue), kCostOfObjectPrologue, sizeof(kCostOfObjectPrologue),
                                               reinterpret_cast<void* volatile*>(&g_OrigCost)))
                        Log(L"[AICREDIT] CostOfObject detour failed; pilot gate off\n");
                    else
                    {
                        g_TypeCount = reinterpret_cast<FnTypeCount>(fnTypeCount);
                        if (!HookEngine::BindEngineRows("AI lost orders", orderRows))
                            g_OrderCounts = g_OrderAllocated = 0;
                        uint32_t fnAdd = 0, fnNextUnit = 0, fnNextBuilding = 0;
                        const HookEngine::EngineRow recountRows[] = {
                            { "AiGameInitialised", &g_AiInitialised },
                            { "AiTypeTableReady", &g_TypeTableReady },
                            { "AiAttachmentIterNext", &fnNextUnit },
                            { "AiBuildingIterNext", &fnNextBuilding },
                            { "AiTypeAdd", &fnAdd },
                        };
                        if (HookEngine::BindEngineRows("AI recount", recountRows))
                        {
                            g_NextUnit = reinterpret_cast<FnAttachmentNext>(fnNextUnit);
                            g_NextBuilding = reinterpret_cast<FnAttachmentNext>(fnNextBuilding);
                            g_TypeAdd = reinterpret_cast<FnTypeAdd>(fnAdd);
                        }
                        if (!RedirectCallTarget(haveRow + kHaveRowCallOffset, fnTypeCount,
                                                reinterpret_cast<uintptr_t>(&HaveRowCountHook)))
                            Log(L"[AICREDIT] plan row call not redirected; a pilot-short unit still holds back lower rows\n");
                        else
                            g_GateComplete = true;
                    }
                }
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

        // Game thread (mission Lua). Restarts every team's stall clock so all peers,
        // including one that joined mid-game, count from the same call.
        bool SetAiStrandedCreditNetworkAllowed(bool allowed)
        {
            // A peer that is missing part of the fix would plan differently from the others.
            const bool usable = g_Installed && g_GateComplete;
            g_MissionAllowsNetwork.store(allowed && usable, std::memory_order_release);
            ResetAllClocks();
            Log(L"[AICREDIT] network-game opt-in %hs by the mission (ini=%hs installed=%hs)\n",
                allowed ? "set" : "cleared", g_IniEnabled ? "on" : "off", usable ? "yes" : g_Installed ? "partly" : "no");
            // Report a refusal (kill switch, byte mismatch, failed detour) so the mission can
            // see that this peer will not move credit, instead of desyncing silently.
            return !allowed || usable;
        }

        // Game thread (mission end seam / EXU reset); the planner tick runs on the
        // same thread, so the clocks need no lock.
        void ResetAiStrandedCreditMission()
        {
            if (g_MissionAllowsNetwork.exchange(false, std::memory_order_acq_rel))
                Log(L"[AICREDIT] network-game opt-in cleared (mission reset)\n");
            ResetAllClocks();
        }

        void InitializeAiStrandedCreditConfig()
        {
            if (g_ConfigRead)
                return;
            g_ConfigRead = true;

            // Bug fix: default ON when the key is absent. Read once at startup.
            // The hooks install even when the INI is off: in a network game a mission
            // opt-in overrides the INI.
            bool cfg = true;
            g_IniEnabled = !TryGetUserConfigBool(kUserConfigFixesSection, "AIStrandedCredit", cfg) || cfg;
            // Debug kill switch. It also beats a mission opt-in, so a peer that sets it
            // in an opted-in network game diverges from the others (desync).
            g_KillSwitch = EnvFlagEnabled("OPENSHIM_DISABLE_AI_STRANDED_CREDIT");
            // Default OFF until live-verified on our build; single player only.
            bool resync = false;
            g_ResyncIni = TryGetUserConfigBool(kUserConfigFixesSection, "AiCreditResync", resync) && resync;
            if (!g_KillSwitch)
                InstallHooks();
            if (g_ResyncIni)
            {
                const HookEngine::EngineRow teamRows[] = { { "TeamPointerTable", &g_TeamTable } };
                if (!HookEngine::BindEngineRows("AI credit resync", teamRows))
                    g_TeamTable = 0;
                Log(L"[AICREDIT] credit total resync %hs (single player only)\n",
                    g_Installed && g_TeamTable != 0 ? "on" : "unavailable");
            }
            Log(L"[AICREDIT] AI stranded credit fix %hs, single player %hs (network game: only when the mission opts in; after 60 s of game time without an AI purchase, moves idle account credit to unaffordable build-list nodes, at most once per 60 s per team)\n",
                g_KillSwitch ? "killed by env" : (g_Installed ? "installed" : "not installed"),
                g_IniEnabled ? "on" : "off");
        }
    }
}
