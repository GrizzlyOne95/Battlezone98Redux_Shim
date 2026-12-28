// ai_order_guards.cpp
// BZR Open Shim - two stock crashes on an order or target that is incomplete.
// Both were caught in crash dumps by Psycho37089's OpenShim Extended
// (04a13379, 942c18f9); the causes below were read in the GOG 2.2.301 exe.
//
// 1. Turret attack. A turret in an attack group may follow a nearby turret of
//    the group (chosen in 0x005F81F0). In TurretAttack states 4 and 12 it asks
//    whether that one has started its own attack (0x005F8660), to break off and
//    do the same. The answer comes from the leader's AI process and that
//    process's current task, and neither is checked: a leader between two tasks
//    reads address 8 (0x005F86A2), one without a process reads address 0x38.
//    Such a leader is not attacking, so the guard gives the function's own
//    "no", and the turret keeps following.
//
// 2. Armory launch. The launch orders (AiCommand 10 to 14) aim at the second
//    point of the order's path. ArmoryProcess::ChangesState (0x00474B80) takes
//    them without looking for a path, and the next step reads through null
//    (0x0047458F). The guard clears a launch without a point and returns 0, so
//    the Armory goes on with what it was doing. It clears only the pending
//    order: stock drops a BUILD without a path by promoting it (0x004DBB40),
//    which frees the current order's path under the task still using it (#1056).
//    An order given with no place (SetCommand without a target) is such an
//    order; it can wait in the queue while the Armory builds, so a saved game
//    can carry it and crash some time after the load.
//
// Only cases that crash or read past the path change, so both run in network
// games too.
//
// Entry contracts (GOG Redux 2.2.301):
//   0x005F8660  thiscall, ecx = the task, no stack arguments, answer in al.
//   0x00474B80  thiscall, ecx = the process, one stack argument, ret 4, answer
//               in al.
// Both start with push ebp; mov ebp,esp; sub esp,imm8 (6 bytes, three whole
// instructions). Nothing branches into them.

#include "ai_order_guards_install.h"

