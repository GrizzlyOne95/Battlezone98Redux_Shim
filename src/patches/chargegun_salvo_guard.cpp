// chargegun_salvo_guard.cpp
// BZR Open Shim - ChargeGun (MAG cannon) null-ordnance salvo crash guard.
//
// Stock (GOG 2.2.301): the ChargeGunClass loader 0x00490980 builds a stage
// array (0x2C bytes a stage: +0x04 salvoCount, +0x08 salvoDelay, +0x20
// ordnance class, +0x28 cost). A stage whose ordNameN is NULL, missing or
// unresolvable keeps ordnance 0, and salvoCountN defaults to 1.
// ChargeGun::Simulate 0x0048FEC0 seeds the pending salvo count (weapon
// +0xF0) from the current stage on release (FUN_0048fec0.c line 173). On the
// next tick its fire loop reads the ammo cost from the current ordnance
// (weapon +0x0C) before its null check (line 265, then 266), so a stage with
// salvoCountN >= 1 and no ordnance reads address 0x4C and the game crashes.
// Stock MAG ODFs give their empty first stage salvoCount1 = 0, so none of
// them reaches it; a custom ODF can.
//
// Hook: ChargeGun vtable 0x00876FA8 slot 6 (Simulate). Before stock runs, a
// pending salvo with no ordnance is cancelled the way stock ends a salvo
// (lines 348-356): back to the first stage, its ordnance and cost, clock 0;
// the trigger/salvo-start byte +0xD8 is cleared too. Release on such a stage
// then fires nothing, as an empty stock stage does. Everything else runs
// stock. On in every session type: it only replaces a crash.
//
// Kill switch: OPENSHIM_DISABLE_CHARGEGUN_SALVO_GUARD=1.

#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "com_vtable_patch.h"
#include "hook_engine.h"
#include "patcher.h"
#include "shim_log.h"

#include <windows.h>
#include <cstdint>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            constexpr size_t kSimulateSlot = 6;
            constexpr size_t kStageSize = 0x2C;
            constexpr int kMaxLogs = 8;

            using FnSimulate = void(__thiscall*)(void* self, float dt);

            bool g_Installed = false;
            uint32_t g_ChargeGunVtable = 0;
            void* g_SimulateNext = nullptr;
            volatile LONG g_Logs = 0;

            // True when a salvo is pending on a stage without ordnance; the
            // weapon is then reset as stock resets it after a finished salvo.
            bool CancelEmptySalvo(uint8_t* weapon)
            {
                __try
                {
                    int32_t& pending = *reinterpret_cast<int32_t*>(weapon + 0xF0);
                    if (pending < 1 || *reinterpret_cast<uint32_t*>(weapon + 0x0C) != 0)
                        return false;
                    const int32_t count = pending;
                    uint8_t* const first = *reinterpret_cast<uint8_t**>(weapon + 0xE8);
                    if (!first)
                        return false;
                    *reinterpret_cast<uint8_t**>(weapon + 0xE4) = first;
                    *reinterpret_cast<uint32_t*>(weapon + 0x0C) = *reinterpret_cast<uint32_t*>(first + 0x20);
                    int32_t cost = *reinterpret_cast<int32_t*>(first + 0x28);
                    if (*reinterpret_cast<float*>(first + 0x08) == 0.0f)
                        cost *= *reinterpret_cast<int32_t*>(first + 0x04);
                    *reinterpret_cast<int32_t*>(weapon + 0xB0) = cost;
                    *reinterpret_cast<float*>(weapon + 0xC0) = 0.0f;
                    *(weapon + 0xD8) = 0;
                    pending = 0;
                    if (InterlockedIncrement(&g_Logs) <= kMaxLogs)
                        Log(L"[CHARGEGUN] weapon 0x%08X class 0x%08X: salvo of %d with no ordnance cancelled "
                            L"(ODF stage has salvoCountN >= 1 but no valid ordNameN; stock would crash)\n",
                            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(weapon)),
                            *reinterpret_cast<uint32_t*>(weapon + 0x08), count);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            // ChargeGun vtable slot 6 (thiscall this, float dt; RET 4).
            void __fastcall SimulateHook(void* self, void* /*edx*/, float dt)
            {
                if (self)
                    CancelEmptySalvo(static_cast<uint8_t*>(self));
                reinterpret_cast<FnSimulate>(g_SimulateNext)(self, dt);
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

        void InstallChargeGunSalvoGuardIfPossible()
        {
            if (g_Installed)
                return;
            if (EnvFlagEnabled("OPENSHIM_DISABLE_CHARGEGUN_SALVO_GUARD"))
            {
                Log(L"[CHARGEGUN] salvo guard disabled by environment\n");
                return;
            }
            uint32_t simulateAddr = 0;
            const HookEngine::EngineRow rows[] = {
                { "ChargeGunVtable", &g_ChargeGunVtable },
                { "ChargeGunSimulate", &simulateAddr },
            };
            if (!HookEngine::BindEngineRows("ChargeGun salvo guard", rows))
                return;
            if (!VtableTypeNameMatches(g_ChargeGunVtable, ".?AVChargeGun@@"))
            {
                Log(L"[CHARGEGUN] vtable 0x%08X is not ChargeGun's; not installed\n", g_ChargeGunVtable);
                return;
            }
            const uintptr_t slot = g_ChargeGunVtable + kSimulateSlot * sizeof(void*);
            void* current = nullptr;
            __try
            {
                current = *reinterpret_cast<void**>(slot);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                current = nullptr;
            }
            if (current != reinterpret_cast<void*>(static_cast<uintptr_t>(simulateAddr)) && !InThisModule(current))
            {
                Log(L"[CHARGEGUN] Simulate slot 0x%08X holds 0x%08X, neither 0x%08X nor an OpenShim wrapper; "
                    L"not installed\n",
                    static_cast<uint32_t>(slot), static_cast<uint32_t>(reinterpret_cast<uintptr_t>(current)),
                    simulateAddr);
                return;
            }
            void* vtableHolder = &g_ChargeGunVtable;
            const ComVtablePatch::Result patched = ComVtablePatch::PatchEntry(
                vtableHolder, kSimulateSlot, reinterpret_cast<void*>(&SimulateHook), g_SimulateNext,
                ComVtablePatch::OnForeignWrapper::Refuse);
            if (!ComVtablePatch::Succeeded(patched) || !g_SimulateNext)
            {
                Log(L"[CHARGEGUN] Simulate slot 0x%08X not patched (%d); not installed\n",
                    static_cast<uint32_t>(slot), static_cast<int>(patched));
                return;
            }
            g_Installed = true;
            Log(L"[CHARGEGUN] salvo guard installed (a charge stage with salvoCountN >= 1 and no ordnance "
                L"fires nothing instead of crashing)\n");
        }
    }
}
