// powerup_ai_name.cpp -- [Fixes] ArmoryPowerupTargeting.
//
// AiProcess::Attach gives an object the AI named by its class's aiName when its
// team is 0 or the local player's, and aiName2 otherwise. Stock powerups have no
// aiName2, so one launched by an Armory on any other team, allied or not, gets
// no PowerUpProcess. Nothing steers it and it lands short: measured 84 m short
// of a target 200 m away, against 0 m for the player's own Armory.
//
// The aiName2 branch is replaced in place by a call that picks the name:
// aiName for a powerup without an aiName2, aiName2 for everything else.
//
// Only the machine that creates the object attaches an AI, so peers cannot
// disagree about one powerup. It still changes play, so in a network game it
// needs the mission opt-in or MpGateLiftActive().

#include "powerup_ai_name.h"

#include "bzr_hooks_internal.h"
#include "hook_engine.h"
#include "os_version_handshake.h"
#include "shim_log.h"

#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            constexpr const char* kComponent = "PUPAI";

            bool g_ConfigRead = false;
            bool g_IniEnabled = false;
            bool g_Installed = false;
            std::atomic<bool> g_MissionAllowsNetwork{ false };
            volatile long g_Logs = 0;

            const char* __cdecl PickAiName(const uint8_t* cls)
            {
                const bool active =
                    IsSinglePlayerSession()
                        ? g_IniEnabled
                        : g_MissionAllowsNetwork.load(std::memory_order_acquire) ||
                              (g_IniEnabled && OsVersionHandshake::MpGateLiftActive());
                const char* name = PowerupAiName::Pick(cls, active);
                if (name == PowerupAiName::AiName(cls) && InterlockedIncrement(&g_Logs) <= 3)
                    LogShimA(LogLevel::Info, kComponent, "powerup of another team gets its aiName \"%.31s\"", name);
                return name;
            }

            void Install()
            {
                uint32_t site = 0;
                const HookEngine::EngineRow rows[] = { { "AiProcessAttachEnemyName", &site } };
                if (!HookEngine::BindEngineRows("ArmoryPowerupTargeting", rows))
                    return;
                uint8_t code[PowerupAiName::kSiteLength] = {};
                PowerupAiName::EncodeSite(site, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&PickAiName)), code);
                g_Installed = HookEngine::WriteMemory(site, code, sizeof(code));
            }
        }

        bool SetPowerupAiNameNetworkAllowed(bool allowed)
        {
            g_MissionAllowsNetwork.store(allowed, std::memory_order_release);
            LogShimA(LogLevel::Info, kComponent, "network-game opt-in %s by the mission", allowed ? "set" : "cleared");
            return !allowed || g_Installed;
        }

        void ResetPowerupAiNameMission()
        {
            g_MissionAllowsNetwork.store(false, std::memory_order_release);
        }

        void InitializePowerupAiNameConfig()
        {
            if (g_ConfigRead)
                return;
            g_ConfigRead = true;
            bool cfg = true;
            g_IniEnabled = !TryGetUserConfigBool(kUserConfigFixesSection, "ArmoryPowerupTargeting", cfg) || cfg;
            // Installed even when the key is off: a mission opt-in overrides it.
            if (!EnvFlagEnabled("OPENSHIM_DISABLE_ARMORY_POWERUP_TARGETING"))
                Install();
            LogShimA(LogLevel::Info, kComponent, "Armory powerup targeting %s, single player %s",
                     g_Installed ? "installed" : "not installed", g_IniEnabled ? "on" : "off");
        }
    }
}
