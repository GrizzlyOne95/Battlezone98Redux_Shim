// team_regen.cpp
// BZR Open Shim - [Gameplay] PilotRegen and ScrapRegen (single player only).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Ported from OpenShim-Extended (psycho37089/OpenShim-Extended). Both
// switches ship off and stand down in any network game: the writes are
// simulation state no peer mirrors.
//
// Engine facts (GOG Redux 2.2.301):
//   Team (Team* [16] at row TeamPointerTable):
//     +0x16C  scrap, stored XOR 0x33333333 (coop_production_sharing.cpp
//             TeamResources)
//     +0x170  scrap cap
//     +0x174  pilots
//     +0x178  pilot cap (the engine derives it from the recycler and the
//             barracks count)
//   Team::AddPilot's positive path is a clamped add, so the pilot credit here
//   is a clamped write. Scrap goes through Team::AddScrap (via the co-op
//   resource module's detour, which runs stock in single player and keeps the
//   AI credit ledger informed); a direct clamped write is the fallback when
//   that detour is not installed.
//   GameObject +0xF8 class, +0x174 team number; class +0x13C/+0x140 is the
//   team slot range (barracks 75-79), class +0x18 the class label.
//
// Differences from the fork:
//   * Barracks are counted by their class slot range (75-79), not by an ODF
//     name containing "barr", so renamed mod barracks count and other ODFs do
//     not.
//   * Every Team field access is guarded (HookEngine::ReadMemory/WriteMemory).
//   * Accumulators reset on the session events, not on a table address that
//     never changes.
//   * Time is game time (GetGameTime), not wall time: nothing accrues while
//     the game is paused, and the rate follows game speed.
//   * The speed and range dials are ini-only; the Options page has the two
//     switches.
//
// A geyser counts as "in use" by a team while one of that team's recyclers,
// factories or armories stands within ScrapRegenGeyserRadius of it. That is
// an estimate: the engine keeps no per-geyser owner. Scavengers are untouched.

#include "team_regen.h"

#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "engine_globals.h"
#include "hook_engine.h"
#include "live_object_gate.h"
#include "openshim_events.h"
#include "patcher.h"
#include "shim_log.h"

#include <Windows.h>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

namespace BZROpenShim
{
    namespace TeamRegen
    {
        namespace
        {
            constexpr int kTeamCount = 16;
            constexpr uint32_t kTeamScrapOffset = 0x16C;
            constexpr uint32_t kTeamScrapCapOffset = 0x170;
            constexpr uint32_t kTeamPilotOffset = 0x174;
            constexpr uint32_t kTeamPilotCapOffset = 0x178;
            constexpr uint32_t kScrapXor = 0x33333333u;

            constexpr size_t kArenaSlotStride = 0x400;
            constexpr size_t kObjClassOffset = 0xF8;
            constexpr size_t kObjTeamNumberOffset = 0x174;
            constexpr size_t kClassMinOffset = 0x13C;
            constexpr size_t kClassMaxOffset = 0x140;
            constexpr int kBarracksMin = 75;
            constexpr int kBarracksMax = 79;

            constexpr int kMaxGeysers = 128;
            constexpr int kMaxSources = 256;
            constexpr double kDefaultPilotSeconds = 10.0;
            constexpr double kDefaultScrapSeconds = 10.0;
            constexpr double kDefaultGeyserRadius = 60.0;
            constexpr DWORD kTickMs = 250;
            using FnGetGameTime = float(__cdecl*)();
            // A stall never credits more than this much time at once.
            constexpr double kMaxCreditSeconds = 2.0;

            bool g_PilotEnabled = false;
            bool g_ScrapEnabled = false;
            double g_PilotSeconds = kDefaultPilotSeconds;
            double g_ScrapSeconds = kDefaultScrapSeconds;
            float g_GeyserRadius = static_cast<float>(kDefaultGeyserRadius);
            bool g_ConfigRead = false;

            bool g_Bound = false;
            bool g_BindFailed = false;
            uint32_t g_TeamTable = 0;
            FnGetGameTime g_GameTime = nullptr;
            float g_LastGameTime = -1.0f;
            bool g_EventsWired = false;
            DWORD g_LastTick = 0;
            int g_LogBudget = 16;
            bool g_FallbackLogged = false;

