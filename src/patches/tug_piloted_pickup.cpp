// tug_piloted_pickup.cpp
// BZR Open Shim - let the player's tug pick up a piloted craft of its own
// team (issue #1308). [Gameplay] TugPiloted, default OFF, single player only;
// kill switch OPENSHIM_DISABLE_TUG_PILOTED. Read once at startup.
//
// Stock Tug::GetCommand (rows TugVtable 0x00889008, TugGetCommandSlot
// 0x0088903C = slot 13, TugGetCommand 0x005ED0B0; thiscall, ret 4) offers
// CMD_PICKUP only for an empty craft (no AI process) and answers CMD_FOLLOW
// for a friendly piloted one. The slot wrapper calls stock first and changes
// only that CMD_FOLLOW, by the rule in include/tug_pickup_policy.h.
//
// The offer alone never picked anything up (issue #1929): the pickup refuses a
// piloted craft in two more places, both traced in GOG 2.2.301:
//   1. TugPickup::DoNear 0x005EFE30, first run within 30 m, ends the task when
//      the target's GetHitch (+0x220) is 0. Craft::Simulate 0x004AB380 sets
//      +0x220 to the craft's own OBJ76 while it has no AI process and clears
//      it every tick while it has one (tugs excepted). So the tug closed in,
//      then its command dropped to 0. The slot-15 wrapper sets +0x220 the same
//      way just before stock DoNear; Craft::Simulate clears it again itself.
//   2. LoadCargo 0x005EC4C0 (cdecl, only called at 0x005ECC03 in
//      Tug::Simulate) takes the nearest object with a hitch and +0xFC == 0.
//      The redirected call hands the ordered piloted craft to stock
//      Tug::SetCargo 0x005ED4B0; any other case runs stock LoadCargo.
//
// The craft keeps its AI process (nulling +0xFC would let anyone board it and
// lose its orders). Instead its AI step is skipped and its controls are zeroed
// while it is near the tug that is picking it up, and while it is carried, so
// it neither drives nor fires. Its state is untouched: it resumes its order on
// the first step after the drop. AiMission::Update 0x0045D240 already skips a
// process whose +0x14 is set, without deleting anything at that point; the
// test at 0x0045D387 is replaced by a call that returns the same flag, or
// "skip" for a held craft. EXU owns the next site (0x0045D398, its
// PathBlock::AiStepCall), so that one is left alone.
//
// Deployed craft (+0x228 != 0: turrets, howitzers, Recyclers) are refused. If
// any row, RTTI name or slot fails its check nothing is installed.
//
// Fields, all read the way stock Tug::GetCommand reads them (GOG 2.2.301
// disassembly 0x005ED0B0-0x005ED1DE):
//   tug +0x300            cargo (0 = carries nothing), cmp at 0x005ED18F;
//   target +0x18          secondary vtable; slot 0, thiscall with
//                         ecx = target+0x18, returns the GameObjectClass
//                         (0x005ED0C6-0x005ED0D4);
//   class +0x14 / +0x1C   signature / category (0x005ED0DC / 0x005ED0E5);
//   target +0xFC          AI process, read by 0x0045BDF0 at 0x005ED1A7;
//   object +0x174         team (skirmish.cpp, kObjTeam);
//   object +0x9C / +0xA0  is cargo / its carrier (Tug::SetCargo);
//   object +0xF4          OBJ76; craft +0x230 control block (+0xC4..+0xD8
//                         steer..jump as stock zeroes them for an empty craft
//                         in HoverCraft::Simulate 0x004EBFD0, +0xE0 deploy).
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
        constexpr size_t kObjIsCargoOffset = 0x9C;
        constexpr size_t kObjCarrierOffset = 0xA0;
        constexpr size_t kObjObj76Offset = 0xF4;
        constexpr size_t kObjHitchOffset = 0x220;
        constexpr size_t kCraftDeployStateOffset = 0x228;
        constexpr size_t kCraftControlsOffset = 0x230;
        constexpr size_t kControlSteerOffset = 0xC4;  // six dwords, to jump +0xD8
        constexpr size_t kControlDeployOffset = 0xE0;
        constexpr size_t kGetPositionSlot = 3;        // secondary vtable
        constexpr size_t kProcessOwnerOffset = 0x0C;
        constexpr size_t kProcessDoneOffset = 0x14;
        constexpr size_t kTugProcessStateOffset = 0x18;
        constexpr size_t kTugProcessTargetOffset = 0x30;
        constexpr int kTugProcessPickup = 4;
        constexpr size_t kDoNearSlot = 15;
        constexpr size_t kTaskTugOffset = 0x10;
        constexpr size_t kTaskTargetOffset = 0x18;
        constexpr float kLoadRange = 30.0f;           // stock LoadCargo's radius
        constexpr size_t kDoneTestLen = 7;            // mov + cmp, before the jne
        constexpr ULONGLONG kHoldMs = 250;

        uint32_t g_TugVtableAddr = 0;
        uint32_t g_TugGetCommandSlotAddr = 0;
        uint32_t g_TugGetCommandAddr = 0;
        FnGetCommand g_StockGetCommand = nullptr;

        using FnDoNear = bool(__thiscall*)(void* task); // AL: the caller tests it
        using FnLoadCargo = void(__cdecl*)(void* tug);
        using FnSetCargo = void(__thiscall*)(void* tug, void* cargo);
        using FnGetObj = void*(__cdecl*)(uint32_t handle);
        using FnGetPosition = const float*(__thiscall*)(void* objectInterface);

        uint32_t g_TugPickupVtableAddr = 0;
        uint32_t g_TugPickupDoNearAddr = 0;
        uint32_t g_LoadCargoAddr = 0;
        uint32_t g_LoadCargoCallAddr = 0;
        uint32_t g_SetCargoAddr = 0;
        uint32_t g_TugProcessVtableAddr = 0;
        uint32_t g_TugFriendVtableAddr = 0;
        uint32_t g_TugEnemyVtableAddr = 0;
        uint32_t g_DoneTestAddr = 0;
        uint32_t g_GetObjAddr = 0;

        // Craft a tug is picking up right now. Only compared, never followed;
        // refreshed by every DoNear, so it lapses when the task ends. Game
        // thread only.
        struct Hold
        {
            const void* craft;
            ULONGLONG until;
        };
        Hold g_Holds[8] = {};

        // Set once at startup, after every write succeeded; while it is false
        // each hook only runs stock.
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
                q.tugIsCargo = t[kObjIsCargoOffset] != 0;
                q.targetIsCargo = o[kObjIsCargoOffset] != 0;
                std::memcpy(&q.targetDeployState, o + kCraftDeployStateOffset, sizeof(q.targetDeployState));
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

        // The offer rule again, for a pickup already under way.
        bool PickupStillAllowed(void* tug, void* target)
        {
            if (!g_Enabled || !tug || !target || !IsSinglePlayerSession())
                return false;
            Policy::Query q;
            q.stockCommand = Policy::kCmdFollow;
            q.optionOn = true;
            q.singlePlayer = true;
            q.readOk = ReadQuery(tug, target, q);
            return Policy::PilotedPickupAllowed(q);
        }

        // What Craft::Simulate does for an empty craft.
        bool SetOwnHitch(void* target)
        {
            __try
            {
                auto* o = static_cast<uint8_t*>(target);
                void* const obj76 = *reinterpret_cast<void**>(o + kObjObj76Offset);
                if (!obj76)
                    return false;
                *reinterpret_cast<void**>(o + kObjHitchOffset) = obj76;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void HoldCraft(const void* craft)
        {
            const ULONGLONG now = GetTickCount64();
            Hold* slot = nullptr;
            for (Hold& hold : g_Holds)
            {
                if (hold.craft == craft)
                {
                    slot = &hold;
                    break;
                }
                if (!slot && hold.until <= now)
                    slot = &hold;
            }
            if (slot)
                *slot = { craft, now + kHoldMs };
        }

        bool IsHeldForPickup(const void* craft)
        {
            for (const Hold& hold : g_Holds)
                if (hold.craft == craft)
                    return hold.until > GetTickCount64();
            return false;
        }

        bool ReadTask(void* task, void*& tug, void*& target)
        {
            __try
            {
                const auto* t = static_cast<const uint8_t*>(task);
                tug = *reinterpret_cast<void* const*>(t + kTaskTugOffset);
                target = *reinterpret_cast<void* const*>(t + kTaskTargetOffset);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool __fastcall TugPickupDoNearHook(void* task, void* /*edx*/)
        {
            void* tug = nullptr;
            void* target = nullptr;
            if (g_Enabled && ReadTask(task, tug, target) && PickupStillAllowed(tug, target) &&
                SetOwnHitch(target))
                HoldCraft(target);
            return reinterpret_cast<FnDoNear>(static_cast<uintptr_t>(g_TugPickupDoNearAddr))(task);
        }

        const float* Position(uint8_t* object)
        {
            void* const iface = object + kObjClassInterfaceOffset;
            return (*reinterpret_cast<const FnGetPosition* const*>(iface))[kGetPositionSlot](iface);
        }

        // The craft the tug's own AI was ordered to pick up, when it is within
        // stock's load radius (x/z distance, as stock measures it); else null.
        void* OrderedTargetInRange(void* tug)
        {
            __try
            {
                auto* t = static_cast<uint8_t*>(tug);
                const auto* process = *reinterpret_cast<const uint8_t* const*>(t + kObjAiProcessOffset);
                if (!process)
                    return nullptr;
                const uint32_t vtable = *reinterpret_cast<const uint32_t*>(process);
                if (vtable != g_TugProcessVtableAddr && vtable != g_TugFriendVtableAddr &&
                    vtable != g_TugEnemyVtableAddr)
                    return nullptr;
                if (*reinterpret_cast<const int*>(process + kTugProcessStateOffset) != kTugProcessPickup)
                    return nullptr;
                const uint32_t handle = *reinterpret_cast<const uint32_t*>(process + kTugProcessTargetOffset);
                auto* target = static_cast<uint8_t*>(
                    reinterpret_cast<FnGetObj>(static_cast<uintptr_t>(g_GetObjAddr))(handle));
                if (!target)
                    return nullptr;
                const float* const a = Position(t);
                const float ax = a[0], az = a[2];
                const float* const b = Position(target);
                const float dx = b[0] - ax, dz = b[2] - az;
                return dx * dx + dz * dz <= kLoadRange * kLoadRange ? target : nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        void __cdecl LoadCargoHook(void* tug)
        {
            void* const target = g_Enabled ? OrderedTargetInRange(tug) : nullptr;
            if (!target || !PickupStillAllowed(tug, target) || !SetOwnHitch(target))
            {
                reinterpret_cast<FnLoadCargo>(static_cast<uintptr_t>(g_LoadCargoAddr))(tug);
                return;
            }
            reinterpret_cast<FnSetCargo>(static_cast<uintptr_t>(g_SetCargoAddr))(tug, target);
            if (InterlockedDecrement(&g_LogBudget) >= 0)
                LogShimA(LogLevel::Info, "TUGPILOT",
                         "[TUGPILOT] loaded: tug 0x%08X carries piloted craft 0x%08X; its AI is held until the drop",
                         static_cast<uint32_t>(reinterpret_cast<uintptr_t>(tug)),
                         static_cast<uint32_t>(reinterpret_cast<uintptr_t>(target)));
        }

        // True when this process's craft must not think this step; its
        // controls are zeroed then.
        bool HoldProcess(const uint8_t* process)
        {
            __try
            {
                auto* craft = *reinterpret_cast<uint8_t* const*>(process + kProcessOwnerOffset);
                if (!craft)
                    return false;
                const bool pickup = IsHeldForPickup(craft);
                if (!pickup && craft[kObjIsCargoOffset] == 0)
                    return false;
                const uintptr_t userSlot = EngineGlobals::UserObjectSlot();
                const auto* user = userSlot ? *reinterpret_cast<const uint8_t* const*>(userSlot) : nullptr;
                if (!user)
                    return false;

                Policy::CarriedQuery q;
                q.optionOn = g_Enabled;
                q.singlePlayer = IsSinglePlayerSession();
                q.craftIsUser = user == craft;
                q.processIsCrafts = *reinterpret_cast<const uint8_t* const*>(craft + kObjAiProcessOffset) == process;
                q.userTeam = ReadTeam(user);
                const auto* carrier = *reinterpret_cast<const uint8_t* const*>(craft + kObjCarrierOffset);
                if (carrier)
                {
                    q.carrierIsTug = *reinterpret_cast<const uint32_t*>(carrier) == g_TugVtableAddr;
                    if (q.carrierIsTug)
                    {
                        q.carrierHoldsCraft =
                            *reinterpret_cast<const uint8_t* const*>(carrier + kTugCargoOffset) == craft;
                        q.carrierTeam = ReadTeam(carrier);
                    }
                }
                q.readOk = true;
                const bool pickupHold =
                    pickup && q.optionOn && q.singlePlayer && !q.craftIsUser && q.processIsCrafts;
                if (!pickupHold && !Policy::CarriedAiHeld(q))
                    return false;

                auto* controls = *reinterpret_cast<uint8_t* const*>(craft + kCraftControlsOffset);
                if (controls)
                {
                    std::memset(controls + kControlSteerOffset, 0, 6 * sizeof(uint32_t));
                    std::memset(controls + kControlDeployOffset, 0, sizeof(uint32_t));
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        int __cdecl SkipProcess(const uint8_t* process)
        {
            if (*reinterpret_cast<const int*>(process + kProcessDoneOffset) != 0)
                return 1;
            return g_Enabled && HoldProcess(process) ? 1 : 0;
        }

        // Called at 0x0045D387 in place of `mov eax,[ebp-14h]; cmp [eax+14h],0`.
        // ebp is still AiMission::Update's frame, [ebp-14h] the AiProcess. Must
        // return ZF = "run it" for the jne that follows; eax, ecx and edx are
        // reloaded on both of its paths.
        __declspec(naked) void ProcessDoneTestThunk()
        {
            __asm
            {
                push dword ptr [ebp - 0x14]
                call SkipProcess
                add esp, 4
                test eax, eax
                ret
            }
        }

        bool SlotIsStock(const wchar_t* what, uintptr_t slot, uint32_t stock)
        {
            void* const current = ReadSlot(slot);
            if (current == reinterpret_cast<void*>(static_cast<uintptr_t>(stock)))
                return true;
            Log(L"[TUGPILOT] %ls slot 0x%08X holds 0x%08X, not stock 0x%08X; not installed\n", what,
                static_cast<uint32_t>(slot), static_cast<uint32_t>(reinterpret_cast<uintptr_t>(current)), stock);
            return false;
        }

        bool WriteDoneTest()
        {
            uint8_t code[kDoneTestLen] = { 0xE8, 0, 0, 0, 0, 0x90, 0x90 };  // nops keep the flags
            const int32_t relative = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&ProcessDoneTestThunk)) -
                                     static_cast<int32_t>(g_DoneTestAddr + 5);
            std::memcpy(code + 1, &relative, sizeof(relative));
            return WritePatchBytes(g_DoneTestAddr, code, sizeof(code));
        }
    }

    // Installed only when the option is on (read once). Every row, RTTI name
    // and slot is checked before the first write, else the feature stays off.
    void InstallTugPilotedPickupIfPossible()
    {
        static bool s_tried = false;
        if (s_tried)
            return;
        s_tried = true;

        bool value = false;
        bool enabled = TryGetUserConfigBool("Gameplay", "TugPiloted", value) ? value : false;
        if (EnvFlagEnabled(kKillSwitch))
            enabled = false;
        if (!enabled)
        {
            Log(L"[TUGPILOT] Off (openshim.ini [Gameplay] TugPiloted or %hs); not installed\n", kKillSwitch);
            return;
        }

        const HookEngine::EngineRow rows[] = {
            { "TugVtable", &g_TugVtableAddr },
            { "TugGetCommandSlot", &g_TugGetCommandSlotAddr },
            { "TugGetCommand", &g_TugGetCommandAddr },
            { "TugPickupVtable", &g_TugPickupVtableAddr },
            { "TugPickupDoNear", &g_TugPickupDoNearAddr },
            { "TugLoadCargo", &g_LoadCargoAddr },
            { "TugSimulateLoadCargoCall", &g_LoadCargoCallAddr },
            { "TugSetCargo", &g_SetCargoAddr },
            { "TugProcessVtable", &g_TugProcessVtableAddr },
            { "TugFriendVtable", &g_TugFriendVtableAddr },
            { "TugEnemyVtable", &g_TugEnemyVtableAddr },
            { "AiMissionProcessDoneTest", &g_DoneTestAddr },
            { "GameObjectHandleGetObj", &g_GetObjAddr },
        };
        if (!HookEngine::BindEngineRows("Tug piloted pickup", rows))
        {
            Log(L"[TUGPILOT] Engine rows did not bind; feature unavailable\n");
            return;
        }
        if (g_TugGetCommandSlotAddr != g_TugVtableAddr + kGetCommandSlot * sizeof(void*) ||
            !VtableTypeNameMatches(g_TugVtableAddr, ".?AVTug@@") ||
            !VtableTypeNameMatches(g_TugPickupVtableAddr, ".?AVTugPickup@@") ||
            !VtableTypeNameMatches(g_TugProcessVtableAddr, ".?AVTugProcess@@") ||
            !VtableTypeNameMatches(g_TugFriendVtableAddr, ".?AVTugFriend@@") ||
            !VtableTypeNameMatches(g_TugEnemyVtableAddr, ".?AVTugEnemy@@"))
        {
            Log(L"[TUGPILOT] Vtable RTTI or slot mismatch; not installed\n");
            return;
        }
        const uintptr_t doNearSlot = g_TugPickupVtableAddr + kDoNearSlot * sizeof(void*);
        if (!SlotIsStock(L"Tug::GetCommand", g_TugGetCommandSlotAddr, g_TugGetCommandAddr) ||
            !SlotIsStock(L"TugPickup::DoNear", doNearSlot, g_TugPickupDoNearAddr))
            return;
        g_StockGetCommand = reinterpret_cast<FnGetCommand>(static_cast<uintptr_t>(g_TugGetCommandAddr));

        // The offer goes in last. Until g_Enabled is set, and for good if a
        // write is refused, every hook already in place only runs stock.
        const bool ok = WriteDoneTest() &&
                        RedirectCallTarget(g_LoadCargoCallAddr, g_LoadCargoAddr,
                                           reinterpret_cast<uintptr_t>(&LoadCargoHook)) &&
                        WritePointerValue(doNearSlot, reinterpret_cast<void*>(&TugPickupDoNearHook)) &&
                        WritePointerValue(g_TugGetCommandSlotAddr, reinterpret_cast<void*>(&TugGetCommandHook));
        g_Enabled = ok;
        Log(L"[TUGPILOT] %hs (single player only)\n",
            ok ? "Offer, pickup, load and AI hold hooked" : "A write was refused; feature off");
    }
}
