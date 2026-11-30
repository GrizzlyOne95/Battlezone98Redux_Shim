// machinegun_cannon_params.cpp
// BZR Open Shim - MachineGun cannon parameters: a machinegun ODF that sets
// shotAlternate = 1 (with more than one weapon in the group), salvoCount > 1,
// or a non-zero shotVariance or shotPitch fires through Cannon::Simulate's firing logic, and keeps
// the machinegun's looping fire sound.
//
// Stock (GOG 2.2.301): MachineGun : Cannon (the MachineGun ctor 0x0050B8D0
// chains the Cannon ctor 0x0048EDA0), and MachineGunClass : CannonClass, so
// a machinegun weapon already carries every Cannon field: shotAlternate
// (class +0x78), salvoCount/salvoDelay (class +0x84/+0x88), shotVariance/
// shotPitch (class +0x8C/+0x90; MachineGunClass ctor 0x0050BFD0 chains the
// Cannon ODF load 0x0048F940), the Regroup slot
// index/count (weapon +0xB4/+0xB8) and the cycle time (weapon +0xCC, set by
// the Cannon ctor). MachineGun::Simulate (0x0050B960) ignores them: it fires
// every hardpoint each shotDelay, with a looping sound (flags 0x1001) held in
// weapon +0xE0 while the trigger is down. Cannon::Simulate (0x0048EFE0)
// honours them and plays a one-shot sound (flags 0x1000) per salvo.
//
// Hook: MachineGun vtable (0x0087D4D0) slot 6 (+0x18, Simulate). When the
// rule in include/machinegun_cannon_params_policy.h says so, the wrapper
//   1. parks the shot timer (weapon +0xC0) at -1e9 and runs the stock
//      MachineGun::Simulate, which then only starts/stops the loop sound
//      (its fire loop needs timer > 0) and clears the trigger byte;
//   2. restores the timer and the trigger byte (+0xD8);
//   3. runs Cannon::Simulate with the class fire-sound name (class +0x58)
//      blanked for the call while the loop (weapon +0xE0) plays, so no
//      one-shot plays over it. With the trigger up the loop has stopped, so
//      the rest of a salvo plays Cannon's one-shot per shot instead of
//      firing silently.
// Every save is restored in a __finally, so a fault inside either call
// cannot leave the class sound blanked or the timer parked.
// Otherwise the stock MachineGun::Simulate runs untouched. The aim gate
// 0x00611840 both functions call is a pure check, so running it twice per
// tick is harmless. Single player only; multiplayer runs stock.
//
// Limits: Cannon::Simulate advances at most one alternate slot per tick (as
// stock cannons do), and the 'gtec' muzzle flash MachineGun::Simulate adds
// for the gtechno sound is not drawn on the cannon path.
//
// Kill switch: OPENSHIM_DISABLE_MG_CANNON_PARAMS=1.
// Evidence and live checklist: Docs/MACHINEGUN_CANNON_PARAMS.md.

#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "com_vtable_patch.h"
#include "hook_engine.h"
#include "machinegun_cannon_params_policy.h"
#include "patcher.h"
#include "shim_log.h"

