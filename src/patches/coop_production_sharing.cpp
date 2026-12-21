#include "coop_production_sharing_policy.h"
#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "game_state.h"
#include "hook_engine.h"
#include "net_tag_dispatch.h"
#include "shim_log.h"

#include <algorithm>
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
        // GameObject's Team* (rts_build_queue.cpp, unit_loadouts.cpp). +0x18 is
        // the DistributedObject sub-object, never a Team.
        constexpr uint32_t kGameObjectTeamOffset = 0x17C;
        constexpr uint32_t kGameObjectTeamNumberOffset = 0x174;
        // DistributedObject at +0x18: ownership byte +0x68 (2 = another
        // machine's copy), dwLocalID +0x64 (the id every peer shares).
        constexpr uint32_t kGameObjectOwnershipOffset = 0x18 + 0x68;
        constexpr uint8_t kRemoteCopyOwnership = 2;
        constexpr uint32_t kGameObjectNetIdOffset = 0x18 + 0x64;
        constexpr uint32_t kClassOdfNameOffset = 0x30;
        constexpr size_t kClassOdfNameMax = 8;
        constexpr uint32_t kScrapXor = 0x33333333;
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

        // A guest's change to its own team, waiting for the next tick to go
        // to the host (Policy::ShouldForwardGuestChange).
        Policy::ResourceDelta g_PendingDelta;

        bool IsNetworkHost();
        int LocalPlayerTeamNumber();

        void NoteGuestChange(int teamNumber, const TeamResources& before, const TeamResources& after)
        {
            if (!Policy::ShouldForwardGuestChange(IsNetworkHost(), teamNumber, LocalPlayerTeamNumber()))
                return;
            g_PendingDelta.scrap += static_cast<int32_t>((after.encodedScrap ^ kScrapXor) -
                                                         (before.encodedScrap ^ kScrapXor));
            g_PendingDelta.maxScrap += after.maxScrap - before.maxScrap;
            g_PendingDelta.pilots += after.pilots - before.pilots;
            g_PendingDelta.maxPilots += after.maxPilots - before.maxPilots;
        }

        // Every resource detour: sync the caller Team from the shared pool,
        // run the stock method on it, note a guest's own change, then mirror.
        template <typename Fn, typename Amount>
        void RouteResourceMutation(Fn original, void* team, Amount amount)
        {
            if (g_ResourceMutationDepth != 0)
            {
                original(team, amount);
                return;
            }
            HumanTeams teams{};
            int teamNumber = 0;
            if (!CanRouteFrom(team, teams, teamNumber))
            {
                original(team, amount);
                return;
            }
            if (!SynchronizeTeamFromSharedPool(teams, teamNumber))
            {
                DisableForMirrorFailure();
                original(team, amount);
                return;
            }
            if (Policy::HostDiscardsTeamChange(IsNetworkHost(), teamNumber, LocalPlayerTeamNumber()))
            {
                // That guest's delta carries this change; run stock on the
                // copy, then put the copy back to the pool.
                {
                    ResourceMutationScope scope;
                    original(team, amount);
                }
                if (!SynchronizeTeamFromSharedPool(teams, teamNumber))
                    DisableForMirrorFailure();
                return;
            }
            const uint32_t caller = teams.pointers[teamNumber - 1];
            TeamResources before{};
            const bool haveBefore = ReadTeamResources(caller, before);
            ResourceMutationScope scope;
            original(team, amount);
            TeamResources after{};
            if (haveBefore && ReadTeamResources(caller, after))
                NoteGuestChange(teamNumber, before, after);
            MirrorAfterMutation(teams, teamNumber);
        }

        void __fastcall AddScrapDetour(void* team, void*, int amount)
        {
            RouteResourceMutation(g_OriginalAddScrap, team, amount);
        }

        void __fastcall SetScrapDetour(void* team, void*, uint32_t amount)
        {
            RouteResourceMutation(g_OriginalSetScrap, team, amount);
        }

        void __fastcall AddMaxScrapDetour(void* team, void*, int amount)
        {
            RouteResourceMutation(g_OriginalAddMaxScrap, team, amount);
        }

        void __fastcall AddPilotDetour(void* team, void*, int amount)
        {
            RouteResourceMutation(g_OriginalAddPilot, team, amount);
        }

        void __fastcall AddMaxPilotDetour(void* team, void*, int amount)
        {
            RouteResourceMutation(g_OriginalAddMaxPilot, team, amount);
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

        // --- Network sync ('C','P', Policy::kNetTag) ----------------------------
        // Team resources are per machine and the engine never sends them, and a
        // build pick on another machine's producer only writes that copy's
        // nextCmd (Producer::SetActiveMode 0x005AEAB0 -> SetCommand 0x004DBF90,
        // no DistributedObject::SendCommand). So the host's Team 1 is the pool:
        // the host broadcasts it, guests send their own team's changes as
        // deltas, and a guest's pick on a host producer is sent to its owner.
        using FnBroadcastSend = char(__cdecl*)(const void* buf, unsigned len, int p3, char p4);
        using FnIsHost = unsigned char(__cdecl*)();
        using FnIsPlayerHost = unsigned char(__cdecl*)(int playerId);
        using FnGetGameObject = void*(__cdecl*)(uint32_t id);
        using FnFindClass = void*(__cdecl*)(const char* odf);

        FnBroadcastSend g_NetSend = nullptr;
        FnIsHost g_NetIsHost = nullptr;
        FnIsPlayerHost g_NetIsPlayerHost = nullptr;
        FnGetGameObject g_NetGetGameObject = nullptr;
        FnFindClass g_FindClass = nullptr;
        bool g_NetResolved = false;
        bool g_NetHandlerRegistered = false;
        bool g_NetFailureLogged = false;
        uint8_t g_LastPoolPacket[Policy::kNetPoolLen] = {};
        bool g_PoolSentOnce = false;
        Policy::AckTable g_Acks;            // host: last delta applied per guest key
        Policy::InFlightDeltas g_InFlight;  // guest: sent, not yet in a pool
        uint32_t g_GuestKey = 0;
        uint32_t g_DeltaSeq = 0;
        int g_LastLocalTeam = 0;
        ULONGLONG g_NextPoolHeartbeat = 0;
        constexpr ULONGLONG kPoolHeartbeatMs = 2000;
        LONG g_NetLogBudget = 40;

        void LogNet(const wchar_t* fmt, ...)
        {
            if (InterlockedDecrement(&g_NetLogBudget) < 0)
                return;
            va_list args;
            va_start(args, fmt);
            LogShimVW(LogLevel::Info, kLogComponent, fmt, args);
            va_end(args);
        }

        bool ResolveNetAddresses()
        {
            if (g_NetResolved)
                return true;
            // Literal names so patch_registration_tests can check them.
            const uint32_t send = HookEngine::ResolveNamedAddress("Net::BroadcastSend");
            const uint32_t isPlayerHost = HookEngine::ResolveNamedAddress("Net::IsPlayerHost");
            const uint32_t getGameObject = HookEngine::ResolveNamedAddress("DistributedObject::GetGameObject");
            const uint32_t isHost = HookEngine::EngineAddress("IsHost");
            const uint32_t findClass = HookEngine::EngineAddress("GameObjectClassFindByName");
            if (!send || !isPlayerHost || !getGameObject || !isHost || !findClass)
            {
                if (!g_NetFailureLogged)
                {
                    g_NetFailureLogged = true;
                    LogCoop(L"[COOPPROD] network sync unavailable: an engine address did not resolve; "
                            L"each machine keeps its own pool\n");
                }
                return false;
            }
            g_NetSend = reinterpret_cast<FnBroadcastSend>(send);
            g_NetIsPlayerHost = reinterpret_cast<FnIsPlayerHost>(isPlayerHost);
            g_NetGetGameObject = reinterpret_cast<FnGetGameObject>(getGameObject);
            g_NetIsHost = reinterpret_cast<FnIsHost>(isHost);
            g_FindClass = reinterpret_cast<FnFindClass>(findClass);
            g_NetResolved = true;
            return true;
        }

        bool IsNetworkHost()
        {
            if (!g_NetIsHost)
                return false;
            __try
            {
                return g_NetIsHost() != 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool IsSenderHost(unsigned senderId)
        {
            if (!g_NetIsPlayerHost)
                return false;
            __try
            {
                return g_NetIsPlayerHost(static_cast<int>(static_cast<short>(senderId))) != 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        int LocalPlayerTeamNumber()
        {
            uint32_t localObject = 0;
            uint32_t teamNumber = 0;
            if (!g_UserObjectGlobal ||
                !HookEngine::ReadMemory(g_UserObjectGlobal, &localObject, sizeof(localObject)) ||
                !ReadTeamField(localObject, kGameObjectTeamNumberOffset, teamNumber) ||
                !Policy::IsHumanTeam(static_cast<int>(teamNumber)))
                return g_LastLocalTeam; // no user object while respawning: keep the last team
            g_LastLocalTeam = static_cast<int>(teamNumber);
            return g_LastLocalTeam;
        }

        bool NetSend(const uint8_t* packet, unsigned len)
        {
            if (!g_NetSend)
                return false;
            __try
            {
                // (buf, len, 1, 1): the reliable broadcast Lua Send uses.
                // Its return is not a success flag: run 5 saw 0 on packets the
                // host received, so a 0 here resent the delta every frame.
                // Like the other OpenShim senders, count any call that returns.
                g_NetSend(packet, len, 1, 1);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void WriteHeader(uint8_t* packet, uint8_t kind)
        {
            std::memcpy(packet, &Policy::kNetTag, sizeof(Policy::kNetTag));
            packet[2] = Policy::kNetVersion;
            packet[3] = kind;
        }

        bool IsProducerFamily(uint32_t object)
        {
            uint32_t vtable = 0;
            return ReadTeamField(object, 0, vtable) &&
                (vtable == g_ProducerVtable || vtable == g_RecyclerVtable || vtable == g_FactoryVtable);
        }

        // Owner side of a forwarded pick: the stock SetActiveMode on our own
        // copy, so the stock StartBuild charges the producer's Team (and, through
        // the resource hooks, the shared pool).
        void ApplyBuild(unsigned senderId, const uint8_t* buf)
        {
            uint32_t id = 0;
            std::memcpy(&id, buf + Policy::kNetHeaderLen, sizeof(id));
            char odf[kClassOdfNameMax + 1] = {};
            std::memcpy(odf, buf + Policy::kNetHeaderLen + 4, kClassOdfNameMax);

            void* object = nullptr;
            __try
            {
                object = g_NetGetGameObject(id);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                object = nullptr;
            }
            const uint32_t address = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(object));
            uint8_t ownership = 0;
            uint32_t teamNumber = 0;
            if (!object || !IsProducerFamily(address) ||
                !HookEngine::ReadMemory(address + kGameObjectOwnershipOffset, &ownership, sizeof(ownership)) ||
                ownership == kRemoteCopyOwnership ||
                !ReadTeamField(address, kGameObjectTeamNumberOffset, teamNumber) ||
                !Policy::IsHumanTeam(static_cast<int>(teamNumber)))
                return; // not ours to build on (another peer owns it, or it is gone)

            void* cls = nullptr;
            __try
            {
                cls = g_FindClass(odf);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                cls = nullptr;
            }
            if (!cls || !g_BzrFn_ProducerSetActiveMode)
            {
                LogNet(L"[COOPPROD] build \"%hs\" from player %u: class or SetActiveMode unavailable\n",
                       odf, senderId & 0xFFFF);
                return;
            }
            const int mode = static_cast<int>(reinterpret_cast<uintptr_t>(cls));
            // The owner's build queue takes it when the producer is busy.
            if (!Hooks::RtsBuildQueueOnPick(object, mode))
                g_BzrFn_ProducerSetActiveMode(object, mode);
            LogNet(L"[COOPPROD] build \"%hs\" on producer 0x%08X for player %u\n", odf, id, senderId & 0xFFFF);
        }

        void ApplyPool(const uint8_t* buf)
        {
            HumanTeams teams{};
            TeamResources pool{};
            std::memcpy(&pool, buf + Policy::kNetHeaderLen, sizeof(pool));
            uint32_t ackCount = 0;
            uint32_t ackKeys[Policy::kMaxAcks] = {};
            uint32_t ackSeqs[Policy::kMaxAcks] = {};
            const uint8_t* acks = buf + Policy::kNetHeaderLen + sizeof(pool);
            std::memcpy(&ackCount, acks, sizeof(ackCount));
            for (unsigned i = 0; i < Policy::kMaxAcks; ++i)
            {
                std::memcpy(&ackKeys[i], acks + 4 + i * 8, 4);
                std::memcpy(&ackSeqs[i], acks + 8 + i * 8, 4);
            }
            // Our deltas the host has not applied yet stay on top of its pool,
            // so a pool sent before our spend arrived cannot refund it.
            g_InFlight.Ack(Policy::AckTable::Find(ackKeys, ackSeqs, ackCount, g_GuestKey));
            Policy::ResourceDelta mine = g_InFlight.Sum();
            mine.Add(g_PendingDelta);
            if (!mine.IsZero())
            {
                const int64_t scrap = static_cast<int64_t>(static_cast<int32_t>(pool.encodedScrap ^ kScrapXor)) + mine.scrap;
                pool.encodedScrap = static_cast<uint32_t>(scrap < 0 ? 0 : static_cast<int32_t>(scrap)) ^ kScrapXor;
                pool.maxScrap += mine.maxScrap;
                pool.pilots = (std::max)(0, pool.pilots + mine.pilots);
                pool.maxPilots += mine.maxPilots;
            }
            if (!ReadHumanTeams(teams) || !WriteTeamResources(teams.pointers[0], pool) ||
                !MirrorResourcesFromTeam(teams, 1))
                DisableForMirrorFailure();
        }

        void ApplyDelta(unsigned senderId, const uint8_t* buf)
        {
            int32_t delta[4] = {};
            std::memcpy(delta, buf + Policy::kNetHeaderLen, sizeof(delta));
            HumanTeams teams{};
            TeamResources pool{};
            if (!ReadHumanTeams(teams) || !ReadTeamResources(teams.pointers[0], pool))
            {
                DisableForMirrorFailure();
                return;
            }
            void* const team1 = reinterpret_cast<void*>(static_cast<uintptr_t>(teams.pointers[0]));
            {
                // Through the stock methods on Team 1, in the order that keeps a
                // raised cap ahead of the scrap it admits.
                ResourceMutationScope scope;
                if (delta[1])
                    g_OriginalAddMaxScrap(team1, delta[1]);
                if (delta[3])
                    g_OriginalAddMaxPilot(team1, delta[3]);
                const int32_t scrap = Policy::ClampDelta(static_cast<int32_t>(pool.encodedScrap ^ kScrapXor), delta[0]);
                if (scrap)
                    g_OriginalAddScrap(team1, scrap);
                TeamResources now{};
                if (delta[2] && ReadTeamResources(teams.pointers[0], now))
                {
                    const int32_t pilots = Policy::ClampDelta(now.pilots, delta[2]);
                    if (pilots)
                        g_OriginalAddPilot(team1, pilots);
                }
            }
            MirrorAfterMutation(teams, 1);
            uint32_t guestKey = 0;
            uint32_t seq = 0;
            std::memcpy(&guestKey, buf + Policy::kNetHeaderLen + sizeof(delta), sizeof(guestKey));
            std::memcpy(&seq, buf + Policy::kNetHeaderLen + sizeof(delta) + 4, sizeof(seq));
            g_Acks.Record(guestKey, seq);
            LogNet(L"[COOPPROD] player %u pool change: scrap %+d max %+d pilots %+d max %+d\n",
                   senderId & 0xFFFF, delta[0], delta[1], delta[2], delta[3]);
        }

        // --- Build effects on remote producers ('CP' kind 4) ----------------
        // A Recycler or Factory runs its build effect from Producer::Simulate
        // (0x005AC580, deploy state +0x228 == 2): while the build class at
        // +0x300 is set it plays the producer class's build effect and sound,
        // and Producer::UpdateBuild (0x005AEE30) counts +0x304 down and adds
        // construction blobs. Only the owner's copy ever starts a build, so on
        // every other machine the producer looks idle. The owner sends each of
        // its producers' build state (Policy::ShouldSendBuildState); the other
        // peers write the class and the time left onto their remote copy.
        //
        // When +0x304 runs out, UpdateBuild calls FinishBuild (vtable +0xA8)
        // at 0x005AEE7A, which builds the unit. On a remote copy that would be
        // a second, local unit beside the owner's, so before anything is
        // written the call is redirected (once, on the game thread) through
        // FinishBuildCallThunk: on a remote copy in a network game it clears
        // the build instead (the owner's unit arrives by replication); every
        // other caller reaches FinishBuild as before.
        //
        // Site contract at 0x005AEE7A (ProducerUpdateBuildFinishCall):
        //   0x005AEE72 mov eax,[ebp-0x58]   eax = this
        //   0x005AEE75 mov edx,[eax]        edx = vtable
        //   0x005AEE77 mov ecx,[ebp-0x58]   ecx = this
        //   0x005AEE7A mov eax,[edx+0xA8]   <- replaced: E8 rel32 (call thunk)
        //   0x005AEE80 call eax             <- replaced: 90 90 90
        //   0x005AEE82 jmp 0x005AEF4D       epilogue; eax is not read
        // Only the jbe at 0x005AEE70 (to 0x005AEE87) branches near the site;
        // nothing jumps into 0x005AEE7B-0x005AEE81. FinishBuild is thiscall
        // with no stack arguments, so the thunk tail-jumps to it and it returns
        // to 0x005AEE7F (the nops) as the stock call would.
        //
        // Producer::CancelBuild (0x005AED80) refunds the build's scrap and
        // pilots to the producer's Team whenever +0x300 is set, and stock calls
        // it on every machine's copy (a dead producer at the top of Simulate,
        // the producer cleanup 0x005AC200). A mirrored build never charged the
        // remote copy's Team, so its "is a build running" test is redirected
        // too (ProducerCancelBuildBusyCheck, 0x005AED8C):
        //   0x005AED86 mov [ebp-4],ecx / 0x005AED89 mov eax,[ebp-4]  eax = this
        //   0x005AED8C cmp dword [eax+0x300],0   <- replaced: E8 rel32 + 90 90
        //   0x005AED93 jne 0x005AED9C            refund path; else return al = 0
        // The thunk clears a remote copy's build first, then repeats the cmp,
        // so the flags the jne reads (ret leaves them alone) send a remote copy
        // down the no-refund branch. eax, ecx and edx are kept. Nothing jumps
        // into 0x005AED8D-0x005AED92. Stock remote copies never hold a build,
        // so for them nothing changes.
        constexpr uint32_t kBuildClassOffset = 0x300;
        constexpr uint32_t kBuildTimeLeftOffset = 0x304;
        // The mode list at +0x1A4 keeps the building item's index at +0x30
        // (0x004723B0); FinishBuild and CancelBuild set it to -1.
        constexpr uint32_t kBuildItemIndexOffset = 0x1A4 + 0x30;
        constexpr size_t kCancelCheckPatchLen = 7;
        constexpr uint32_t kGameObjectOwnerIdOffset = 0x18 + 0x62; // DistributedObject owner, u16
        // GameObject +0xF4 is its obj76; dead flag 0x200 in the obj76 flags (+0x14).
        constexpr uint32_t kObj76Offset = 0xF4;
        constexpr uint32_t kObj76FlagsOffset = 0x14;
        constexpr uint32_t kObj76DeadFlag = 0x200;
        constexpr uint8_t kLocalOwnership = 1;
        constexpr size_t kFinishCallPatchLen = 8;
        constexpr ULONGLONG kBuildScanPeriodMs = 200;
        constexpr size_t kMaxSceneObjects = 4096;
        constexpr size_t kMaxMirroredProducers = 32;

        struct SentBuildState
        {
            uint32_t id;
            uint32_t cls;
            float timeLeft; // as seen in the last scan
            ULONGLONG nextHeartbeat;
            uint32_t generation;
        };

        uint32_t g_ObjectListGlobal = 0;
        uint32_t g_FinishCallSite = 0;
        uint32_t g_CancelCheckSite = 0;
        bool g_FinishGuardTried = false;
        std::atomic<bool> g_FinishGuardInstalled{ false };
        bool g_SkipLogged = false;
        bool g_RefusedLogged = false;
        ULONGLONG g_NextBuildScan = 0;
        uint32_t g_ScanGeneration = 0;
        SentBuildState g_SentBuilds[kMaxMirroredProducers] = {};
        size_t g_SentBuildCount = 0;
        void* g_SceneObjects[kMaxSceneObjects] = {};

        bool IsRecyclerOrFactory(uint32_t object)
        {
            uint32_t vtable = 0;
            return ReadTeamField(object, 0, vtable) && vtable != 0 &&
                (vtable == g_RecyclerVtable || vtable == g_FactoryVtable);
        }

        // Ends a build on a copy: no class, no time, no building item.
        void ClearBuild(uint32_t address)
        {
            __try
            {
                *reinterpret_cast<float*>(address + kBuildTimeLeftOffset) = 0.0f;
                *reinterpret_cast<uint32_t*>(address + kBuildClassOffset) = 0;
                *reinterpret_cast<int32_t*>(address + kBuildItemIndexOffset) = -1;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        bool IsNetworkRemoteProducer(void* producer)
        {
            const uint32_t address = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(producer));
            uint8_t ownership = 0;
            return producer && !Hooks::IsSinglePlayerSession() &&
                HookEngine::ReadMemory(address + kGameObjectOwnershipOffset, &ownership, sizeof(ownership)) &&
                ownership == kRemoteCopyOwnership && IsRecyclerOrFactory(address);
        }

        // Called from FinishBuildCallThunk on the game thread; non-zero skips
        // FinishBuild. Not tied to g_Active: a build written while sharing was
        // on must never finish on a remote copy after it turns off.
        int __cdecl SkipRemoteFinishBuild(void* producer)
        {
            if (!IsNetworkRemoteProducer(producer))
                return 0;
            ClearBuild(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(producer)));
            if (!g_SkipLogged)
            {
                g_SkipLogged = true;
                LogCoop(L"[COOPPROD] remote producer %p reached the end of a mirrored build; "
                        L"cleared it instead of building a local unit\n", producer);
            }
            return 1;
        }

        // Called from CancelBuildCheckThunk: a remote copy's build is dropped
        // before CancelBuild tests it, so nothing is refunded.
        void __cdecl ClearRemoteBuildBeforeCancel(void* producer)
        {
            if (IsNetworkRemoteProducer(producer))
                ClearBuild(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(producer)));
        }

        using FnSkipRemoteFinish = int(__cdecl*)(void* producer);
        FnSkipRemoteFinish g_SkipRemoteFinishFn = &SkipRemoteFinishBuild;
        using FnClearRemoteBuild = void(__cdecl*)(void* producer);
        FnClearRemoteBuild g_ClearRemoteBuildFn = &ClearRemoteBuildBeforeCancel;

        __declspec(naked) void FinishBuildCallThunk()
        {
            __asm
            {
                push ecx                              // this
                push edx                              // vtable
                push ecx
                call dword ptr [g_SkipRemoteFinishFn]
                add  esp, 4
                pop  edx
                pop  ecx
                test eax, eax
                jnz  skip_finish
                jmp  dword ptr [edx + 0xA8]           // FinishBuild returns to the site's nops
            skip_finish:
                ret
            }
        }

        __declspec(naked) void CancelBuildCheckThunk()
        {
            __asm
            {
                push ecx
                push edx
                push eax                              // this
                push eax
                call dword ptr [g_ClearRemoteBuildFn]
                add  esp, 4
                pop  eax
                pop  edx
                pop  ecx
                cmp  dword ptr [eax + 0x300], 0       // the replaced instruction
                ret                                   // flags reach the jne at the site
            }
        }

        bool WriteCallPatch(uint32_t site, void* target, size_t len)
        {
            uint8_t patch[kFinishCallPatchLen] = { 0xE8, 0, 0, 0, 0, 0x90, 0x90, 0x90 };
            if (len < 5 || len > sizeof(patch))
                return false;
            const int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(target) - (site + 5));
            std::memcpy(patch + 1, &rel, sizeof(rel));
            return HookEngine::WriteMemory(site, patch, len);
        }

        // Game thread, first activation: binds both rows, then writes the call.
        void InstallFinishBuildGuard()
        {
            if (g_FinishGuardTried)
                return;
            g_FinishGuardTried = true;
            if (!ResolveEngineAddresses())
                return;
            // Literal names so patch_registration_tests can check them.
            g_ObjectListGlobal = HookEngine::ResolveNamedAddress("GameObject::objectList");
            const HookEngine::EngineRow rows[] = {
                { "ProducerUpdateBuildFinishCall", &g_FinishCallSite },
                { "ProducerCancelBuildBusyCheck", &g_CancelCheckSite },
            };
            if (!g_ObjectListGlobal || !HookEngine::BindEngineRows("CoopProductionBuildEffects", rows))
            {
                LogCoop(L"[COOPPROD] build effects on remote producers unavailable: an address did not resolve\n");
                return;
            }
            // Cancel first: until the finish call is written nothing is mirrored,
            // so a cancel guard alone changes nothing.
            if (!WriteCallPatch(g_CancelCheckSite, reinterpret_cast<void*>(&CancelBuildCheckThunk),
                                kCancelCheckPatchLen) ||
                !WriteCallPatch(g_FinishCallSite, reinterpret_cast<void*>(&FinishBuildCallThunk),
                                kFinishCallPatchLen))
            {
                LogCoop(L"[COOPPROD] build effects on remote producers unavailable: a call was not written\n");
                return;
            }
            g_FinishGuardInstalled.store(true, std::memory_order_release);
            LogCoop(L"[COOPPROD] remote producers neither finish nor refund builds (0x%08X, 0x%08X); "
                    L"build effects mirrored\n", g_FinishCallSite, g_CancelCheckSite);
        }

        size_t SnapshotSceneObjects()
        {
            size_t count = 0;
            __try
            {
                const uint8_t* vec = *reinterpret_cast<uint8_t* const*>(g_ObjectListGlobal);
                if (!vec)
                    return 0;
                void* const* first = *reinterpret_cast<void* const* const*>(vec);
                void* const* last = *reinterpret_cast<void* const* const*>(vec + 4);
                if (!first || last < first)
                    return 0;
                size_t available = static_cast<size_t>(last - first);
                if (available > kMaxSceneObjects)
                    available = kMaxSceneObjects;
                for (size_t i = 0; i < available; ++i)
                    if (first[i])
                        g_SceneObjects[count++] = first[i];
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 0;
            }
            return count;
        }

        bool SendBuildState(uint32_t id, uint32_t cls, float timeLeft)
        {
            uint8_t packet[Policy::kNetBuildStateLen] = {};
            WriteHeader(packet, Policy::kNetBuildState);
            std::memcpy(packet + Policy::kNetHeaderLen, &id, sizeof(id));
            if (cls && !HookEngine::ReadMemory(cls + kClassOdfNameOffset, packet + Policy::kNetHeaderLen + 4,
                                               kClassOdfNameMax))
                return false;
            std::memcpy(packet + Policy::kNetHeaderLen + 4 + kClassOdfNameMax, &timeLeft, sizeof(timeLeft));
            return NetSend(packet, sizeof(packet));
        }

        struct LocalProducerState
        {
            uint32_t id;
            uint32_t cls;
            float timeLeft;
        };

        // One SEH-guarded pass of direct reads per scene object instead of a
        // ReadProcessMemory syscall per field: the scan visits every object.
        bool ReadLocalProducerState(uint32_t object, LocalProducerState& out)
        {
            if (object < 0x10000)
                return false;
            __try
            {
                const uint32_t vtable = *reinterpret_cast<const uint32_t*>(object);
                if (vtable == 0 || (vtable != g_RecyclerVtable && vtable != g_FactoryVtable))
                    return false;
                if (*reinterpret_cast<const uint8_t*>(object + kGameObjectOwnershipOffset) != kLocalOwnership)
                    return false;
                const uint32_t teamNumber = *reinterpret_cast<const uint32_t*>(object + kGameObjectTeamNumberOffset);
                if (!Policy::IsHumanTeam(static_cast<int>(teamNumber)))
                    return false;
                const uint32_t obj76 = *reinterpret_cast<const uint32_t*>(object + kObj76Offset);
                if (obj76 < 0x10000 ||
                    (*reinterpret_cast<const uint32_t*>(obj76 + kObj76FlagsOffset) & kObj76DeadFlag) != 0)
                    return false;
                out.id = *reinterpret_cast<const uint32_t*>(object + kGameObjectNetIdOffset);
                out.cls = *reinterpret_cast<const uint32_t*>(object + kBuildClassOffset);
                out.timeLeft = *reinterpret_cast<const float*>(object + kBuildTimeLeftOffset);
                return out.id != 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Game thread, 5 Hz while sharing is active: this machine's own live
        // Recyclers and Factories of human teams.
        void TickBuildStateSend()
        {
            const ULONGLONG now = GetTickCount64();
            if (!g_FinishGuardInstalled.load(std::memory_order_acquire) || now < g_NextBuildScan)
                return;
            g_NextBuildScan = now + kBuildScanPeriodMs;
            const uint32_t generation = ++g_ScanGeneration;
            const size_t count = SnapshotSceneObjects();
            for (size_t i = 0; i < count; ++i)
            {
                const uint32_t object = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_SceneObjects[i]));
                LocalProducerState state{};
                if (!ReadLocalProducerState(object, state))
                    continue;
                const uint32_t id = state.id, cls = state.cls;
                const float timeLeft = state.timeLeft;

                size_t slot = g_SentBuildCount;
                for (size_t s = 0; s < g_SentBuildCount; ++s)
                    if (g_SentBuilds[s].id == id)
                        slot = s;
                const bool known = slot < g_SentBuildCount;
                if (!known && g_SentBuildCount == kMaxMirroredProducers)
                    continue;
                const uint32_t lastClass = known ? g_SentBuilds[slot].cls : 0;
                const float lastTimeLeft = known ? g_SentBuilds[slot].timeLeft : 0.0f;
                const ULONGLONG nextHeartbeat = known ? g_SentBuilds[slot].nextHeartbeat : 0;
                if (Policy::ShouldSendBuildState(known, lastClass, cls, lastTimeLeft, timeLeft, now,
                                                 nextHeartbeat) &&
                    SendBuildState(id, cls, Policy::ClampMirroredBuildTime(timeLeft)))
                {
                    if (!known)
                        slot = g_SentBuildCount++;
                    g_SentBuilds[slot].id = id;
                    g_SentBuilds[slot].cls = cls;
                    g_SentBuilds[slot].nextHeartbeat = now + Policy::kBuildStateHeartbeatMs;
                }
                if (slot < g_SentBuildCount)
                {
                    g_SentBuilds[slot].timeLeft = timeLeft;
                    g_SentBuilds[slot].generation = generation;
                }
            }
            // Forget producers that are gone or no longer ours.
            size_t kept = 0;
            for (size_t s = 0; s < g_SentBuildCount; ++s)
                if (g_SentBuilds[s].generation == generation)
                    g_SentBuilds[kept++] = g_SentBuilds[s];
            g_SentBuildCount = kept;
        }

        // Receiver side: the sender's build state onto our remote copy.
        void ApplyBuildState(unsigned senderId, const uint8_t* buf)
        {
            uint32_t id = 0;
            std::memcpy(&id, buf + Policy::kNetHeaderLen, sizeof(id));
            char odf[kClassOdfNameMax + 1] = {};
            std::memcpy(odf, buf + Policy::kNetHeaderLen + 4, kClassOdfNameMax);
            float timeLeft = 0.0f;
            std::memcpy(&timeLeft, buf + Policy::kNetHeaderLen + 4 + kClassOdfNameMax, sizeof(timeLeft));

            void* object = nullptr;
            __try
            {
                object = g_NetGetGameObject(id);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                object = nullptr;
            }
            const uint32_t address = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(object));
            uint8_t ownership = 0;
            uint16_t ownerId = 0;
            uint32_t obj76 = 0;
            uint32_t flags = kObj76DeadFlag;
            if (!object || !IsRecyclerOrFactory(address) ||
                !HookEngine::ReadMemory(address + kGameObjectOwnershipOffset, &ownership, sizeof(ownership)) ||
                !HookEngine::ReadMemory(address + kGameObjectOwnerIdOffset, &ownerId, sizeof(ownerId)) ||
                !ReadTeamField(address, kObj76Offset, obj76) ||
                !ReadTeamField(obj76, kObj76FlagsOffset, flags) || (flags & kObj76DeadFlag) != 0)
                return;
            const uint16_t sender = static_cast<uint16_t>(senderId & 0xFFFF);
            if (!Policy::AcceptBuildState(g_FinishGuardInstalled.load(std::memory_order_acquire),
                                          ownership == kRemoteCopyOwnership, ownerId, sender))
            {
                if (!g_RefusedLogged)
                {
                    g_RefusedLogged = true;
                    LogCoop(L"[COOPPROD] build state for producer 0x%08X from player %u refused: "
                            L"ownership %u, owner %u\n", id, static_cast<unsigned>(sender),
                            static_cast<unsigned>(ownership), static_cast<unsigned>(ownerId));
                }
                return;
            }

            uint32_t cls = 0;
            if (odf[0])
            {
                void* found = nullptr;
                __try
                {
                    found = g_FindClass(odf);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    found = nullptr;
                }
                cls = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(found));
                if (!cls)
                    return;
            }
            if (!cls)
            {
                ClearBuild(address);
                return;
            }
            const float time = Policy::ClampMirroredBuildTime(timeLeft);
            __try
            {
                // Time first: Simulate reads the class as "building".
                *reinterpret_cast<float*>(address + kBuildTimeLeftOffset) = time;
                *reinterpret_cast<uint32_t*>(address + kBuildClassOffset) = cls;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        bool NetReceive(unsigned senderId, const unsigned char* buf, unsigned len)
        {
            // Our tag: a short or other-version message is dropped, never
            // passed on to the stock dispatcher.
            if (len < Policy::kNetHeaderLen || buf[2] != Policy::kNetVersion)
            {
                LogNet(L"[COOPPROD] dropped a 'CP' message from player %u: version %u, length %u (ours: %u)\n",
                       senderId & 0xFFFF, len >= 3 ? buf[2] : 0u, len, static_cast<unsigned>(Policy::kNetVersion));
                return true;
            }
            const uint8_t kind = buf[3];
            const unsigned expected = Policy::NetMessageLength(kind);
            if (!expected || len < expected)
                return true; // our tag, but malformed: drop it
            if (!g_Active.load(std::memory_order_acquire) ||
                !Policy::AcceptNetMessage(kind, IsNetworkHost(), IsSenderHost(senderId)))
                return true;
            switch (kind)
            {
            case Policy::kNetBuild: ApplyBuild(senderId, buf); break;
            case Policy::kNetPool: ApplyPool(buf); break;
            case Policy::kNetDelta: ApplyDelta(senderId, buf); break;
            case Policy::kNetBuildState: ApplyBuildState(senderId, buf); break;
            default: break;
            }
            return true;
        }

        // --- Selection gate for host producers on a guest ---------------------
        // Every Craft's vtable slot 14 (+0x38) is CanCommand 0x004DBC80, which
        // gates SelectOne/SelectAdd/BroadcastMode. A guest's remote copy of a
        // host producer keeps a stale current-command record (its priority at
        // +0xA8 is never refreshed), so stock refuses it and the guest can
        // neither select it nor pick a build. While sharing is active the
        // Producer/Recycler/Factory slots accept an allied human team's remote
        // copy that is alive; everything else stays stock.
        using FnCanCommand = bool(__thiscall*)(void* object);
        constexpr const char* kCanCommandSlotRows[3] = {
            "ProducerCanCommandSlot", "RecyclerCanCommandSlot", "FactoryCanCommandSlot" };
        FnCanCommand g_StockCanCommand = nullptr;
        bool g_CanCommandSlotsTried = false;

        bool __fastcall CoopCanCommandHook(void* self, void* /*edx*/)
        {
            const bool stock = g_StockCanCommand && g_StockCanCommand(self);
            if (stock || !self || !g_Active.load(std::memory_order_acquire))
                return stock;
            const uint32_t address = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(self));
            uint8_t ownership = 0;
            uint32_t obj76 = 0;
            uint32_t flags = kObj76DeadFlag;
            uint32_t teamNumber = 0;
            uint32_t localObject = 0;
            if (!HookEngine::ReadMemory(address + kGameObjectOwnershipOffset, &ownership, sizeof(ownership)) ||
                ownership != kRemoteCopyOwnership ||
                !ReadTeamField(address, kObj76Offset, obj76) ||
                !ReadTeamField(obj76, kObj76FlagsOffset, flags) || (flags & kObj76DeadFlag) != 0 ||
                !ReadTeamField(address, kGameObjectTeamNumberOffset, teamNumber) ||
                !Policy::IsHumanTeam(static_cast<int>(teamNumber)) ||
                !HookEngine::ReadMemory(g_UserObjectGlobal, &localObject, sizeof(localObject)) ||
                localObject == address)
                return false;
            HumanTeams teams{};
            const int localTeam = LocalPlayerTeamNumber();
            if (!Policy::IsHumanTeam(localTeam) || localTeam == static_cast<int>(teamNumber) || !ReadHumanTeams(teams))
                return false;
            uint32_t localAllies = 0;
            uint32_t targetAllies = 0;
            return ReadTeamField(teams.pointers[localTeam - 1], kTeamAlliesOffset, localAllies) &&
                ReadTeamField(teams.pointers[teamNumber - 1], kTeamAlliesOffset, targetAllies) &&
                Policy::AreMutuallyAllied(localTeam, static_cast<int>(teamNumber), localAllies, targetAllies);
        }

        // Game thread, first activation. Binds all three slots before writing
        // any, and writes only a slot that still holds stock CanCommand.
        void InstallCanCommandSlots()
        {
            if (g_CanCommandSlotsTried)
                return;
            g_CanCommandSlotsTried = true;
            uint32_t slots[3] = {};
            const HookEngine::EngineRow rows[] = {
                { kCanCommandSlotRows[0], &slots[0] },
                { kCanCommandSlotRows[1], &slots[1] },
                { kCanCommandSlotRows[2], &slots[2] },
            };
            if (!HookEngine::BindEngineRows("CoopProductionCanCommand", rows) ||
                slots[0] != g_ProducerVtable + 0x38 || slots[1] != g_RecyclerVtable + 0x38 ||
                slots[2] != g_FactoryVtable + 0x38)
            {
                LogCoop(L"[COOPPROD] CanCommand slots unbound; guests cannot select host producers\n");
                return;
            }
            uint32_t stock = 0;
            if (!HookEngine::ReadMemory(slots[0], &stock, sizeof(stock)) || stock < 0x10000)
                return;
            g_StockCanCommand = reinterpret_cast<FnCanCommand>(static_cast<uintptr_t>(stock));
            int written = 0;
            for (int i = 0; i < 3; ++i)
            {
                uint32_t current = 0;
                if (!HookEngine::ReadMemory(slots[i], &current, sizeof(current)) || current != stock)
                {
                    LogCoop(L"[COOPPROD] %hs holds 0x%08X, not stock 0x%08X; left alone\n", kCanCommandSlotRows[i],
                            current, stock);
                    continue;
                }
                if (Hooks::WritePointerValue(slots[i], reinterpret_cast<void*>(&CoopCanCommandHook)))
                    ++written;
            }
            LogCoop(L"[COOPPROD] allied producer selection gate on %d of 3 producer vtables\n", written);
        }

        // Live-test seam (OPENSHIM_TEST_COOPPROD_PICK=<odf>): when the local
        // selection changes to a producer, pick <odf> on it through the same
        // SetActiveMode hook a player's click reaches, so a harness can drive
        // a guest's pick with exu.SelectOne and no focused input.
        using FnGetObj = void*(__cdecl*)(uint32_t handle);
        constexpr uint32_t kControlPanelSelectListOffset = 0x1C;
        char g_TestPickOdf[kClassOdfNameMax + 1] = {};
        int g_TestPickState = -1; // -1 unread, 0 off, 1 armed
        uint32_t g_TestPickLastHandle = 0;

        void TickTestPick()
        {
            if (g_TestPickState < 0)
            {
                const DWORD n = GetEnvironmentVariableA("OPENSHIM_TEST_COOPPROD_PICK", g_TestPickOdf,
                                                        sizeof(g_TestPickOdf));
                g_TestPickState = (n > 0 && n < sizeof(g_TestPickOdf)) ? 1 : 0;
                if (g_TestPickState)
                    LogCoop(L"[COOPPROD] test pick armed: \"%hs\" on each newly selected producer\n", g_TestPickOdf);
            }
            if (g_TestPickState != 1)
                return;
            int32_t selected = 0;
            uint32_t handle = 0;
            if (!HookEngine::ReadMemory(g_ControlPanel + kControlPanelSelectionCountOffset, &selected, sizeof(selected)) ||
                selected <= 0 ||
                !HookEngine::ReadMemory(g_ControlPanel + kControlPanelSelectListOffset, &handle, sizeof(handle)))
                handle = 0;
            if (handle == g_TestPickLastHandle)
                return;
            g_TestPickLastHandle = handle;
            LogCoop(L"[COOPPROD] test pick: selection now %d, first handle 0x%08X\n", selected, handle);
            const uint32_t getObj = HookEngine::EngineAddress("GameObjectHandleGetObj");
            if (!handle || !getObj)
                return;
            void* object = nullptr;
            void* cls = nullptr;
            __try
            {
                object = reinterpret_cast<FnGetObj>(getObj)(handle);
                cls = g_FindClass(g_TestPickOdf);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                object = nullptr;
            }
            const uint32_t address = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(object));
            if (!object || !cls || !IsProducerFamily(address))
            {
                LogCoop(L"[COOPPROD] test pick skipped: object=%p class=%p producer=%d\n", object, cls,
                        object ? (IsProducerFamily(address) ? 1 : 0) : 0);
                return;
            }
            const bool result = ProducerSetActiveModeHook(object, nullptr,
                                                          static_cast<int>(reinterpret_cast<uintptr_t>(cls)));
            LogCoop(L"[COOPPROD] test pick \"%hs\" on handle 0x%08X returned %d\n", g_TestPickOdf, handle,
                    result ? 1 : 0);
        }

        // Game thread, every frame while sharing is active.
        void TickNetworkSync(const HumanTeams& teams)
        {
            if (!ResolveNetAddresses())
                return;
            if (!g_NetHandlerRegistered)
            {
                g_NetHandlerRegistered = NetTagDispatch::RegisterNetTagHandler(Policy::kNetTag, &NetReceive);
                if (!g_NetHandlerRegistered)
                {
                    if (!g_NetFailureLogged)
                    {
                        g_NetFailureLogged = true;
                        LogCoop(L"[COOPPROD] network sync unavailable: tag handler not registered\n");
                    }
                    return;
                }
                LogCoop(L"[COOPPROD] network sync ready\n");
            }
            TickTestPick();
            TickBuildStateSend();

            if (IsNetworkHost())
            {
                TeamResources pool{};
                if (!ReadTeamResources(teams.pointers[0], pool))
                    return;
                uint8_t packet[Policy::kNetPoolLen] = {};
                WriteHeader(packet, Policy::kNetPool);
                uint8_t* body = packet + Policy::kNetHeaderLen;
                std::memcpy(body, &pool, sizeof(pool));
                const uint32_t ackCount = Policy::kMaxAcks;
                std::memcpy(body + sizeof(pool), &ackCount, sizeof(ackCount));
                for (unsigned i = 0; i < Policy::kMaxAcks; ++i)
                {
                    std::memcpy(body + sizeof(pool) + 4 + i * 8, &g_Acks.key[i], 4);
                    std::memcpy(body + sizeof(pool) + 8 + i * 8, &g_Acks.seq[i], 4);
                }
                // On a change to the pool or an ack, else every 2 s.
                const ULONGLONG now = GetTickCount64();
                if (g_PoolSentOnce && now < g_NextPoolHeartbeat &&
                    std::memcmp(packet, g_LastPoolPacket, sizeof(packet)) == 0)
                    return;
                if (NetSend(packet, sizeof(packet)))
                {
                    std::memcpy(g_LastPoolPacket, packet, sizeof(packet));
                    g_PoolSentOnce = true;
                    g_NextPoolHeartbeat = now + kPoolHeartbeatMs;
                }
                return;
            }

            const Policy::ResourceDelta pending = g_PendingDelta;
            if (pending.IsZero() || g_InFlight.count == Policy::InFlightDeltas::kCapacity)
                return; // nothing to send, or wait for the host to catch up
            if (!g_GuestKey)
            {
                // Names this guest in the host's acks; no net id is needed.
                g_GuestKey = static_cast<uint32_t>(GetTickCount64()) ^ (GetCurrentProcessId() * 2654435761u);
                if (!g_GuestKey)
                    g_GuestKey = 1;
            }
            const uint32_t seq = g_DeltaSeq + 1;
            uint8_t packet[Policy::kNetDeltaLen] = {};
            WriteHeader(packet, Policy::kNetDelta);
            const int32_t values[4] = { pending.scrap, pending.maxScrap, pending.pilots, pending.maxPilots };
            std::memcpy(packet + Policy::kNetHeaderLen, values, sizeof(values));
            std::memcpy(packet + Policy::kNetHeaderLen + sizeof(values), &g_GuestKey, 4);
            std::memcpy(packet + Policy::kNetHeaderLen + sizeof(values) + 4, &seq, 4);
            if (NetSend(packet, sizeof(packet)))
            {
                g_DeltaSeq = seq;
                g_InFlight.Push(seq, pending);
                g_PendingDelta = Policy::ResourceDelta{};
                LogNet(L"[COOPPROD] sent own-team change %u to host: scrap %+d max %+d pilots %+d max %+d\n",
                       seq, values[0], values[1], values[2], values[3]);
            }
        }

        void ResetNetworkSync()
        {
            g_PendingDelta = Policy::ResourceDelta{};
            g_InFlight = Policy::InFlightDeltas{};
            g_Acks = Policy::AckTable{};
            g_DeltaSeq = 0;
            g_GuestKey = 0; // a fresh key, so a host's acks from before cannot match
            g_PoolSentOnce = false;
            g_NextPoolHeartbeat = 0;
            g_SentBuildCount = 0; // net ids are reused by the next mission
            g_NextBuildScan = 0;
        }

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
        // A guest's Team 1 is the host's pool as last received; only the host
        // mirrors its own Team 1 outward here.
        if (!MirrorResourcesFromTeam(teams, 1))
        {
            DisableForMirrorFailure();
            return;
        }
        g_StatusLogWritten.store(false, std::memory_order_release);
        g_Active.store(true, std::memory_order_release);
        InstallCanCommandSlots();
        InstallFinishBuildGuard();
        TickNetworkSync(teams);
    }

    bool CoopProductionAddScrap(void* team, int amount)
    {
        if (!g_OriginalAddScrap || !team)
            return false;
        AddScrapDetour(team, nullptr, amount);
        return true;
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
        ResetNetworkSync();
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

    bool Hooks::CoopProductionForwardBuildPick(void* producer, uint32_t mode)
    {
        if (!producer || mode < 0x1b || !g_Active.load(std::memory_order_acquire) ||
            !ResolveEngineAddresses() || !ResolveNetAddresses())
            return false;
        const uint32_t address = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(producer));
        uint8_t ownership = 0;
        uint32_t id = 0;
        char odf[kClassOdfNameMax] = {};
        if (!IsProducerFamily(address) ||
            !HookEngine::ReadMemory(address + kGameObjectOwnershipOffset, &ownership, sizeof(ownership)) ||
            ownership != kRemoteCopyOwnership)
        {
            LogNet(L"[COOPPROD] pick on 0x%08X stays local (ownership %u)\n", address, ownership);
            return false; // our own producer: the stock pick builds it here
        }
        if (!HookEngine::ReadMemory(address + kGameObjectNetIdOffset, &id, sizeof(id)) || id == 0 ||
            !HookEngine::ReadMemory(mode + kClassOdfNameOffset, odf, sizeof(odf)) || odf[0] == '\0')
        {
            LogNet(L"[COOPPROD] pick on remote 0x%08X not sent: net id 0x%08X or class name unreadable\n", address, id);
            return false;
        }

        uint8_t packet[Policy::kNetBuildLen] = {};
        WriteHeader(packet, Policy::kNetBuild);
        std::memcpy(packet + Policy::kNetHeaderLen, &id, sizeof(id));
        std::memcpy(packet + Policy::kNetHeaderLen + 4, odf, sizeof(odf));
        const bool sent = NetSend(packet, sizeof(packet));
        LogNet(L"[COOPPROD] build \"%.8hs\" on remote producer 0x%08X %ls\n", odf, id,
               sent ? L"sent to its owner" : L"could not be sent");
        // Handled either way: a remote copy's own nextCmd builds nothing.
        return true;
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
