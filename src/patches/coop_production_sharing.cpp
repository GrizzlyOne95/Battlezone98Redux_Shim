#include "coop_production_sharing_policy.h"
#include "bzr_hooks_internal.h"
#include "game_state.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace
    {
        namespace Policy = CoopProductionSharingPolicy;
        constexpr const char* kLogComponent = "coopprod";
        constexpr uint32_t kTeamResourceOffset = 0x16C;
        constexpr uint32_t kTeamAlliesOffset = 0x17C;
        constexpr uint32_t kTeamNumberOffset = 0x180;
        constexpr uint32_t kGameObjectTeamOffset = 0x18;
        constexpr uint32_t kGameObjectSelectionBlockedOffset = 0x9C;
        constexpr uint32_t kObjectCanSelectVtableOffset = 0x38;
        constexpr uint32_t kControlPanelSelectionCountOffset = 0x188;
        constexpr size_t kHumanTeamCount = 4;

        enum ResourceHookIndex
        {
            kAddScrapHook,
            kSetScrapHook,
            kAddMaxScrapHook,
            kAddPilotHook,
            kAddMaxPilotHook,
            kResourceHookCount
        };

        constexpr unsigned kAllResourceHooks =
            (1u << kResourceHookCount) - 1u;
        constexpr const char* kResourceHookNames[kResourceHookCount] = {
            "Co-op Production Team AddScrap Hook",
            "Co-op Production Team SetScrap Hook",
            "Co-op Production Team AddMaxScrap Hook",
            "Co-op Production Team AddPilot Hook",
            "Co-op Production Team AddMaxPilot Hook",
        };
        constexpr size_t kResourceHookLengths[kResourceHookCount] = { 6, 7, 6, 7, 7 };
        constexpr uint8_t kResourceHookPrologues[kResourceHookCount][7] = {
            { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x00 },
            { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC },
            { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x00 },
            { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC },
            { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC },
        };

        using FnTeamAddResource = void(__thiscall*)(void* team, int amount);
        using FnTeamSetScrap = void(__thiscall*)(void* team, uint32_t amount);
        using FnControlPanelGetMode = int(__thiscall*)(void* controlPanel);
        using FnObjectCanSelect = int(__fastcall*)(void* object);

        FnTeamAddResource g_OriginalAddScrap = nullptr;
        FnTeamSetScrap g_OriginalSetScrap = nullptr;
        FnTeamAddResource g_OriginalAddMaxScrap = nullptr;
        FnTeamAddResource g_OriginalAddPilot = nullptr;
        FnTeamAddResource g_OriginalAddMaxPilot = nullptr;

        std::atomic<unsigned> g_InstalledResourceHooks{ 0 };
        std::atomic<bool> g_MissionAllowsNetwork{ false };
        std::atomic<bool> g_Active{ false };
        std::atomic<bool> g_StatusLogWritten{ false };

        uint32_t g_TeamPointerTable = 0;
        uint32_t g_ProducerVtable = 0;
        uint32_t g_RecyclerVtable = 0;
        uint32_t g_FactoryVtable = 0;
        uint32_t g_ControlPanel = 0;
        uint32_t g_UserObjectGlobal = 0;
        FnControlPanelGetMode g_ControlPanelGetMode = nullptr;
        bool g_AddressesResolved = false;
        thread_local unsigned g_ResourceMutationDepth = 0;

        struct HumanTeams
        {
            uint32_t pointers[kHumanTeamCount]{};
        };

        struct TeamResources
        {
            uint32_t encodedScrap;
            int32_t maxScrap;
            int32_t pilots;
            int32_t maxPilots;
        };

        static_assert(sizeof(TeamResources) == 16);

        void LogCoop(const wchar_t* fmt, ...)
        {
            va_list args;
            va_start(args, fmt);
            LogShimVW(LogLevel::Info, kLogComponent, fmt, args);
            va_end(args);
        }

        void LogFailureOnce(const wchar_t* reason)
        {
            g_Active.store(false, std::memory_order_release);
            if (!g_StatusLogWritten.exchange(true, std::memory_order_acq_rel))
                LogCoop(L"[COOPPROD] sharing unavailable: %ls\n", reason);
        }

        bool ResolveEngineAddresses()
        {
            if (g_AddressesResolved)
                return true;

            const uint32_t teamPointerTable = HookEngine::EngineAddress("TeamPointerTable");
            const uint32_t producerVtable = HookEngine::EngineAddress("ProducerVtable");
            const uint32_t recyclerVtable = HookEngine::EngineAddress("RecyclerVtable");
            const uint32_t factoryVtable = HookEngine::EngineAddress("FactoryVtable");
            const uint32_t controlPanel = HookEngine::EngineAddress("ControlPanelGlobal");
            const uint32_t userObjectGlobal = HookEngine::ResolveNamedAddress("GameObject::userObject");
            const uint32_t getMode = HookEngine::ResolveNamedAddress("ControlPanelGetMode");
            if (!teamPointerTable || !producerVtable || !recyclerVtable || !factoryVtable ||
                !controlPanel || !userObjectGlobal || !getMode)
                return false;

            g_TeamPointerTable = teamPointerTable;
            g_ProducerVtable = producerVtable;
            g_RecyclerVtable = recyclerVtable;
            g_FactoryVtable = factoryVtable;
            g_ControlPanel = controlPanel;
            g_UserObjectGlobal = userObjectGlobal;
            g_ControlPanelGetMode = reinterpret_cast<FnControlPanelGetMode>(getMode);
            g_AddressesResolved = true;
            return true;
        }

        bool ReadTeamField(uint32_t team, uint32_t offset, uint32_t& value)
        {
            return team >= 0x10000 &&
                HookEngine::ReadMemory(team + offset, &value, sizeof(value));
        }

        bool ReadHumanTeams(HumanTeams& teams)
        {
            if (!ResolveEngineAddresses())
                return false;

            for (size_t i = 0; i < kHumanTeamCount; ++i)
            {
                const uint32_t teamNumber = static_cast<uint32_t>(i + 1);
                uint32_t team = 0;
                uint32_t actualTeamNumber = 0;
                if (!ReadTeamField(g_TeamPointerTable, teamNumber * sizeof(uint32_t), team) ||
                    !ReadTeamField(team, kTeamNumberOffset, actualTeamNumber) ||
                    actualTeamNumber != teamNumber)
                    return false;

                for (size_t prior = 0; prior < i; ++prior)
                {
                    if (teams.pointers[prior] == team)
                        return false;
                }
                teams.pointers[i] = team;
            }
            return true;
        }

        int FindHumanTeam(const HumanTeams& teams, uint32_t team) noexcept
        {
            for (size_t i = 0; i < kHumanTeamCount; ++i)
            {
                if (teams.pointers[i] == team)
                    return static_cast<int>(i + 1);
            }
            return 0;
        }

        bool ReadTeamResources(uint32_t team, TeamResources& resources)
        {
            return team >= 0x10000 &&
                HookEngine::ReadMemory(team + kTeamResourceOffset, &resources, sizeof(resources));
        }

        bool WriteTeamResources(uint32_t team, const TeamResources& resources)
        {
            return team >= 0x10000 &&
                HookEngine::WriteMemory(team + kTeamResourceOffset, &resources, sizeof(resources));
        }

        bool SynchronizeTeamFromSharedPool(const HumanTeams& teams, int teamNumber)
        {
            if (teamNumber == 1)
                return true;

            TeamResources pool{};
            if (!ReadTeamResources(teams.pointers[0], pool))
                return false;

            return teamNumber >= 2 && teamNumber <= static_cast<int>(kHumanTeamCount) &&
                WriteTeamResources(teams.pointers[teamNumber - 1], pool);
        }

        bool MirrorResourcesFromTeam(const HumanTeams& teams, int sourceTeamNumber)
        {
            if (sourceTeamNumber < 1 || sourceTeamNumber > static_cast<int>(kHumanTeamCount))
                return false;

            TeamResources pool{};
            if (!ReadTeamResources(teams.pointers[sourceTeamNumber - 1], pool))
                return false;

            for (size_t i = 0; i < kHumanTeamCount; ++i)
            {
                if (static_cast<int>(i + 1) == sourceTeamNumber)
                    continue;

                TeamResources current{};
                if (!ReadTeamResources(teams.pointers[i], current))
                    return false;
                if (std::memcmp(&current, &pool, sizeof(pool)) != 0 &&
                    !WriteTeamResources(teams.pointers[i], pool))
                    return false;
            }
            return true;
        }

        bool AreAllHumanTeamsMutuallyAllied(const HumanTeams& teams)
        {
            uint32_t allies[kHumanTeamCount]{};
            for (size_t i = 0; i < kHumanTeamCount; ++i)
            {
                if (!ReadTeamField(teams.pointers[i], kTeamAlliesOffset, allies[i]))
                    return false;
            }

            for (size_t a = 0; a < kHumanTeamCount; ++a)
            {
                for (size_t b = a + 1; b < kHumanTeamCount; ++b)
                {
                    if (!Policy::AreMutuallyAllied(
                            static_cast<int>(a + 1), static_cast<int>(b + 1), allies[a], allies[b]))
                        return false;
                }
            }
            return true;
        }

        void DisableForMirrorFailure()
        {
            LogFailureOnce(L"could not validate or synchronize the distinct human Team objects");
        }

        bool CanRouteFrom(void* teamObject, HumanTeams& teams, int& teamNumber)
        {
            if (!g_Active.load(std::memory_order_acquire) || g_ResourceMutationDepth != 0)
                return false;

            const uint32_t team = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(teamObject));
            uint32_t actualTeamNumber = 0;
            if (!ReadTeamField(team, kTeamNumberOffset, actualTeamNumber) ||
                !Policy::IsHumanTeam(static_cast<int>(actualTeamNumber)))
                return false;

            if (!ReadHumanTeams(teams))
            {
                DisableForMirrorFailure();
                return false;
            }

            const int tableTeamNumber = FindHumanTeam(teams, team);
            if (tableTeamNumber != static_cast<int>(actualTeamNumber))
                return false;
            teamNumber = tableTeamNumber;
            return true;
        }

        class ResourceMutationScope
        {
        public:
            ResourceMutationScope() { ++g_ResourceMutationDepth; }
            ~ResourceMutationScope() { --g_ResourceMutationDepth; }
        };

        void MirrorAfterMutation(const HumanTeams& teams, int sourceTeamNumber)
        {
            if (!MirrorResourcesFromTeam(teams, sourceTeamNumber))
                DisableForMirrorFailure();
        }

        void __fastcall AddScrapDetour(void* team, void*, int amount)
        {
            if (g_ResourceMutationDepth != 0)
            {
                g_OriginalAddScrap(team, amount);
                return;
            }
            HumanTeams teams{};
            int teamNumber = 0;
            if (!CanRouteFrom(team, teams, teamNumber))
            {
                g_OriginalAddScrap(team, amount);
                return;
            }
            if (!SynchronizeTeamFromSharedPool(teams, teamNumber))
            {
                DisableForMirrorFailure();
                g_OriginalAddScrap(team, amount);
                return;
            }
            ResourceMutationScope scope;
            g_OriginalAddScrap(team, amount);
            MirrorAfterMutation(teams, teamNumber);
        }

        void __fastcall SetScrapDetour(void* team, void*, uint32_t amount)
        {
            if (g_ResourceMutationDepth != 0)
            {
                g_OriginalSetScrap(team, amount);
                return;
            }
            HumanTeams teams{};
            int teamNumber = 0;
            if (!CanRouteFrom(team, teams, teamNumber))
            {
                g_OriginalSetScrap(team, amount);
                return;
            }
            if (!SynchronizeTeamFromSharedPool(teams, teamNumber))
            {
                DisableForMirrorFailure();
                g_OriginalSetScrap(team, amount);
                return;
            }
            ResourceMutationScope scope;
            g_OriginalSetScrap(team, amount);
            MirrorAfterMutation(teams, teamNumber);
        }

        void __fastcall AddMaxScrapDetour(void* team, void*, int amount)
        {
            if (g_ResourceMutationDepth != 0)
            {
                g_OriginalAddMaxScrap(team, amount);
                return;
            }
            HumanTeams teams{};
            int teamNumber = 0;
            if (!CanRouteFrom(team, teams, teamNumber))
            {
                g_OriginalAddMaxScrap(team, amount);
                return;
            }
            if (!SynchronizeTeamFromSharedPool(teams, teamNumber))
            {
                DisableForMirrorFailure();
                g_OriginalAddMaxScrap(team, amount);
                return;
            }
            ResourceMutationScope scope;
            g_OriginalAddMaxScrap(team, amount);
            MirrorAfterMutation(teams, teamNumber);
        }

        void __fastcall AddPilotDetour(void* team, void*, int amount)
        {
            if (g_ResourceMutationDepth != 0)
            {
                g_OriginalAddPilot(team, amount);
                return;
            }
            HumanTeams teams{};
            int teamNumber = 0;
            if (!CanRouteFrom(team, teams, teamNumber))
            {
                g_OriginalAddPilot(team, amount);
                return;
            }
            if (!SynchronizeTeamFromSharedPool(teams, teamNumber))
            {
                DisableForMirrorFailure();
                g_OriginalAddPilot(team, amount);
                return;
            }
            ResourceMutationScope scope;
            g_OriginalAddPilot(team, amount);
            MirrorAfterMutation(teams, teamNumber);
        }

        void __fastcall AddMaxPilotDetour(void* team, void*, int amount)
        {
            if (g_ResourceMutationDepth != 0)
            {
                g_OriginalAddMaxPilot(team, amount);
                return;
            }
            HumanTeams teams{};
            int teamNumber = 0;
            if (!CanRouteFrom(team, teams, teamNumber))
            {
                g_OriginalAddMaxPilot(team, amount);
                return;
            }
            if (!SynchronizeTeamFromSharedPool(teams, teamNumber))
            {
                DisableForMirrorFailure();
                g_OriginalAddMaxPilot(team, amount);
                return;
            }
            ResourceMutationScope scope;
            g_OriginalAddMaxPilot(team, amount);
            MirrorAfterMutation(teams, teamNumber);
        }

        void* const kDetours[kResourceHookCount] = {
            reinterpret_cast<void*>(&AddScrapDetour),
            reinterpret_cast<void*>(&SetScrapDetour),
            reinterpret_cast<void*>(&AddMaxScrapDetour),
            reinterpret_cast<void*>(&AddPilotDetour),
            reinterpret_cast<void*>(&AddMaxPilotDetour),
        };

        void** const kOriginals[kResourceHookCount] = {
            reinterpret_cast<void**>(&g_OriginalAddScrap),
            reinterpret_cast<void**>(&g_OriginalSetScrap),
            reinterpret_cast<void**>(&g_OriginalAddMaxScrap),
            reinterpret_cast<void**>(&g_OriginalAddPilot),
            reinterpret_cast<void**>(&g_OriginalAddMaxPilot),
        };

        bool ResourceHooksReady()
        {
            return g_InstalledResourceHooks.load(std::memory_order_acquire) == kAllResourceHooks;
        }
    }

    void TickCoopProductionSharing()
    {
        const bool requested = g_MissionAllowsNetwork.load(std::memory_order_acquire);
        const bool networkSession = !Hooks::IsSinglePlayerSession();
        const bool routingReady = ResourceHooksReady() && ResolveEngineAddresses();
        if (!Policy::CanActivate(requested, networkSession, routingReady))
        {
            g_Active.store(false, std::memory_order_release);
            return;
        }

        HumanTeams teams{};
        if (!ReadHumanTeams(teams))
        {
            DisableForMirrorFailure();
            return;
        }
        if (!AreAllHumanTeamsMutuallyAllied(teams))
        {
            LogFailureOnce(L"human teams 1-4 are not mutually allied");
            return;
        }
        if (!MirrorResourcesFromTeam(teams, 1))
        {
            DisableForMirrorFailure();
            return;
        }
        g_StatusLogWritten.store(false, std::memory_order_release);
        g_Active.store(true, std::memory_order_release);
    }

    bool SetCoopProductionSharingNetworkAllowed(bool allowed)
    {
        if (!allowed)
        {
            g_MissionAllowsNetwork.store(false, std::memory_order_release);
            g_Active.store(false, std::memory_order_release);
            g_StatusLogWritten.store(false, std::memory_order_release);
            return true;
        }

        const bool networkSession = !Hooks::IsSinglePlayerSession();
        const bool routingReady = ResourceHooksReady() && ResolveEngineAddresses();
        if (!Policy::CanActivate(true, networkSession, routingReady))
        {
            g_Active.store(false, std::memory_order_release);
            if (!g_StatusLogWritten.exchange(true, std::memory_order_acq_rel))
                LogCoop(L"[COOPPROD] opt-in refused; network session, resource hooks, or engine identities are unavailable\n");
            return false;
        }

        g_StatusLogWritten.store(false, std::memory_order_release);
        g_MissionAllowsNetwork.store(true, std::memory_order_release);
        TickCoopProductionSharing();
        return true;
    }

    void ResetCoopProductionSharing()
    {
        g_MissionAllowsNetwork.store(false, std::memory_order_release);
        g_Active.store(false, std::memory_order_release);
        g_StatusLogWritten.store(false, std::memory_order_release);
    }

    bool Hooks::CanSelectCoopAlliedProducer(void* target)
    {
        if (!target || !g_Active.load(std::memory_order_acquire) || !ResolveEngineAddresses())
            return false;

        HumanTeams teams{};
        if (!ReadHumanTeams(teams))
            return false;

        int selectedCount = -1;
        if (!HookEngine::ReadMemory(g_ControlPanel + kControlPanelSelectionCountOffset,
                                    &selectedCount, sizeof(selectedCount)) ||
            selectedCount != 0 ||
            g_ControlPanelGetMode(reinterpret_cast<void*>(g_ControlPanel)) != 0)
            return false;

        uint32_t localObject = 0;
        if (!HookEngine::ReadMemory(g_UserObjectGlobal, &localObject, sizeof(localObject)) || !localObject)
            return false;

        const uint32_t targetAddress = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(target));
        uint32_t targetVtable = 0;
        uint32_t localTeam = 0;
        uint32_t targetTeam = 0;
        if (!ReadTeamField(targetAddress, 0, targetVtable) ||
            !ReadTeamField(localObject, kGameObjectTeamOffset, localTeam) ||
            !ReadTeamField(targetAddress, kGameObjectTeamOffset, targetTeam))
            return false;

        const bool supportedProducer =
            targetVtable == g_ProducerVtable ||
            targetVtable == g_RecyclerVtable ||
            targetVtable == g_FactoryVtable;
        if (!supportedProducer)
            return false;

        // Keep the stock selectability and blocked-state checks before widening team access.
        uint32_t canSelectAddress = 0;
        uint8_t selectionBlocked = 0;
        if (!HookEngine::ReadMemory(targetVtable + kObjectCanSelectVtableOffset,
                                    &canSelectAddress, sizeof(canSelectAddress)) ||
            canSelectAddress < 0x10000 ||
            !HookEngine::ReadMemory(targetAddress + kGameObjectSelectionBlockedOffset,
                                    &selectionBlocked, sizeof(selectionBlocked)) ||
            selectionBlocked != 0 ||
            reinterpret_cast<FnObjectCanSelect>(canSelectAddress)(target) == 0)
            return false;

        const int localTeamNumber = FindHumanTeam(teams, localTeam);
        const int targetTeamNumber = FindHumanTeam(teams, targetTeam);
        if (localTeamNumber == 0 || targetTeamNumber == 0)
            return false;

        uint32_t localAllies = 0;
        uint32_t targetAllies = 0;
        if (!ReadTeamField(teams.pointers[localTeamNumber - 1], kTeamAlliesOffset, localAllies) ||
            !ReadTeamField(teams.pointers[targetTeamNumber - 1], kTeamAlliesOffset, targetAllies))
            return false;

        return Policy::CanSelectAlliedProducer(
            true, true, localTeamNumber, targetTeamNumber,
            localAllies, targetAllies, supportedProducer);
    }

    int Hooks::CoopProductionSharingHookIndex(const char* patchName)
    {
        if (!patchName)
            return -1;
        for (int i = 0; i < kResourceHookCount; ++i)
        {
            if (std::strcmp(patchName, kResourceHookNames[i]) == 0)
                return i;
        }
        return -1;
    }

    uint32_t Hooks::CoopProductionSharingHookPatchLength(int index)
    {
        if (index < 0 || index >= kResourceHookCount)
            return 0;
        return static_cast<uint32_t>(kResourceHookLengths[index]);
    }

    void* Hooks::PrepareCoopProductionSharingHook(int index, uint32_t site)
    {
        if (index < 0 || index >= kResourceHookCount)
            return nullptr;
        if (*kOriginals[index])
            return kDetours[index];

        const size_t length = kResourceHookLengths[index];
        uint8_t prologue[7]{};
        if (!site || !HookEngine::ReadMemory(site, prologue, length) ||
            std::memcmp(prologue, kResourceHookPrologues[index], length) != 0)
        {
            LogCoop(L"[COOPPROD] %hs prologue mismatch at 0x%08X; resource sharing stands down\n",
                    kResourceHookNames[index], site);
            return nullptr;
        }

        auto* trampoline = static_cast<uint8_t*>(
            VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        if (!trampoline)
        {
            LogCoop(L"[COOPPROD] %hs trampoline allocation failed; resource sharing stands down\n",
                    kResourceHookNames[index]);
            return nullptr;
        }

        std::memcpy(trampoline, prologue, length);
        trampoline[length] = 0xE9;
        const int32_t relative = static_cast<int32_t>(site + length) -
            static_cast<int32_t>(reinterpret_cast<uintptr_t>(trampoline) + length + 5);
        std::memcpy(trampoline + length + 1, &relative, sizeof(relative));
        FlushInstructionCache(GetCurrentProcess(), trampoline, length + 5);
        *kOriginals[index] = trampoline;
        return kDetours[index];
    }

    void Hooks::NoteCoopProductionSharingHookInstalled(int index)
    {
        if (index < 0 || index >= kResourceHookCount)
            return;
        const unsigned bit = 1u << index;
        const unsigned installed = g_InstalledResourceHooks.fetch_or(bit, std::memory_order_acq_rel) | bit;
        if (installed == kAllResourceHooks)
            LogCoop(L"[COOPPROD] all resource routing hooks installed; sharing may be opted in by the mission\n");
    }
}
