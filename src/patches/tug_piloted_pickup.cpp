// tug_piloted_pickup.cpp
// BZR Open Shim - let the player's tug pick up a piloted craft of its own
// team (issue #1308). [Gameplay] TugPiloted, default OFF, single player only;
// kill switch OPENSHIM_DISABLE_TUG_PILOTED. Read once at startup.
//
// Stock Tug::GetCommand (rows TugVtable 0x00889008, TugGetCommandSlot
// 0x0088903C = slot 13, TugGetCommand 0x005ED0B0; thiscall, ret 4) offers
// CMD_PICKUP only for an empty craft (no AI process) and answers CMD_FOLLOW
// for a friendly piloted one. The slot wrapper calls stock first and changes
// only that CMD_FOLLOW, by the rule in include/tug_pickup_policy.h. What the
// tug and the carried craft's own AI then do is not traced yet (UNKNOWN):
// the option ships off until the live check in Docs/ACTIVE_PATCHES.md.
//
// Fields, all read the way stock Tug::GetCommand reads them (GOG 2.2.301
// disassembly 0x005ED0B0-0x005ED1DE):
//   tug +0x300            cargo (0 = carries nothing), cmp at 0x005ED18F;
//   target +0x18          secondary vtable; slot 0, thiscall with
//                         ecx = target+0x18, returns the GameObjectClass
//                         (0x005ED0C6-0x005ED0D4);
//   class +0x14 / +0x1C   signature / category (0x005ED0DC / 0x005ED0E5);
//   target +0xFC          AI process, read by 0x0045BDF0 at 0x005ED1A7;
//   object +0x174         team (skirmish.cpp, kObjTeam).
#include "tug_pickup_policy.h"

#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "engine_globals.h"
#include "hook_engine.h"
#include "patcher.h"
#include "shim_log.h"

#include <Windows.h>
#include <cstdint>
#include <cstring>

namespace BZROpenShim::Hooks
{
    namespace
    {
        namespace Policy = TugPickupPolicy;

        using FnGetCommand = int(__thiscall*)(void* tug, void* target);
        using FnGetClass = void*(__thiscall*)(void* classInterface);

        constexpr char kKillSwitch[] = "OPENSHIM_DISABLE_TUG_PILOTED";
        constexpr size_t kGetCommandSlot = 13;
        constexpr size_t kTugCargoOffset = 0x300;
        constexpr size_t kObjClassInterfaceOffset = 0x18;
        constexpr size_t kClassSigOffset = 0x14;
        constexpr size_t kClassCategoryOffset = 0x1C;
        constexpr size_t kObjAiProcessOffset = 0xFC;
        constexpr size_t kObjTeamOffset = 0x174;

        uint32_t g_TugVtableAddr = 0;
        uint32_t g_TugGetCommandSlotAddr = 0;
        uint32_t g_TugGetCommandAddr = 0;
        FnGetCommand g_StockGetCommand = nullptr;

        // Set once at startup, before the slot is written; false after any
        // failed check, so the wrapper (if ever reached) returns stock.
        bool g_Enabled = false;
        volatile LONG g_LogBudget = 16;