#include <windows.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            namespace Policy = MachineGunCannonParamsPolicy;

            constexpr size_t kSimulateSlot = 6;

            // Weapon fields (GOG 2.2.301; see the header comment).
            constexpr size_t kWeaponClass = 0x08;
            constexpr size_t kWeaponGroupCount = 0xB8;
            constexpr size_t kWeaponShotTimer = 0xC0;
            constexpr size_t kWeaponCycleTime = 0xCC;
            constexpr size_t kWeaponTrigger = 0xD8;
            constexpr size_t kWeaponLoopSound = 0xE0;

            // WeaponClass fields.
            constexpr size_t kClassFireSound = 0x58;
            constexpr size_t kClassShotAlternate = 0x78;
            constexpr size_t kClassSalvoCount = 0x84;
            constexpr size_t kClassShotVariance = 0x8C;
            constexpr size_t kClassShotPitch = 0x90;

            constexpr float kParkedTimer = -1.0e9f;

            using FnSimulate = void(__thiscall*)(void* self, float dt);

            bool g_Installed = false;
            uint32_t g_MachineGunVtable = 0;
            uint32_t g_CannonSimulate = 0;
            void* g_SimulateNext = nullptr;
            volatile long g_LogBudget = 8;

            void LogBudgeted(const wchar_t* fmt, ...)
            {
                if (InterlockedDecrement(&g_LogBudget) < 0)
                    return;
                wchar_t line[256] = {};
                va_list args;
                va_start(args, fmt);
                _vsnwprintf_s(line, _countof(line), _TRUNCATE, fmt, args);
                va_end(args);
                Log(L"%ls", line);
            }

            // Reads what the rule needs. False when a read faults.
            bool ReadState(const uint8_t* weapon, uint8_t*& cls, bool& alternate, int& groupCount,
                           int& salvoCount, float& cycle, float& variance, float& pitch)
            {
                __try
                {
                    cls = *reinterpret_cast<uint8_t* const*>(weapon + kWeaponClass);
                    if (!cls)
                        return false;
                    alternate = cls[kClassShotAlternate] != 0;
                    salvoCount = *reinterpret_cast<const int*>(cls + kClassSalvoCount);
                    variance = *reinterpret_cast<const float*>(cls + kClassShotVariance);
                    pitch = *reinterpret_cast<const float*>(cls + kClassShotPitch);
                    groupCount = *reinterpret_cast<const int*>(weapon + kWeaponGroupCount);
                    cycle = *reinterpret_cast<const float*>(weapon + kWeaponCycleTime);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
                return true;
            }

            // Logs one line per weapon class (ODF) that switches path, so a live
            // run shows which ODFs opted in. Sim thread only.
            void NoteCannonPath(const uint8_t* weapon, const uint8_t* cls, bool alternate, int groupCount,
                                int salvoCount, float variance, float pitch)
            {
                static const void* s_Seen[8] = {};
                static size_t s_SeenCount = 0;
                for (size_t i = 0; i < s_SeenCount; ++i)
                    if (s_Seen[i] == cls)
                        return;
                if (s_SeenCount >= _countof(s_Seen))
                    return;
                s_Seen[s_SeenCount++] = cls;
                LogBudgeted(L"[MG_CANNON] weapon %p fires as a cannon (shotAlternate %d, group %d, salvoCount %d, "
                            L"shotVariance %.4f, shotPitch %.4f)\n",
                            weapon, alternate ? 1 : 0, groupCount, salvoCount, variance, pitch);
            }

            // MachineGun vtable slot 6 (thiscall this, float dt; RET 4).
            // __fastcall gives the same contract: ecx = this, edx unused.
            void __fastcall SimulateHook(void* self, void* /*edx*/, float dt)
            {
                const FnSimulate stock = reinterpret_cast<FnSimulate>(g_SimulateNext);
                uint8_t* const weapon = static_cast<uint8_t*>(self);
                uint8_t* cls = nullptr;
                bool alternate = false;
                int groupCount = 0;
                int salvoCount = 0;
                float cycle = 0.0f;
                float variance = 0.0f;
                float pitch = 0.0f;
                if (!weapon || !ReadState(weapon, cls, alternate, groupCount, salvoCount, cycle, variance, pitch) ||
                    !Policy::UseCannonPath(IsSinglePlayerSession(), alternate, groupCount, salvoCount, cycle,
                                           variance, pitch))
                {
                    stock(self, dt);
                    return;
                }
                NoteCannonPath(weapon, cls, alternate, groupCount, salvoCount, variance, pitch);

                float& timer = *reinterpret_cast<float*>(weapon + kWeaponShotTimer);
                uint8_t& trigger = weapon[kWeaponTrigger];
                char& soundLead = reinterpret_cast<char&>(cls[kClassFireSound]);

                // 1-2: loop sound only, then put the firing state back.
                const float savedTimer = timer;
                const uint8_t savedTrigger = trigger;
                timer = kParkedTimer;
                __try
                {
                    stock(self, dt);
                }
                __finally
                {
                    timer = savedTimer;
                    trigger = savedTrigger;
                }

                // 3: Cannon firing. While the loop plays, its one-shot is
                // blanked; the sim is single-threaded and the sound helper
                // copies the name, so blanking the shared class byte for the
                // call is invisible to other weapons of the class. With the
                // loop stopped (trigger up, salvo tail) the one-shot plays.
                const bool loopPlaying = *reinterpret_cast<const uint32_t*>(weapon + kWeaponLoopSound) != 0;
                const char savedLead = soundLead;
                if (loopPlaying)
                    soundLead = '\0';
                __try
                {
                    reinterpret_cast<FnSimulate>(static_cast<uintptr_t>(g_CannonSimulate))(self, dt);
                }
                __finally
                {
                    soundLead = savedLead;
                }
            }

            bool InThisModule(const void* address)
            {
                HMODULE owner = nullptr;
                HMODULE self = nullptr;
                const DWORD flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
                if (!address ||
                    !GetModuleHandleExW(flags, static_cast<LPCWSTR>(address), &owner) ||
                    !GetModuleHandleExW(flags, reinterpret_cast<LPCWSTR>(&InThisModule), &self))
                    return false;
                return owner == self;
            }
        }

        void InstallMachineGunCannonParamsIfPossible()
        {
            if (g_Installed)
                return;
            if (EnvFlagEnabled("OPENSHIM_DISABLE_MG_CANNON_PARAMS"))
            {
                Log(L"[MG_CANNON] disabled by environment\n");
                return;
            }
            uint32_t simulateAddr = 0;
            const HookEngine::EngineRow rows[] = {
                { "MachineGunVtable", &g_MachineGunVtable },
                { "MachineGunSimulate", &simulateAddr },
                { "CannonSimulate", &g_CannonSimulate },
            };
            if (!HookEngine::BindEngineRows("MachineGun cannon params", rows))
                return;
            if (!VtableTypeNameMatches(g_MachineGunVtable, ".?AVMachineGun@@"))
            {
                Log(L"[MG_CANNON] vtable 0x%08X is not MachineGun's; not installed\n", g_MachineGunVtable);
                return;
            }
            const uintptr_t slot = g_MachineGunVtable + kSimulateSlot * sizeof(void*);
            void* current = nullptr;
            __try
            {
                current = *reinterpret_cast<void**>(slot);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                current = nullptr;
            }
            // Chain onto another OpenShim wrapper if one got there first;
            // anything else fails closed.
            if (current != reinterpret_cast<void*>(static_cast<uintptr_t>(simulateAddr)) && !InThisModule(current))
            {
                Log(L"[MG_CANNON] Simulate slot 0x%08X holds 0x%08X, neither 0x%08X nor an OpenShim wrapper; "
                    L"not installed\n",
                    static_cast<uint32_t>(slot), static_cast<uint32_t>(reinterpret_cast<uintptr_t>(current)),
                    simulateAddr);
                return;
            }
            void* vtableHolder = &g_MachineGunVtable;
            const ComVtablePatch::Result patched = ComVtablePatch::PatchEntry(
                vtableHolder, kSimulateSlot, reinterpret_cast<void*>(&SimulateHook), g_SimulateNext,
                ComVtablePatch::OnForeignWrapper::Refuse);
            if (!ComVtablePatch::Succeeded(patched) || !g_SimulateNext)
            {
                Log(L"[MG_CANNON] Simulate slot 0x%08X not patched (%d); not installed\n",
                    static_cast<uint32_t>(slot), static_cast<int>(patched));
                return;
            }
            g_Installed = true;
            Log(L"[MG_CANNON] installed (machinegun ODFs with shotAlternate, salvoCount > 1, shotVariance or "
                L"shotPitch fire through Cannon::Simulate with the loop sound; single player only)\n");
        }
    }
}
