// weapon_mine_height.cpp -- WeaponMine heightScale weights height (#1570).
//
// WeaponMine::Simulate (0x00612950, GOG Redux 2.2.301) picks the nearest craft
// by dx*dx + dy*dy + heightScale * dz*dz. y is height, so the stock Arc Mine
// (searchRadius 100, heightScale 2) reaches 100 m along x but 71 m along z.
// The site is the first load of that sum. The thunk swaps the y and z
// temporaries, which only this sum reads, giving
//   dx*dx + dz*dz + heightScale * dy*dy.
// No branch in the function lands on the site, no xmm register is live there,
// and eax/ecx/edx are reloaded before their next use.
//
// Single player only: in a network game the mine's owner picks the target, so
// a patched owner's mines would reach further than an unpatched player's.

#include "weapon_mine_height_install.h"

#include "bzr_hooks_internal.h"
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
    namespace WeaponMineHeight
    {
        namespace
        {
            constexpr const char* kComponent = "WEAPONMINE";
            constexpr uint32_t kSiteLength = 5; // movss xmm0,[ebp-0x1C]

            std::atomic<bool> g_Done{ false };
            uint32_t g_Resume = 0;

            // yz[0] = dy, yz[1] = dz
            void __cdecl SwapInSinglePlayer(float* yz)
            {
                if (!Hooks::IsSinglePlayerSession())
                    return;
                const float dy = yz[0];
                yz[0] = yz[1];
                yz[1] = dy;
            }

            __declspec(naked) void DistanceThunk()
            {
                __asm
                {
                    lea eax, [ebp - 0x18]
                    push eax
                    call SwapInSinglePlayer
                    add esp, 4
                    movss xmm0, dword ptr [ebp - 0x1C]
                    jmp dword ptr [g_Resume]
                }
            }

            bool IsEnabled()
            {
                bool enabled = true;
                static const EnvSwitches::EnvSwitch rows[] = {
                    { &enabled, EnvSwitches::Kind::KillSwitch, "OPENSHIM_DISABLE_WEAPON_MINE_HEIGHT",
                      "BZR_DISABLE_WEAPON_MINE_HEIGHT" },
                };
                EnvSwitches::Apply(rows, EnvFlagEnabled);
                return enabled;
            }
        }

        void InstallWeaponMineHeightIfPossible()
        {
            if (g_Done.exchange(true))
                return;
            if (!IsEnabled())
            {
                LogShimA(LogLevel::Info, kComponent, "disabled ([Fixes] WeaponMineHeight = 0)");
                return;
            }
            uint32_t site = 0;
            const HookEngine::EngineRow rows[] = { { "WeaponMineDistanceSum", &site } };
            if (!HookEngine::BindEngineRows("WeaponMine heightScale", rows))
            {
                LogShimA(LogLevel::Warn, kComponent, "distance site failed its byte guard; leaving stock");
                return;
            }
            g_Resume = site + kSiteLength;

            uint8_t patch[kSiteLength] = { 0xE9 };
            const int32_t rel =
                static_cast<int32_t>(reinterpret_cast<uintptr_t>(&DistanceThunk) - (site + kSiteLength));
            std::memcpy(patch + 1, &rel, sizeof(rel));
            const bool ok = HookEngine::WriteMemory(site, patch, sizeof(patch));
            LogShimA(ok ? LogLevel::Info : LogLevel::Warn, kComponent, "site 0x%08X %s (single player only)", site,
                     ok ? "installed" : "could not be written");
        }
    }
}
