// script_crash_guards.cpp
// BZR Open Shim - stock null reads that a mission script or a bad ODF can
// reach. Each guard changes only the case that would have crashed; every other
// call goes to the stock code unchanged. Rules: script_crash_guard_policy.h.
//
//   1. Patrol on a team with no strategic AI (#1587).
//   2. An Armory holding a powerup whose weapon class is unknown (#1589). The
//      load-time half of that bug is the BYTES patch "Unknown Weapon Powerup
//      Name Guard" in patches.h.
//   3. SetAIControl switching a team on after the mission has started (#1591).
#include "script_crash_guards.h"
#include "script_crash_guard_policy.h"
#include "bzr_hooks_internal.h"
#include "hook_engine.h"
#include "patcher.h"
#include "shim_log.h"
#include <Windows.h>
#include <cstring>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            constexpr char kPatrolName[] = "Patrol Missing AI Guard";
            constexpr char kArmoryName[] = "Unknown Weapon Armory Guard";
            constexpr char kSetAiName[] = "Late SetAIControl Guard";
            constexpr long kMaxLogs = 8;

            using FnPatrolNewSpot = int(__thiscall*)(void* task);
            using FnSetAiControl = void(__cdecl*)(int team, int enable);
            using FnGetTeam = int(__thiscall*)(void* self);

            FnPatrolNewSpot g_PatrolNewSpot = nullptr;
            FnSetAiControl g_SetAiControl = nullptr;
            void* g_ArmoryGetCarrier = nullptr;
            uint32_t g_AiTeamTable = 0; // address of the pointer to the 16 team records
            uint32_t g_AiRunning = 0;   // address of the "strategic AI is running" int
            volatile long g_PatrolLogs = 0;
            volatile long g_SetAiLogs = 0;

            template <typename T>
            T& Field(void* base, size_t offset)
            {
                return *reinterpret_cast<T*>(static_cast<uint8_t*>(base) + offset);
            }

            // Null outside a running mission. The engine frees the records when a
            // mission ends but leaves the pointer behind.
            void** TeamRecords()
            {
                if (*reinterpret_cast<const int*>(static_cast<uintptr_t>(g_AiRunning)) == 0)
                    return nullptr;
                return *reinterpret_cast<void***>(static_cast<uintptr_t>(g_AiTeamTable));
            }

            bool TeamHasAi(int team)
            {
                void** records = TeamRecords();
                return records && team >= 0 && team < ScriptCrashGuardPolicy::kTeamCount && records[team];
            }

            int TaskTeam(void* task)
            {
                // The same virtual call the stock patrol code makes.
                void* craft = Field<void*>(task, 0x150);
                void* self = static_cast<uint8_t*>(craft) + 0x18;
                return (*static_cast<FnGetTeam**>(self))[1](self);
            }

            // Replaces PatrolTask's "pick a new spot" call, made when the path
            // has been driven. 1 = carry on, 0 = stock drops the order.
            int __fastcall PatrolNewSpotGuard(void* task, void*)
            {
                const int team = TaskTeam(task);
                if (TeamHasAi(team))
                    return g_PatrolNewSpot(task);

                void* path = Field<void*>(task, 0x134);
                const int count = path ? Field<int>(path, 4) : 0;
                const float* points = path ? Field<const float*>(path, 8) : nullptr;
                const bool restart = ScriptCrashGuardPolicy::PatrolPathCanRestart(points, count);
                if (InterlockedIncrement(&g_PatrolLogs) <= kMaxLogs)
                    Log(L"[PATROLGUARD] team %d has no strategic AI; %s (path points=%d)\n", team,
                        restart ? L"the patrol drives its own path again" : L"the patrol order ends",
                        count);
                if (!restart)
                    return 0;

                // What stock does at the end of a looping path: aim at point 0.
                // State 2 (drive), not 1, which would pick the nearest point,
                // the one just reached.
                Field<int>(task, 0x138) = 0;
                Field<float>(task, 0x28) = points[0];
                Field<float>(task, 0x2C) = 0.0f;
                Field<float>(task, 0x30) = points[1];
                Field<int>(task, 0x0C) = 2;
                Field<int>(task, 0x08) = 1;
                return 1;
            }

            // Replaces the Armory target check's first GetCarrier(target) call
            // (thiscall, so ecx is kept). The caller's [ebp-4] is the selected powerup's class and
            // +0x170 its weapon class, which the caller reads unchecked a few
            // instructions later. "No carrier" makes it answer "not a target".
            __declspec(naked) void ArmoryCarrierGuard()
            {
                __asm
                {
                    mov eax, [ebp - 4]
                    test eax, eax
                    jz stock
                    cmp dword ptr [eax + 0x170], 0
                    jne stock
                    xor eax, eax
                    ret
                stock:
                    jmp dword ptr [g_ArmoryGetCarrier]
                }
            }

            // Replaces the call inside the Lua binding only; the engine's own
            // calls and OpenShim's skirmish code do not pass through here.
            void __cdecl SetAiControlGuard(int team, int enable)
            {
                using namespace ScriptCrashGuardPolicy;
                const bool on = (enable & 0xFF) != 0;
                const AiControlCall verdict =
                    JudgeSetAiControl(team, on, TeamRecords() != nullptr, TeamHasAi(team));
                if (verdict == AiControlCall::Pass)
                {
                    g_SetAiControl(team, enable);
                    return;
                }
                if (InterlockedIncrement(&g_SetAiLogs) <= kMaxLogs)
                    Log(verdict == AiControlCall::RefuseTeam
                            ? L"[SETAICONTROL] ignored: team %d does not exist\n"
                            : L"[SETAICONTROL] ignored: SetAIControl(%d, true) after the mission started; "
                              L"call it while the script loads\n",
                        team);
            }
        }

        bool IsScriptCrashGuardPatchName(const char* name)
        {
            return std::strcmp(name, kPatrolName) == 0 || std::strcmp(name, kArmoryName) == 0 ||
                   std::strcmp(name, kSetAiName) == 0;
        }

        uint32_t PrepareScriptCrashGuard(const char* name, uint32_t site, void* originalTarget)
        {
            const bool armory = std::strcmp(name, kArmoryName) == 0;
            const bool patrol = std::strcmp(name, kPatrolName) == 0;
            if (!armory)
            {
                g_AiTeamTable = HookEngine::EngineAddress("AiTeamTable");
                g_AiRunning = HookEngine::EngineAddress("AiRunningFlag");
            }
            if (!originalTarget || (!armory && (g_AiTeamTable == 0 || g_AiRunning == 0)))
            {
                Log(L"[CRASHGUARD] %hs not installed site=0x%08X original=%p aiTeamTable=0x%08X; leaving stock call\n",
                    name, site, originalTarget, g_AiTeamTable);
                return 0;
            }
            void* detour = nullptr;
            if (armory)
            {
                g_ArmoryGetCarrier = originalTarget;
                detour = reinterpret_cast<void*>(ArmoryCarrierGuard);
            }
            else if (patrol)
            {
                g_PatrolNewSpot = reinterpret_cast<FnPatrolNewSpot>(originalTarget);
                detour = reinterpret_cast<void*>(PatrolNewSpotGuard);
            }
            else
            {
                g_SetAiControl = reinterpret_cast<FnSetAiControl>(originalTarget);
                detour = reinterpret_cast<void*>(SetAiControlGuard);
            }
            return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(detour));
        }
    }
}