#include "ai_order_guards_policy.h"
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
    namespace AiOrderGuards
    {
        namespace
        {
            constexpr const char* kComponent = "ORDERGUARD";

            constexpr uint8_t kTurretPrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10 };
            constexpr uint8_t kArmoryPrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08 };

            constexpr size_t kTaskTargetHandle = 0x14; // UnitTask
            constexpr size_t kObjectProcess = 0xFC;    // GameObject
            constexpr size_t kProcessTask = 0x38;      // UnitProcess: its current task
            constexpr size_t kArmoryCraft = 0x20;      // ArmoryProcess
            constexpr size_t kPendingWhere = 0xD4;     // GameObject: nextCmd.where, an AiPath*
            constexpr size_t kPathPointCount = 0x04;   // AiPath

            using FnGetObj = void*(__cdecl*)(uint32_t handle);
            using FnTargetCheck = bool(__thiscall*)(void* task);
            using FnChangesState = bool(__thiscall*)(void* process, uint32_t command);
            using FnSetCommand = void(__thiscall*)(void* object, uint32_t command);

            InlineDetour32 g_TurretDetour;
            InlineDetour32 g_ArmoryDetour;
            FnGetObj g_GetObj = nullptr;
            FnTargetCheck g_TargetCheck = nullptr;
            FnChangesState g_ChangesState = nullptr;
            FnSetCommand g_SetCommand = nullptr;

            std::atomic<bool> g_Done{ false };
            volatile long g_TurretLogs = 8;
            volatile long g_ArmoryLogs = 8;

            template <typename T>
            T Read(const void* base, size_t offset)
            {
                return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(base) + offset);
            }

            bool __fastcall TargetCheckDetour(void* task, void*)
            {
                // A leader that is gone (null) keeps the stock path.
                void* const target = g_GetObj(Read<uint32_t>(task, kTaskTargetHandle));
                if (target)
                {
                    void* const process = Read<void*>(target, kObjectProcess);
                    if (!process || !Read<void*>(process, kProcessTask))
                    {
                        if (InterlockedDecrement(&g_TurretLogs) >= 0)
                            LogShimA(LogLevel::Info, kComponent,
                                     "turret %p, followed by its attack group, has no AI task right now", target);
                        return false;
                    }
                }
                return g_TargetCheck(task);
            }

            bool __fastcall ArmoryChangesStateDetour(void* process, void*, uint32_t command)
            {
                if (IsArmoryLaunchOrder(command))
                {
                    void* const craft = Read<void*>(process, kArmoryCraft);
                    void* const path = Read<void*>(craft, kPendingWhere);
                    if (!HasLaunchPoint(path != nullptr, path ? Read<int32_t>(path, kPathPointCount) : 0))
                    {
                        g_SetCommand(craft, 0); // frees the pending path and clears the order
                        if (InterlockedDecrement(&g_ArmoryLogs) >= 0)
                            LogShimA(LogLevel::Info, kComponent,
                                     "Armory %p was told to launch (order %u) without a place; order dropped", craft,
                                     static_cast<unsigned>(command));
                        return false;
                    }
                }
                return g_ChangesState(process, command);
            }

            // Debug kill switch only (live A/B); there is no ini key.
            bool IsEnabled()
            {
                bool enabled = true;
                static const EnvSwitches::EnvSwitch rows[] = {
                    { &enabled, EnvSwitches::Kind::KillSwitch, "OPENSHIM_DISABLE_ORDER_GUARDS",
                      "BZR_DISABLE_ORDER_GUARDS" },
                };
                EnvSwitches::Apply(rows, EnvFlagEnabled);
                return enabled;
            }

            void InstallTurretGuard()
            {
                uint32_t check = 0, getObj = 0;
                const HookEngine::EngineRow rows[] = {
                    { "TurretAttackTargetTaskCheck", &check },
                    { "GameObjectHandleGetObj", &getObj },
                };
                if (!HookEngine::BindEngineRows("Turret attack target task guard", rows))
                    return;
                g_GetObj = reinterpret_cast<FnGetObj>(static_cast<uintptr_t>(getObj));
                const bool ok = InstallInlineDetour32(g_TurretDetour, check, reinterpret_cast<void*>(&TargetCheckDetour),
                                                      sizeof(kTurretPrologue), kTurretPrologue, sizeof(kTurretPrologue),
                                                      PublishTrampolineSlot(g_TargetCheck));
                LogShimA(ok ? LogLevel::Info : LogLevel::Warn, kComponent, "turret attack guard %s at 0x%08X",
                         ok ? "installed" : "NOT installed", check);
            }

            void InstallArmoryGuard()
            {
                uint32_t changes = 0, setCommand = 0;
                const HookEngine::EngineRow rows[] = {
                    { "ArmoryProcessChangesState", &changes },
                    { "GameObjectSetCommand", &setCommand },
                };
                if (!HookEngine::BindEngineRows("Armory launch order guard", rows))
                    return;
                g_SetCommand = reinterpret_cast<FnSetCommand>(static_cast<uintptr_t>(setCommand));
                const bool ok = InstallInlineDetour32(
                    g_ArmoryDetour, changes, reinterpret_cast<void*>(&ArmoryChangesStateDetour), sizeof(kArmoryPrologue),
                    kArmoryPrologue, sizeof(kArmoryPrologue), PublishTrampolineSlot(g_ChangesState));
                LogShimA(ok ? LogLevel::Info : LogLevel::Warn, kComponent, "Armory launch guard %s at 0x%08X",
                         ok ? "installed" : "NOT installed", changes);
            }
        }

        void InstallAiOrderGuardsIfPossible()
        {
            if (g_Done.exchange(true))
                return;
            if (!IsEnabled())
            {
                LogShimA(LogLevel::Info, kComponent, "disabled (OPENSHIM_DISABLE_ORDER_GUARDS)");
                return;
            }
            InstallTurretGuard();
            InstallArmoryGuard();
        }
    }
}
