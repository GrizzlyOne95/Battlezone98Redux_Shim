// follow_task_weapon_guard.cpp -- FollowTask fire block null-weapon guard (#1648).
//
// Stock defect: FollowTask::DoState's close-follow fire block reads the
// task's cached weapon (UnitTask+0xB4) and its class (+8) with no null check.
// UnitTask::Execute rebuilds that pointer from the craft's weapon mask, so it
// is null when the craft has weapons but none in its mask slots: SetWeaponMask
// excluding every weapon, GiveWeapon(h, nil, slot), or a modded ODF. The
// carrier test just before only checks enabled bits, so the block reaches the
// read and the game crashes (exe+0xD3E7C).
//
// Mechanism (GOG Redux 2.2.301, row FollowTaskFireWeaponRead in
// scripts/patches.json):
//   site+0x00  8B 4D EC              mov ecx,[ebp-14h]      ; the task
//   site+0x03  8B 91 B4 00 00 00     mov edx,[ecx+0B4h]     ; weapon
//   site+0x09  8B 42 08              mov eax,[edx+8]        ; crash
//   site+0x0C  81 78 0C 'DISP'       cmp [eax+0Ch],'DISP'
//   site+0x13  0F 84 rel32           jz skip                ; skip = end of block
// The first 12 bytes become jmp WeaponReadThunk + 7 NOPs. The thunk repeats
// them and, when the weapon or its class is null, takes the block's own
// "no fire" exit (the jz target, read from the guarded rel32). Nothing jumps
// into the replaced bytes; the skip target reloads ecx itself and eax/edx/flags
// are dead there, which is what the stock carrier and 'DISP' exits rely on.
//
// Only an otherwise-crashing case changes, so it runs everywhere, MP included.

#include "follow_task_weapon_guard_install.h"

#include "bzr_options_ui.h"
#include "env_switch_table.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace FollowTaskWeapon
    {
        namespace
        {
            constexpr const char* kComponent = "FOLLOWWEAPON";
            constexpr uint32_t kPatchLength = 12;
            constexpr uint32_t kSkipRelOffset = 0x15; // rel32 of the 'DISP' jz
            constexpr uint32_t kSkipRelEnd = 0x19;

            std::atomic<bool> g_Done{ false };
            volatile long g_LogBudget = 8;
            uint32_t g_Resume = 0;
            uint32_t g_Skip = 0;

            void __cdecl NoteSkipped(void* task)
            {
                if (InterlockedDecrement(&g_LogBudget) >= 0)
                    LogShimA(LogLevel::Info, kComponent,
                             "follow task %p has no weapon in its mask slots; skipped its fire block", task);
            }

            __declspec(naked) void WeaponReadThunk()
            {
                __asm
                {
                    mov ecx, dword ptr [ebp - 0x14]
                    mov edx, dword ptr [ecx + 0xB4]
                    test edx, edx
                    jz no_weapon
                    mov eax, dword ptr [edx + 8]
                    test eax, eax
                    jz no_weapon
                    jmp dword ptr [g_Resume]
                no_weapon:
                    push ecx
                    call NoteSkipped
                    add esp, 4
                    jmp dword ptr [g_Skip]
                }
            }

            // Debug kill switch only (live A/B); there is no ini key.
            bool IsEnabled()
            {
                bool enabled = true;
                static const EnvSwitches::EnvSwitch rows[] = {
                    { &enabled, EnvSwitches::Kind::KillSwitch, "OPENSHIM_DISABLE_FOLLOW_TASK_WEAPON_GUARD",
                      "BZR_DISABLE_FOLLOW_TASK_WEAPON_GUARD" },
                };
                EnvSwitches::Apply(rows, EnvFlagEnabled);
                return enabled;
            }

            bool DoInstall()
            {
                uint32_t site = 0;
                const HookEngine::EngineRow rows[] = {
                    { "FollowTaskFireWeaponRead", &site },
                };
                if (!HookEngine::BindEngineRows("FollowTask weapon guard", rows))
                {
                    LogShimA(LogLevel::Warn, kComponent, "row failed its byte guard; leaving the stock fire block");
                    return false;
                }

                int32_t skipRel = 0;
                std::memcpy(&skipRel, reinterpret_cast<const void*>(static_cast<uintptr_t>(site + kSkipRelOffset)),
                            sizeof(skipRel));
                g_Skip = site + kSkipRelEnd + static_cast<uint32_t>(skipRel);
                g_Resume = site + kPatchLength;

                uint8_t jump[kPatchLength];
                std::memset(jump, 0x90, sizeof(jump));
                jump[0] = 0xE9;
                const int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&WeaponReadThunk) -
                                                         (static_cast<uintptr_t>(site) + 5));
                std::memcpy(jump + 1, &rel, sizeof(rel));
                if (!HookEngine::WriteMemory(site, jump, sizeof(jump)))
                {
                    LogShimA(LogLevel::Warn, kComponent, "site could not be written; leaving the stock fire block");
                    return false;
                }
                LogShimA(LogLevel::Info, kComponent, "installed: site=0x%08X resume=0x%08X skip=0x%08X", site,
                         g_Resume, g_Skip);
                return true;
            }
        }

        void InstallFollowTaskWeaponGuardIfPossible()
        {
            if (g_Done.exchange(true))
                return;
            if (!IsEnabled())
            {
                LogShimA(LogLevel::Info, kComponent, "disabled (OPENSHIM_DISABLE_FOLLOW_TASK_WEAPON_GUARD)");
                return;
            }
            DoInstall();
        }
    }
}