            double g_PilotAcc[kTeamCount] = {};
            double g_ScrapAcc[kTeamCount] = {};

            struct Point
            {
                int team;
                float x, y, z;
            };

            double ReadDial(const char* key, double fallback, double lo, double hi)
            {
                std::string text;
                if (!TryGetUserConfigString("Gameplay", key, text))
                    return fallback;
                char* end = nullptr;
                const double value = std::strtod(text.c_str(), &end);
                if (end == text.c_str() || (end && *end != '\0') || !(value >= lo && value <= hi))
                {
                    Log(L"[REGEN] ignoring %hs=%hs (accepted %.0f-%.0f)\n", key, text.c_str(), lo, hi);
                    return fallback;
                }
                return value;
            }

            void ResetAccumulators()
            {
                for (int team = 0; team < kTeamCount; ++team)
                    g_PilotAcc[team] = g_ScrapAcc[team] = 0.0;
                g_LastTick = 0;
                g_LastGameTime = -1.0f;
            }

            void __cdecl SessionEventSink(const OpenShimEvent& event, void*)
            {
                const auto type = static_cast<OpenShimEventType>(event.type);
                if (type == OpenShimEventType::SimSessionStarted || type == OpenShimEventType::SimSessionEnded)
                    ResetAccumulators();
            }

            bool ReadInt(uint32_t address, int& out)
            {
                return HookEngine::ReadMemory(address, &out, sizeof(out));
            }

            bool IsLabel(const char* label, const char* want)
            {
                return std::strcmp(label, want) == 0;
            }

