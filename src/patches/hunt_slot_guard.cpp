// hunt_slot_guard.cpp
// BZR Open Shim - a hunting unit and a destroyed object in a team slot.
//
// Stock crash: HuntTask::Choose_Next_Spot (0x004F1A40) walks every team's 91
// slots and calls DistributedObject slot 3 (get position) on each visible
// candidate. A slot that still points at a destroyed object reaches the
// abstract DistributedObject vtable, whose slot 3 is _purecall: the process
// ends in __fastfail, which no handler contains. Caught in a long skirmish
// after a Daywrecker blast and first fixed by Psycho37089 in OpenShim Extended
// (e0a9e3df).
//
// Before the scan, slots holding such an object are cleared; the stock
// function then runs unchanged. All teams are cleared, also the ones this scan
// would skip: the object is already destroyed, so no reader of the slot can use
// it. A live object is never touched, so it runs in network games too.
//
// Entry contract (GOG Redux 2.2.301): thiscall, ecx = the task, one stack
// argument, ret 4. The detour replaces three whole instructions, and nothing
// branches into them:
//   55 / 8B EC / 81 EC F0 00 00 00   push ebp; mov ebp,esp; sub esp,0F0h

#include "hunt_slot_guard_install.h"

#include "hunt_slot_guard_policy.h"
#include "bzr_options_ui.h"
#include "env_switch_table.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <Windows.h>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace BZROpenShim
{
    namespace HuntSlotGuard
    {
        namespace
        {
            constexpr const char* kComponent = "HUNTGUARD";

            // The frame size is left to the engine row's guard (see GuardSkip).
            constexpr uint8_t kPrologue[] = { 0x55, 0x8B, 0xEC, 0x81, 0xEC, 0xCC, 0xCC, 0xCC, 0xCC };
            constexpr GuardSkip kFrameSize{ 5, 4 };

            constexpr size_t kTeamCount = 16;
            constexpr size_t kTeamSlots = 91;              // Team::teamSlot, at Team+0
            constexpr size_t kDistributedVtable = 0x18;    // GameObject: its DistributedObject part

            using FnChooseSpot = int(__thiscall*)(void* task, void* out);

            InlineDetour32 g_Detour;
            FnChooseSpot g_ChooseSpot = nullptr;
            void*** g_Teams = nullptr;
            uint32_t g_AbstractVtable = 0;

            std::atomic<bool> g_Done{ false };
            volatile long g_Logs = 8;

            // Slots of one team. Its own frame, so a slot that points at
            // unmapped memory ends only this team's walk.
            void ClearDeadSlots(size_t teamIndex)
            {
                __try
                {
                    void** const slots = g_Teams[teamIndex];
                    if (!slots)
                        return;
                    for (size_t i = 0; i < kTeamSlots; ++i)
                    {
                        void* const object = slots[i];
                        if (!object)
                            continue;
                        const uint32_t vtable =
                            *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(object) + kDistributedVtable);
                        if (!IsDeadTeamSlotObject(vtable, g_AbstractVtable))
                            continue;
                        slots[i] = nullptr;
                        if (InterlockedDecrement(&g_Logs) >= 0)
                            LogShimA(LogLevel::Info, kComponent,
                                     "team %u slot %u pointed at destroyed object %p; cleared before a hunting unit read it",
                                     static_cast<unsigned>(teamIndex), static_cast<unsigned>(i), object);
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }

            int __fastcall ChooseSpotDetour(void* task, void*, void* out)
            {
                for (size_t team = 0; team < kTeamCount; ++team)
                    ClearDeadSlots(team);
                return g_ChooseSpot(task, out);
            }

            // Debug kill switch only (live A/B); there is no ini key.
            bool IsEnabled()
            {
                bool enabled = true;
                static const EnvSwitches::EnvSwitch rows[] = {
                    { &enabled, EnvSwitches::Kind::KillSwitch, "OPENSHIM_DISABLE_HUNT_SLOT_GUARD",
                      "BZR_DISABLE_HUNT_SLOT_GUARD" },
                };
                EnvSwitches::Apply(rows, EnvFlagEnabled);
                return enabled;
            }

            void DoInstall()
            {
                uint32_t choose = 0, teams = 0, vtable = 0;
                const HookEngine::EngineRow rows[] = {
                    { "HuntTaskChooseNextSpot", &choose },
                    { "TeamPointerTable", &teams },
                    { "DistributedObjectAbstractVtable", &vtable },
                };
                if (!HookEngine::BindEngineRows("Hunt task dead slot guard", rows))
                    return;
                const auto* const slots = reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(vtable));
                if (!IsAbstractVtable({ vtable, slots[0], slots[1], slots[3] }))
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "0x%08X is not the abstract DistributedObject vtable; hunt task left stock", vtable);
                    return;
                }
                g_AbstractVtable = vtable;
                g_Teams = reinterpret_cast<void***>(static_cast<uintptr_t>(teams));
                const bool ok = InstallInlineDetour32(g_Detour, choose, reinterpret_cast<void*>(&ChooseSpotDetour),
                                                      sizeof(kPrologue), kPrologue, sizeof(kPrologue),
                                                      PublishTrampolineSlot(g_ChooseSpot), kFrameSize);
                LogShimA(ok ? LogLevel::Info : LogLevel::Warn, kComponent, "%s at 0x%08X",
                         ok ? "installed" : "NOT installed", choose);
            }
        }

        void InstallHuntSlotGuardIfPossible()
        {
            if (g_Done.exchange(true))
                return;
            if (!IsEnabled())
            {
                LogShimA(LogLevel::Info, kComponent, "disabled (OPENSHIM_DISABLE_HUNT_SLOT_GUARD)");
                return;
            }
            DoInstall();
        }
    }
}