        void* ReadSlot(uintptr_t slot)
        {
            __try
            {
                return *reinterpret_cast<void* const*>(slot);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        int ReadTeam(const uint8_t* object)
        {
            int team = 0;
            std::memcpy(&team, object + kObjTeamOffset, sizeof(team));
            return team;
        }

        // Fills the target and tug fields of q. False on any fault, so the
        // caller keeps the stock answer.
        bool ReadQuery(void* tug, void* target, Policy::Query& q)
        {
            __try
            {
                const auto* t = static_cast<const uint8_t*>(tug);
                const auto* o = static_cast<const uint8_t*>(target);
                q.tugHasCargo = *reinterpret_cast<void* const*>(t + kTugCargoOffset) != nullptr;
                q.tugTeam = ReadTeam(t);
                q.targetTeam = ReadTeam(o);
                q.targetIsTug = tug == target;
                q.targetHasAiProcess = *reinterpret_cast<void* const*>(o + kObjAiProcessOffset) != nullptr;

                void* const classInterface = const_cast<uint8_t*>(o + kObjClassInterfaceOffset);
                const auto* vtable = *reinterpret_cast<const FnGetClass* const*>(classInterface);
                if (!vtable || !vtable[0])
                    return false;
                const auto* cls = static_cast<const uint8_t*>(vtable[0](classInterface));
                if (!cls)
                    return false;
                std::memcpy(&q.targetSig, cls + kClassSigOffset, sizeof(q.targetSig));
                std::memcpy(&q.targetCategory, cls + kClassCategoryOffset, sizeof(q.targetCategory));

                const uintptr_t userSlot = EngineGlobals::UserObjectSlot();
                if (!userSlot)
                    return false;
                const auto* user = *reinterpret_cast<const uint8_t* const*>(userSlot);
                if (!user)
                    return false;
                q.targetIsUser = user == o;
                q.userTeam = ReadTeam(user);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        int __fastcall TugGetCommandHook(void* tug, void* /*edx*/, void* target)
        {
            const int stock = g_StockGetCommand(tug, target);
            if (stock != Policy::kCmdFollow || !g_Enabled || !target)
                return stock;
            Policy::Query q;
            q.stockCommand = stock;
            q.optionOn = g_Enabled;
            q.singlePlayer = IsSinglePlayerSession();
            if (q.singlePlayer)
                q.readOk = ReadQuery(tug, target, q);
            const int result = Policy::Decide(q);
            if (result != stock && InterlockedDecrement(&g_LogBudget) >= 0)
                LogShimA(LogLevel::Info, "TUGPILOT",
                         "[TUGPILOT] pickup offered: tug 0x%08X, piloted craft 0x%08X (team %d, category %d)",
                         static_cast<uint32_t>(reinterpret_cast<uintptr_t>(tug)),
                         static_cast<uint32_t>(reinterpret_cast<uintptr_t>(target)), q.targetTeam,
                         q.targetCategory);
            return result;
        }
    }

    // Installed only when the option is on (read once). The slot must still
    // hold stock Tug::GetCommand, else the feature stays off.
    void InstallTugPilotedPickupIfPossible()
    {
        static bool s_tried = false;
        if (s_tried)
            return;
        s_tried = true;

        bool value = false;
        g_Enabled = TryGetUserConfigBool("Gameplay", "TugPiloted", value) ? value : false;
        if (EnvFlagEnabled(kKillSwitch))
            g_Enabled = false;
        if (!g_Enabled)
        {
            Log(L"[TUGPILOT] Off (openshim.ini [Gameplay] TugPiloted or %hs); not installed\n", kKillSwitch);
            return;
        }

        const HookEngine::EngineRow rows[] = {
            { "TugVtable", &g_TugVtableAddr },
            { "TugGetCommandSlot", &g_TugGetCommandSlotAddr },
            { "TugGetCommand", &g_TugGetCommandAddr },
        };
        if (!HookEngine::BindEngineRows("Tug piloted pickup", rows))
        {
            g_Enabled = false;
            Log(L"[TUGPILOT] Engine rows did not bind; feature unavailable\n");
            return;
        }
        if (g_TugGetCommandSlotAddr != g_TugVtableAddr + kGetCommandSlot * sizeof(void*) ||
            !VtableTypeNameMatches(g_TugVtableAddr, ".?AVTug@@"))
        {
            g_Enabled = false;
            Log(L"[TUGPILOT] Tug vtable RTTI or slot mismatch (vtable 0x%08X, slot 0x%08X); not installed\n",
                g_TugVtableAddr, g_TugGetCommandSlotAddr);
            return;
        }

        void* const current = ReadSlot(g_TugGetCommandSlotAddr);
        void* const hook = reinterpret_cast<void*>(&TugGetCommandHook);
        if (current != hook && current != reinterpret_cast<void*>(static_cast<uintptr_t>(g_TugGetCommandAddr)))
        {
            g_Enabled = false;
            Log(L"[TUGPILOT] Tug slot 13 holds 0x%08X, not stock 0x%08X; not installed\n",
                static_cast<uint32_t>(reinterpret_cast<uintptr_t>(current)), g_TugGetCommandAddr);
            return;
        }
        g_StockGetCommand = reinterpret_cast<FnGetCommand>(static_cast<uintptr_t>(g_TugGetCommandAddr));
        const bool ok = current == hook || WritePointerValue(g_TugGetCommandSlotAddr, hook);
        if (!ok)
            g_Enabled = false;
        Log(L"[TUGPILOT] Tug::GetCommand slot 0x%08X %hs (single player only)\n", g_TugGetCommandSlotAddr,
            ok ? "hooked" : "write refused; feature off");
    }
}