            // One arena pass: each team's barracks count and the number of
            // geysers each team has in use. Any fault credits nothing.
            void ScanArena(int (&barracks)[kTeamCount], int (&geysersUsed)[kTeamCount])
            {
                for (int team = 0; team < kTeamCount; ++team)
                    barracks[team] = geysersUsed[team] = 0;
                Point geysers[kMaxGeysers];
                Point sources[kMaxSources];
                int geyserCount = 0;
                int sourceCount = 0;
                const uintptr_t arena = EngineGlobals::GameObjectArena();
                const uintptr_t mainBase = Hooks::GetMainModuleBase();
                if (arena == 0 || mainBase == 0)
                    return;
                __try
                {
                    for (size_t i = 0; i < Hooks::kGameObjectArenaSlotCapacity; ++i)
                    {
                        const uintptr_t slot = arena + i * kArenaSlotStride;
                        const uintptr_t vtable = *reinterpret_cast<const uintptr_t*>(slot);
                        const uint32_t sequence =
                            *reinterpret_cast<const uint32_t*>(slot + LiveObjectGate::kGameObjectSequenceOffset);
                        if (!LiveObjectGate::IsArenaSlotLive(vtable, mainBase, sequence))
                            continue;
                        const uintptr_t cls = *reinterpret_cast<const uintptr_t*>(slot + kObjClassOffset);
                        if (cls == 0)
                            continue;
                        void* const object = reinterpret_cast<void*>(slot);
                        const int team = *reinterpret_cast<const int*>(slot + kObjTeamNumberOffset);
                        const int cmin = *reinterpret_cast<const int*>(cls + kClassMinOffset);
                        const int cmax = *reinterpret_cast<const int*>(cls + kClassMaxOffset);
                        if (cmin == kBarracksMin && cmax == kBarracksMax)
                        {
                            if (team > 0 && team < kTeamCount)
                                ++barracks[team];
                            continue;
                        }
                        char label[24] = {};
                        const bool hasLabel = Hooks::TryGetCraftClassLabel(object, label, sizeof(label));
                        bool geyser = hasLabel && IsLabel(label, "geyser");
                        if (!geyser)
                        {
                            char odf[16] = {};
                            geyser = Hooks::TryGetCraftOdfName(object, odf, sizeof(odf)) &&
                                     std::strstr(odf, "geiz") != nullptr;
                        }
                        const bool source = hasLabel && (IsLabel(label, "recycler") || IsLabel(label, "factory") ||
                                                         IsLabel(label, "armory"));
                        if (!geyser && !(source && team > 0 && team < kTeamCount))
                            continue;
                        Point* const list = geyser ? geysers : sources;
                        int& count = geyser ? geyserCount : sourceCount;
                        if (count >= (geyser ? kMaxGeysers : kMaxSources))
                            continue;
                        float position[3] = {};
                        if (!Hooks::TryGetGameObjectWorldPosition(object, position))
                            continue;
                        list[count] = { team, position[0], position[1], position[2] };
                        ++count;
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    for (int team = 0; team < kTeamCount; ++team)
                        barracks[team] = geysersUsed[team] = 0;
                    return;
                }
                const float radiusSq = g_GeyserRadius * g_GeyserRadius;
                for (int g = 0; g < geyserCount; ++g)
                {
                    bool used[kTeamCount] = {};
                    for (int s = 0; s < sourceCount; ++s)
                    {
                        const float dx = sources[s].x - geysers[g].x;
                        const float dy = sources[s].y - geysers[g].y;
                        const float dz = sources[s].z - geysers[g].z;
                        if (dx * dx + dy * dy + dz * dz <= radiusSq)
                            used[sources[s].team] = true;
                    }
                    for (int team = 0; team < kTeamCount; ++team)
                        geysersUsed[team] += used[team] ? 1 : 0;
                }
            }

            bool Bind()
            {
                if (g_Bound)
                    return true;
                if (g_BindFailed)
                    return false;
                uint32_t gameTime = 0;
                const HookEngine::EngineRow rows[] = {
                    { "TeamPointerTable", &g_TeamTable },
                    { "GetGameTime", &gameTime },
                };
                if (!HookEngine::BindEngineRows("team regeneration", rows) || g_TeamTable == 0 || gameTime == 0)
                {
                    // Latched: a failed bind is not retried every frame.
                    g_BindFailed = true;
                    Log(L"[REGEN] engine rows did not bind; regeneration off\n");
                    return false;
                }
                g_GameTime = reinterpret_cast<FnGetGameTime>(gameTime);
                g_Bound = true;
                return true;
            }

            // Whole units out of an accumulator (the remainder stays).
            int TakeWhole(double& acc)
            {
                if (acc < 1.0)
                    return 0;
                const int whole = static_cast<int>(acc);
                acc -= static_cast<double>(whole);
                return whole;
            }

            void CreditPilots(int team, uint32_t teamPtr, int amount)
            {
                int pilots = 0;
                int cap = 0;
                if (!ReadInt(teamPtr + kTeamPilotOffset, pilots) || !ReadInt(teamPtr + kTeamPilotCapOffset, cap) ||
                    cap <= 0 || pilots >= cap)
                    return;
                const int updated = (amount >= cap - pilots) ? cap : pilots + amount;
                if (!HookEngine::WriteMemory(teamPtr + kTeamPilotOffset, &updated, sizeof(updated)))
                    return;
                if (g_LogBudget > 0)
                {
                    --g_LogBudget;
                    Log(L"[REGEN] team %d pilots %d -> %d (cap %d)\n", team, pilots, updated, cap);
                }
            }

            void CreditScrap(int team, uint32_t teamPtr, int amount)
            {
                uint32_t encoded = 0;
                int cap = 0;
                if (!HookEngine::ReadMemory(teamPtr + kTeamScrapOffset, &encoded, sizeof(encoded)) ||
                    !ReadInt(teamPtr + kTeamScrapCapOffset, cap))
                    return;
                const int before = static_cast<int>(encoded ^ kScrapXor);
                if (before >= cap)
                    return;
                if (!CoopProductionAddScrap(reinterpret_cast<void*>(static_cast<uintptr_t>(teamPtr)), amount))
                {
                    if (!g_FallbackLogged)
                    {
                        g_FallbackLogged = true;
                        Log(L"[REGEN] Team::AddScrap detour not installed; writing the scrap field directly\n");
                    }
                    const int next = (amount >= cap - before) ? cap : before + amount;
                    const uint32_t value = static_cast<uint32_t>(next) ^ kScrapXor;
                    if (!HookEngine::WriteMemory(teamPtr + kTeamScrapOffset, &value, sizeof(value)))
                        return;
                }
                if (g_LogBudget > 0 && HookEngine::ReadMemory(teamPtr + kTeamScrapOffset, &encoded, sizeof(encoded)))
                {
                    --g_LogBudget;
                    Log(L"[REGEN] team %d scrap %d -> %d (cap %d)\n", team, before,
                        static_cast<int>(encoded ^ kScrapXor), cap);
                }
            }
        }

        void ReloadConfig()
        {
            bool value = false;
            g_PilotEnabled = TryGetUserConfigBool("Gameplay", "PilotRegen", value) && value;
            g_ScrapEnabled = TryGetUserConfigBool("Gameplay", "ScrapRegen", value) && value;
            g_PilotSeconds = ReadDial("PilotRegenSeconds", kDefaultPilotSeconds, 1.0, 600.0);
            g_ScrapSeconds = ReadDial("ScrapRegenSeconds", kDefaultScrapSeconds, 1.0, 600.0);
            g_GeyserRadius = static_cast<float>(ReadDial("ScrapRegenGeyserRadius", kDefaultGeyserRadius, 10.0, 400.0));
            g_ConfigRead = true;
            ResetAccumulators();
            Log(L"[REGEN] pilot regen %hs (1 per %.0f s per barracks), scrap regen %hs (1 per %.0f s per geyser "
                L"in use, %.0f m)\n",
                g_PilotEnabled ? "on" : "off", g_PilotSeconds, g_ScrapEnabled ? "on" : "off", g_ScrapSeconds,
                static_cast<double>(g_GeyserRadius));
        }

        void Tick()
        {
            if (!g_ConfigRead)
                ReloadConfig();
            if ((!g_PilotEnabled && !g_ScrapEnabled) || !Hooks::IsSinglePlayerSession())
            {
                g_LastTick = 0;
                return;
            }
            const DWORD now = GetTickCount();
            if (g_LastTick != 0 && now - g_LastTick < kTickMs)
                return;
            g_LastTick = now;
            if (!Bind())
                return;
            // Game time: a pause adds nothing, and game speed scales the rate.
            float gameTime = 0.0f;
            __try
            {
                gameTime = g_GameTime();
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return;
            }
            if (!(gameTime >= 0.0f))
                return;
            const float lastGameTime = g_LastGameTime;
            g_LastGameTime = gameTime;
            if (lastGameTime < 0.0f || gameTime < lastGameTime)
                return; // first sample, or a new mission's clock
            double dt = static_cast<double>(gameTime - lastGameTime);
            if (dt <= 0.0)
                return;
            if (dt > kMaxCreditSeconds)
                dt = kMaxCreditSeconds;
            if (!g_EventsWired)
                g_EventsWired = SubscribeEvents(&SessionEventSink, nullptr);

            int barracks[kTeamCount] = {};
            int geysersUsed[kTeamCount] = {};
            ScanArena(barracks, geysersUsed);

            // TeamPointerTable is the Team* [16] array itself (team n at +n*4).
            for (int team = 1; team < kTeamCount; ++team)
            {
                uint32_t teamPtr = 0;
                if (!HookEngine::ReadMemory(g_TeamTable + static_cast<uint32_t>(team) * 4, &teamPtr,
                                            sizeof(teamPtr)) ||
                    teamPtr < 0x10000)
                    continue;
                if (g_PilotEnabled && barracks[team] > 0)
                {
                    g_PilotAcc[team] += dt * barracks[team] / g_PilotSeconds;
                    if (const int whole = TakeWhole(g_PilotAcc[team]))
                        CreditPilots(team, teamPtr, whole);
                }
                if (g_ScrapEnabled && geysersUsed[team] > 0)
                {
                    g_ScrapAcc[team] += dt * geysersUsed[team] / g_ScrapSeconds;
                    if (const int whole = TakeWhole(g_ScrapAcc[team]))
                        CreditScrap(team, teamPtr, whole);
                }
            }
        }
    }

    namespace Hooks
    {
        void ResetTeamRegen()
        {
            TeamRegen::ReloadConfig();
        }
    }
}
