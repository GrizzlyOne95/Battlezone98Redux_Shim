// techbuilding.cpp
// classLabel = "techbuilding" (issue #1102; modder reference Docs/TECHBUILDING.md,
// RE notes Docs/TECHBUILDING_RE.md, pure rules include/techbuilding_policy.h).
//
// A techbuilding ODF aliases the plain BuildingClass descriptor (signature
// 'BLDG' kept, only the label pointer at class+0x18 is swapped, as
// servicedepot does) and reads [TechBuildingClass] at BuildClass. While a team
// owns a live techbuilding (powered, when requirePower = 1, by the stock
// ClosestPower query), the building:
//   1. provides its ODF name to [GameObjectClass] requireName prerequisites:
//      unmet entries are greyed after the stock UpdateModeList (Producer,
//      Recycler, Factory, ConstructionRig through producer_build_menu.cpp; the
//      Armory through its own vtable slot 23 here), refused in the shared
//      Producer::StartBuild detour (human teams; a mission script's Build /
//      BuildAt order bypasses), and hidden from the AI planner by clearing
//      the AI prereq "buildable now" byte after AiPrereqRecompute;
//   2. swaps upgradeFrom units for upgradeTo at the three production
//      GameObjectClass::Build calls (Producer::FinishBuild x2, APC soldier
//      deploy), for human teams only (V1: AI construction counts key on the
//      type they ordered);
//   3. adds pilotRate pilots every pilotInterval seconds of simulation while
//      the team has a barracks (Building::Simulate, vtable slot 15).
// A techbuilding whose SDF has animation index 4 plays it from creation, as
// animbuilding does (BuildingClass create, class vtable slot 1).
// Network games: stock behaviour unless the mission opts in
// (OpenShimSetTechBuildingNetworkEnabled) or MpGateLiftActive(). The
// animation alone is not gated; see BuildingCreateHook.
// Every address comes from scripts/patches.json; a missing row stands its
// piece down (the classLabel itself needs the core rows).

#include "techbuilding.h"

#include "bzr_hooks_internal.h"
#include "bzr_object_layout.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "os_version_handshake.h"
#include "producer_start_build_hook.h"
#include "shim_log.h"
#include "techbuilding_policy.h"
#include "tracked_vehicle_physics.h"

#include <Windows.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace BZROpenShim
{
    namespace
    {
        namespace Policy = TechBuildingPolicy;

        constexpr char kComponent[] = "TECHBLDG";
        constexpr char kTechBuildingClassLabel[] = "techbuilding";
        constexpr char kBuildingClassLabel[] = "i76building";
        constexpr char kKillSwitch[] = "OPENSHIM_DISABLE_TECH_BUILDING";

        constexpr int kTeamCount = 16;

        // GameObjectClass (GOG Redux 2.2.301).
        constexpr size_t kClassLabelOffset = 0x18;
        constexpr size_t kClassPackedNameOffset = 0x30;

        // GameObject.
        constexpr size_t kObjObj76Offset = ObjectLayout::kGameObjectObj76;   // 0xF4
        constexpr size_t kObj76FlagsOffset = 0x14;
        constexpr uint32_t kDeadMask = 0x01000200u;   // as mp_splinter_sync; ClosestPower tests 0x200
        constexpr size_t kObjClassOffset = 0xF8;
        constexpr size_t kObjPositionOffset = 0x108;  // ClosestPower's pos argument (CommTower, TurretCraft)
        constexpr size_t kObjTeamOffset = ObjectLayout::kGameObjectActualTeam; // 0x174
        constexpr size_t kObjOwnershipTypeOffset = 0x18 + 0x68;
        constexpr uint8_t kOwnershipRemote = 2;
        constexpr size_t kObjModeListOffset = 0x1A4;
        constexpr size_t kModeListEnabledOffset = 0x2C;
        constexpr uint32_t kModeLastNamed = 0x1A;     // larger mode values are GameObjectClass*
        constexpr size_t kMaxObjects = 4096;

        // AI tables (rows AiTeamData / AiPrereqTable / AiUnitTypeAt / AiBuildingTypeLoop).
        constexpr uintptr_t kAiTeamControlStride = 0x1E0;
        constexpr uintptr_t kAiPrereqStride = 0x9C;
        constexpr uintptr_t kAiPrereqBuildableOffset = 0x6C;
        constexpr uintptr_t kAiBuildingRecordStride = 0x80;
        constexpr uintptr_t kAiBuildingRecordNameOffset = 0x40;
        constexpr int kAiMaxTypes = 4096;

        // Vtable slots.
        constexpr size_t kSimulateSlot = 15;
        constexpr size_t kUpdateModeListSlot = 23;
        constexpr size_t kClassCreateSlot = 1;

        // The SDF animation index AnimBuilding starts in its constructor.
        constexpr int kIdleAnimIndex = 4;

        constexpr ULONGLONG kRefreshIntervalMs = 250;
        constexpr DWORD kLogIntervalMs = 2000;

        using FnSimulate = void (__thiscall*)(void*, float);
        using FnUpdateModeList = void (__thiscall*)(void*);
        using FnClassCreate = void* (__thiscall*)(void*, void*);
        using FnAnimObjStart = int (__cdecl*)(void*, int, int*);
        using FnClosestPower = uint32_t (__cdecl*)(const float*, int, uint32_t);
        using FnScriptAddPilot = int (__cdecl*)(int, int);
        using FnAiPrereqRecompute = void (__cdecl*)(int);
        using FnLuaBuild = void (__cdecl*)(uint32_t, const char*, int);
        using FnLuaBuildAt = void (__cdecl*)(uint32_t, const char*, uint32_t, int);
        using FnGetPrereq = uint16_t (__cdecl*)(void*);
        using FnFindClassByName = void* (__cdecl*)(const char*);
        using FnBuild = void* (__thiscall*)(void*, void*, int, int, int, void*);
        using FnOpenScope = void (__thiscall*)(void*, const char*);
        using FnRawGet = const char* (__thiscall*)(void*, uint32_t, uint32_t);
        using FnPopScope = void (__thiscall*)(void*);

        // --- install state ---------------------------------------------------
        bool g_Installed = false;        // core: label, ODF keys, object walk, Simulate tick
        bool g_InstallAttempted = false;
        bool g_PowerBound = false;
        bool g_AiTeamsBound = false;
        bool g_AiGateInstalled = false;
        bool g_ScriptBypassInstalled = false;
        bool g_SwapInstalled = false;
        bool g_ApcNullGuardAttempted = false;
        bool g_ApcNullGuardInstalled = false;
        bool g_ApcNullSoldierLogged = false;
        bool g_TrickleBound = false;
        bool g_ArmoryHooked = false;
        bool g_AnimHooked = false;
        bool g_StartBuildHooked = false;
        bool g_StartBuildTried = false;
        bool g_MpOwnershipBound = false;

        uintptr_t g_ObjectListGlobal = 0;
        uintptr_t g_TeamPointerTable = 0;
        uintptr_t g_AiTeamTable = 0;
        uintptr_t g_AiTeamData = 0;
        uintptr_t g_AiPrereqTable = 0;
        uintptr_t g_AiPrereqCount = 0;
        uintptr_t g_AiRecomputeGuard = 0;   // byte the stock recompute tests first
        uintptr_t g_AiUnitVector = 0;
        uintptr_t g_AiUnitCount = 0;
        uintptr_t g_AiBuildingTable = 0;
        uintptr_t g_AiBuildingCount = 0;

        FnSimulate g_OriginalBuildingSimulate = nullptr;
        FnUpdateModeList g_OriginalArmoryUpdateModeList = nullptr;
        FnClassCreate g_OriginalBuildingCreate = nullptr;
        FnAnimObjStart g_AnimStart = nullptr;
        FnClosestPower g_ClosestPower = nullptr;
        FnScriptAddPilot g_ScriptAddPilot = nullptr;
        FnAiPrereqRecompute g_OriginalAiRecompute = nullptr;
        FnLuaBuild g_OriginalLuaBuild = nullptr;
        FnLuaBuildAt g_OriginalLuaBuildAt = nullptr;
        FnGetPrereq g_GetPrereq = nullptr;
        FnFindClassByName g_FindClass = nullptr;
        FnBuild g_Build = nullptr;
        FnOpenScope g_OpenScope = nullptr;
        FnRawGet g_RawGet = nullptr;
        FnPopScope g_PopScope = nullptr;

        InlineDetour32 g_AiRecomputeDetour;
        InlineDetour32 g_LuaBuildDetour;
        InlineDetour32 g_LuaBuildAtDetour;

        // --- feature state (game thread) --------------------------------------
        // Set once any techbuilding class is built. Until then nothing reads
        // requirements, so a session without techbuilding content stays stock.
        bool g_AnyTech = false;
        bool g_MpOptIn = false;
        thread_local bool g_BuildPending = false;

        // [TechBuildingClass] per normalized packed ODF name. Kept across
        // missions: the engine builds a class once per load and re-runs
        // BuildClass (and so this parse) when it rebuilds one.
        SRWLOCK g_ConfigLock = SRWLOCK_INIT;
        std::unordered_map<uint64_t, Policy::TechConfig> g_TechConfigs;

        // [GameObjectClass] requirements per normalized packed ODF name, read
        // lazily; index -1 = none. Cleared per mission.
        std::unordered_map<uint64_t, int> g_RequirementIndex;
        std::vector<Policy::Requirements> g_Requirements;

        struct ObjState
        {
            uint32_t powerSource = 0;
            float pilotTimer = 0.0f;
            bool active = false;
            bool seen = false;
        };
        std::unordered_map<uintptr_t, ObjState> g_Objects;

        // Active provider names per team, sorted. Rebuilt by RefreshTeams().
        std::vector<uint64_t> g_TeamActive[kTeamCount];
        ULONGLONG g_LastRefreshMs = 0;
        bool g_InRefresh = false;

        // Script build orders (handle -> class) allowed past StartBuild once.
        std::unordered_map<uint32_t, void*> g_ScriptOrders;
        // Last greyed state per (producer handle, menu slot): the menu decision log is change-only.
        std::unordered_map<uint64_t, bool> g_MenuDecisions;
        // upgradeTo class per packed name, per mission.
        std::unordered_map<uint64_t, void*> g_SwapClasses;

        DWORD g_LastRejectLog = 0;
        DWORD g_LastSwapLog = 0;

        bool IsKillSwitchSet()
        {
            char buf[8] = {};
            const DWORD n = GetEnvironmentVariableA(kKillSwitch, buf, static_cast<DWORD>(sizeof(buf)));
            return n > 0 && buf[0] != '0';
        }

        bool Active()
        {
            if (!g_Installed)
                return false;
            return Policy::ShouldTechBuildingRun(!Hooks::IsSinglePlayerSession(), g_MpOptIn,
                                                 OsVersionHandshake::MpGateLiftActive());
        }

        bool RateLimit(DWORD& last)
        {
            const DWORD now = GetTickCount();
            if (last != 0 && now - last < kLogIntervalMs)
                return false;
            last = now;
            return true;
        }

        // --- safe reads ------------------------------------------------------

        bool ReadU32(uintptr_t address, uint32_t& out)
        {
            __try
            {
                out = *reinterpret_cast<const uint32_t*>(address);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool ReadU64(uintptr_t address, uint64_t& out)
        {
            __try
            {
                out = *reinterpret_cast<const uint64_t*>(address);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Raw (original case) and normalized packed ODF name of a class.
        bool ReadClassName(const void* objectClass, uint64_t& raw, uint64_t& normalized)
        {
            if (!objectClass ||
                !ReadU64(reinterpret_cast<uintptr_t>(objectClass) + kClassPackedNameOffset, raw))
                return false;
            normalized = Policy::NormalizePacked(raw);
            return normalized != 0;
        }

        bool IsTechClass(const void* objectClass)
        {
            uint32_t label = 0;
            return objectClass &&
                ReadU32(reinterpret_cast<uintptr_t>(objectClass) + kClassLabelOffset, label) &&
                label == static_cast<uint32_t>(reinterpret_cast<uintptr_t>(kTechBuildingClassLabel));
        }

        void* ObjectClass(const void* obj)
        {
            uint32_t cls = 0;
            if (!obj || !ReadU32(reinterpret_cast<uintptr_t>(obj) + kObjClassOffset, cls))
                return nullptr;
            return reinterpret_cast<void*>(static_cast<uintptr_t>(cls));
        }

        int ObjectTeam(const void* obj)
        {
            uint32_t team = 0;
            if (!obj || !ReadU32(reinterpret_cast<uintptr_t>(obj) + kObjTeamOffset, team) ||
                team >= static_cast<uint32_t>(kTeamCount))
                return -1;
            return static_cast<int>(team);
        }

        bool IsAlive(const void* obj)
        {
            uint32_t obj76 = 0, flags = 0;
            return obj && ReadU32(reinterpret_cast<uintptr_t>(obj) + kObjObj76Offset, obj76) && obj76 != 0 &&
                ReadU32(obj76 + kObj76FlagsOffset, flags) && (flags & kDeadMask) == 0;
        }

        bool IsRemoteObject(const void* obj)
        {
            if (!obj || !g_MpOwnershipBound || Hooks::IsSinglePlayerSession())
                return false;
            __try
            {
                return *(static_cast<const uint8_t*>(obj) + kObjOwnershipTypeOffset) == kOwnershipRemote;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return true;
            }
        }

        uint32_t SafeGetHandle(const void* obj)
        {
            if (!obj)
                return 0;
            __try
            {
                // GameObject::GetHandle (0x00462380): (+0x160 << 20) | (+0x15C & 0xFFFFF).
                const auto* b = static_cast<const uint8_t*>(obj);
                const uint32_t id = *reinterpret_cast<const uint32_t*>(b + 0x15C);
                if (id == 0)
                    return 0;
                const uint32_t seq = *reinterpret_cast<const uint32_t*>(b + 0x160);
                return (seq << 20) | (id & 0xFFFFFu);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 0;
            }
        }

        // An AI-planned team: AI exists and the team's control byte is set
        // (the gate ai_construction_counter_repair.cpp uses).
        bool IsAiTeam(int team)
        {
            if (!g_AiTeamsBound || team < 0 || team >= kTeamCount)
                return false;
            uint32_t table = 0;
            if (!ReadU32(g_AiTeamTable, table) || table == 0)
                return false;
            __try
            {
                return *reinterpret_cast<const uint8_t*>(g_AiTeamData + static_cast<uintptr_t>(team) * kAiTeamControlStride) != 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool TeamHasBarracks(int team)
        {
            if (!g_TeamPointerTable || team < 0 || team >= kTeamCount)
                return false;
            uint32_t teamPtr = 0;
            if (!ReadU32(g_TeamPointerTable + static_cast<uintptr_t>(team) * 4, teamPtr) || teamPtr == 0)
                return false;
            for (int slot = Policy::kBarracksSlotMin; slot <= Policy::kBarracksSlotMax; ++slot)
            {
                uint32_t occupant = 0;
                if (ReadU32(teamPtr + static_cast<uintptr_t>(slot) * 4, occupant) && occupant != 0)
                    return true;
            }
            return false;
        }

        uint32_t SafeClosestPower(const void* obj, int team, uint32_t previous, bool& ok)
        {
            ok = false;
            if (!g_ClosestPower)
                return 0;
            __try
            {
                const uint32_t source = g_ClosestPower(
                    reinterpret_cast<const float*>(static_cast<const uint8_t*>(obj) + kObjPositionOffset),
                    team, previous);
                ok = true;
                return source;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 0;
            }
        }

        // --- ODF reading -----------------------------------------------------

        void CopyRaw(const char* src, char (&dst)[Policy::kRawLen])
        {
            dst[0] = '\0';
            if (!src)
                return;
            size_t i = 0;
            while (i + 1 < sizeof(dst) && src[i] != '\0')
            {
                dst[i] = src[i];
                ++i;
            }
            dst[i] = '\0';
        }

        uint32_t KeyHash(const char* prefix, int index)
        {
            char key[32] = {};
            std::snprintf(key, sizeof(key), "%s%d", prefix, index);
            return TrackedPhysics::OdfHash(key);
        }

        // Opens "<name>.odf" and reads the keys through RawGet (the
        // service_depot.cpp pattern). Returns false when the scope does not open.
        template <typename ReadFn>
        bool WithOdfScope(uint64_t rawName, ReadFn read)
        {
            if (!g_OpenScope || !g_RawGet || !g_PopScope)
                return false;
            char name[9] = {};
            Policy::FormatPacked(rawName, name);
            char odfFile[16] = {};
            std::snprintf(odfFile, sizeof(odfFile), "%.8s.odf", name);

            void* scope = nullptr;
            __try
            {
                g_OpenScope(&scope, odfFile);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            if (!scope)
                return false;
            bool ok = true;
            __try
            {
                read(&scope);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                ok = false;
            }
            __try
            {
                g_PopScope(&scope);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                ok = false;
            }
            return ok;
        }

        void ReadTechKeys(void* scope, Policy::RawTechKeys* raw)
        {
            constexpr uint32_t kSection = TrackedPhysics::OdfHash("TechBuildingClass");
            CopyRaw(g_RawGet(scope, kSection, TrackedPhysics::OdfHash("requirePower")), raw->requirePower);
            CopyRaw(g_RawGet(scope, kSection, TrackedPhysics::OdfHash("pilotRate")), raw->pilotRate);
            CopyRaw(g_RawGet(scope, kSection, TrackedPhysics::OdfHash("pilotInterval")), raw->pilotInterval);
            CopyRaw(g_RawGet(scope, kSection, TrackedPhysics::OdfHash("techGroup")), raw->techGroup);
            for (int i = 0; i < Policy::kMaxUpgrades; ++i)
            {
                CopyRaw(g_RawGet(scope, kSection, KeyHash("upgradeFrom", i + 1)), raw->upgradeFrom[i]);
                CopyRaw(g_RawGet(scope, kSection, KeyHash("upgradeTo", i + 1)), raw->upgradeTo[i]);
            }
        }

        void ReadRequireKeys(void* scope, Policy::RawRequireKeys* raw)
        {
            constexpr uint32_t kSection = TrackedPhysics::OdfHash("GameObjectClass");
            CopyRaw(g_RawGet(scope, kSection, TrackedPhysics::OdfHash("requireCount")), raw->requireCount);
            for (int i = 0; i < Policy::kMaxRequires; ++i)
            {
                CopyRaw(g_RawGet(scope, kSection, KeyHash("requireName", i + 1)), raw->requireName[i]);
                if (raw->requireName[i][0] != '\0')
                    CopyRaw(g_RawGet(scope, kSection, KeyHash("requireText", i + 1)), raw->requireText[i]);
            }
        }

        bool LookupTechConfig(uint64_t name, Policy::TechConfig& out)
        {
            AcquireSRWLockShared(&g_ConfigLock);
            const auto it = g_TechConfigs.find(name);
            const bool found = it != g_TechConfigs.end();
            if (found)
                out = it->second;
            ReleaseSRWLockShared(&g_ConfigLock);
            return found;
        }

        // The StartBuild refusal goes in only once some ODF has requirements:
        // EXU's opt-in BuildEvents detours the same prologue, so a mod that
        // gates nothing keeps StartBuild untouched. Refusing is only safe
        // while AI teams can be told apart, since the AI ignores the result.
        void InstallStartBuildGateOnce()
        {
            if (g_StartBuildTried || !g_AiTeamsBound || !g_ScriptBypassInstalled)
                return;
            g_StartBuildTried = true;
            HookEngine::CodePatchLock lock;
            g_StartBuildHooked = Hooks::InstallProducerStartBuildHook();
            LogShimA(g_StartBuildHooked ? LogLevel::Info : LogLevel::Warn, kComponent,
                "StartBuild prerequisite gate %s", g_StartBuildHooked ? "installed" : "unavailable; entries are only greyed");
        }

        // Requirements of a class, read once per mission; nullptr when none.
        const Policy::Requirements* RequirementsFor(uint64_t rawName, uint64_t name)
        {
            const auto it = g_RequirementIndex.find(name);
            if (it != g_RequirementIndex.end())
                return it->second >= 0 ? &g_Requirements[static_cast<size_t>(it->second)] : nullptr;

            Policy::RawRequireKeys raw;
            Policy::Requirements req;
            if (WithOdfScope(rawName, [&raw](void* scope) { ReadRequireKeys(scope, &raw); }))
                req = Policy::ParseRequirements(raw);
            int index = -1;
            if (req.count > 0)
            {
                InstallStartBuildGateOnce();
                index = static_cast<int>(g_Requirements.size());
                g_Requirements.push_back(req);
                char text[9] = {};
                Policy::FormatPacked(name, text);
                char first[9] = {};
                Policy::FormatPacked(req.names[0], first);
                LogShimA(LogLevel::Info, kComponent, "%s requires %d techbuilding(s), first %s",
                    text, req.count, first);
            }
            g_RequirementIndex[name] = index;
            return index >= 0 ? &g_Requirements[static_cast<size_t>(index)] : nullptr;
        }

        const Policy::Requirements* RequirementsForClass(const void* objectClass)
        {
            uint64_t raw = 0, name = 0;
            if (!ReadClassName(objectClass, raw, name))
                return nullptr;
            return RequirementsFor(raw, name);
        }

        // --- team state ------------------------------------------------------

        size_t SnapshotObjects(void** out, size_t capacity)
        {
            if (!g_ObjectListGlobal)
                return 0;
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
                const size_t available = static_cast<size_t>(last - first);
                for (size_t i = 0; i < available && count < capacity; ++i)
                {
                    if (first[i])
                        out[count++] = first[i];
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 0;
            }
            return count;
        }

        void ApplyAiGate(int team);

        void __cdecl AiPrereqRecomputeHook(int teamArg)
        {
            g_OriginalAiRecompute(teamArg);
            ApplyAiGate(static_cast<int>(static_cast<int8_t>(teamArg & 0xFF)));
        }

        // Rebuilds every team's active provider list from the object list and
        // re-runs the AI availability for AI teams whose list changed.
        void RefreshTeams()
        {
            if (g_InRefresh)
                return;
            g_InRefresh = true;
            g_LastRefreshMs = GetTickCount64();

            static void* s_Objects[kMaxObjects];
            const size_t count = SnapshotObjects(s_Objects, kMaxObjects);

            std::vector<uint64_t> next[kTeamCount];
            for (auto& entry : g_Objects)
                entry.second.seen = false;

            for (size_t i = 0; i < count; ++i)
            {
                void* const obj = s_Objects[i];
                void* const cls = ObjectClass(obj);
                if (!IsTechClass(cls))
                    continue;
                uint64_t raw = 0, name = 0;
                Policy::TechConfig cfg;
                const int team = ObjectTeam(obj);
                if (team < 0 || !ReadClassName(cls, raw, name) || !LookupTechConfig(name, cfg))
                    continue;

                ObjState& state = g_Objects[reinterpret_cast<uintptr_t>(obj)];
                state.seen = true;
                const bool alive = IsAlive(obj);
                bool powered = false;
                if (alive && cfg.requirePower)
                {
                    bool ok = false;
                    state.powerSource = SafeClosestPower(obj, team, state.powerSource, ok);
                    powered = ok && state.powerSource != 0;   // no ClosestPower: fail closed
                }
                state.active = Policy::IsProviderActive(alive, cfg.requirePower, powered);
                if (state.active)
                {
                    next[team].push_back(name);
                    if (cfg.group != 0)
                        next[team].push_back(cfg.group);
                }
            }

            for (auto it = g_Objects.begin(); it != g_Objects.end();)
            {
                if (!it->second.seen)
                    it = g_Objects.erase(it);
                else
                    ++it;
            }

            for (int team = 0; team < kTeamCount; ++team)
            {
                std::sort(next[team].begin(), next[team].end());
                next[team].erase(std::unique(next[team].begin(), next[team].end()), next[team].end());
                if (next[team] == g_TeamActive[team])
                    continue;
                LogShimA(LogLevel::Info, kComponent, "team %d now has %u active techbuilding type(s)",
                    team, static_cast<unsigned>(next[team].size()));
                g_TeamActive[team].swap(next[team]);
                uint32_t prereqTable = 0;
                if (g_AiGateInstalled && IsAiTeam(team) && ReadU32(g_AiPrereqTable, prereqTable) && prereqTable != 0)
                    AiPrereqRecomputeHook(team);
            }
            g_InRefresh = false;
        }

        void RefreshTeamsIfDue()
        {
            if (g_LastRefreshMs == 0 || GetTickCount64() - g_LastRefreshMs >= kRefreshIntervalMs)
                RefreshTeams();
        }


        // -1 when `objectClass` may be built by `team`, else the index of the
        // first unmet requirement.
        int FirstUnmetFor(int team, const void* objectClass, const Policy::Requirements** reqOut = nullptr)
        {
            const Policy::Requirements* req = RequirementsForClass(objectClass);
            if (reqOut)
                *reqOut = req;
            if (!req || team < 0 || team >= kTeamCount)
                return -1;
            const auto& active = g_TeamActive[team];
            return Policy::FirstUnmetRequirement(*req, active.data(), active.size());
        }

        // Change-only log of the menu gate: one line when a gated slot of a
        // producer flips between greyed and available.
        void NoteMenuDecision(void* producer, int slot, int team, const void* cls, bool greyed,
                              const Policy::Requirements* req, int unmet)
        {
            const uint64_t key = (static_cast<uint64_t>(SafeGetHandle(producer)) << 4) | static_cast<uint64_t>(slot);
            const auto it = g_MenuDecisions.find(key);
            if (it != g_MenuDecisions.end() && it->second == greyed)
                return;
            g_MenuDecisions[key] = greyed;
            char text[9] = {}, need[9] = {};
            uint64_t raw = 0, name = 0;
            if (ReadClassName(cls, raw, name))
                Policy::FormatPacked(name, text);
            if (greyed && req && unmet >= 0 && unmet < req->count)
                Policy::FormatPacked(req->names[unmet], need);
            LogShimA(LogLevel::Info, kComponent, "team %d menu slot %d %s %s%s%s", team, slot, text,
                greyed ? "greyed" : "available", greyed ? ": needs " : "", need);
        }

        // --- AI planning gate ------------------------------------------------

        void ClearBuildable(uintptr_t table, int count, uint32_t id, int team)
        {
            if (id == 0 || id >= static_cast<uint32_t>(count))
                return;
            __try
            {
                *reinterpret_cast<uint8_t*>(table + id * kAiPrereqStride + kAiPrereqBuildableOffset +
                                            static_cast<uintptr_t>(team)) = 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        uint16_t SafeGetPrereq(void* cls)
        {
            __try
            {
                return g_GetPrereq(cls);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 0;
            }
        }

        // After the stock recompute: types whose requirements the team does
        // not meet are not "buildable now", so the planner (0x006912B0 via
        // 0x006A01F0) skips them like any other unmet AI prerequisite.
        void ApplyAiGate(int team)
        {
            // Not gated on g_AnyTech: a requirement on a tech building that never
            // loaded is unmet (empty team set), not waived.
            if (!g_AiGateInstalled || !Active() || team < 0 || team >= kTeamCount)
                return;
            uint32_t guard = 0, table = 0, count = 0;
            if (!ReadU32(g_AiRecomputeGuard, guard) || (guard & 0xFF) == 0 ||
                !ReadU32(g_AiPrereqTable, table) || table == 0 ||
                !ReadU32(g_AiPrereqCount, count) || count <= 1 || count > 0x10000)
                return;

            uint32_t unitBegin = 0, unitCount = 0;
            if (ReadU32(g_AiUnitVector, unitBegin) && unitBegin != 0 &&
                ReadU32(g_AiUnitCount, unitCount) && unitCount <= static_cast<uint32_t>(kAiMaxTypes))
            {
                for (uint32_t i = 0; i < unitCount; ++i)
                {
                    uint32_t element = 0, cls = 0;
                    if (!ReadU32(unitBegin + i * 4, element) || element == 0 ||
                        !ReadU32(element, cls) || cls == 0)
                        continue;
                    void* const classPtr = reinterpret_cast<void*>(static_cast<uintptr_t>(cls));
                    if (FirstUnmetFor(team, classPtr) < 0)
                        continue;
                    ClearBuildable(table, static_cast<int>(count), SafeGetPrereq(classPtr), team);
                }
            }

            uint32_t records = 0, recordCount = 0;
            if (ReadU32(g_AiBuildingTable, records) && records != 0 &&
                ReadU32(g_AiBuildingCount, recordCount) && recordCount <= static_cast<uint32_t>(kAiMaxTypes))
            {
                for (uint32_t i = 0; i < recordCount; ++i)
                {
                    const uintptr_t rec = records + i * kAiBuildingRecordStride;
                    uint32_t idWord = 0;
                    uint64_t raw = 0;
                    if (!ReadU32(rec, idWord) || !ReadU64(rec + kAiBuildingRecordNameOffset, raw))
                        continue;
                    const uint64_t name = Policy::NormalizePacked(raw);
                    if (name == 0)
                        continue;
                    const Policy::Requirements* req = RequirementsFor(raw, name);
                    if (!req)
                        continue;
                    const auto& active = g_TeamActive[team];
                    if (Policy::RequirementsMet(*req, active.data(), active.size()))
                        continue;
                    ClearBuildable(table, static_cast<int>(count), idWord & 0xFFFFu, team);
                }
            }
        }

        void SafeAddPilot(int team, int count)
        {
            __try
            {
                g_ScriptAddPilot(team, count);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        bool StampTechLabel(void* objectClass)
        {
            __try
            {
                *reinterpret_cast<const char**>(static_cast<uint8_t*>(objectClass) + kClassLabelOffset) =
                    kTechBuildingClassLabel;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // --- hooks -----------------------------------------------------------

        // Building vtable slot 15. Runs for every plain Building (map props
        // included), which makes it the sim-side driver of the 4 Hz refresh.
        void __fastcall BuildingSimulateHook(void* self, void* /*edx*/, float dt)
        {
            g_OriginalBuildingSimulate(self, dt);
            if (!g_AnyTech || !Active())
                return;
            RefreshTeamsIfDue();

            if (!g_TrickleBound || !IsTechClass(ObjectClass(self)))
                return;
            const auto found = g_Objects.find(reinterpret_cast<uintptr_t>(self));
            if (found == g_Objects.end())
                return;
            uint64_t raw = 0, name = 0;
            Policy::TechConfig cfg;
            if (!ReadClassName(ObjectClass(self), raw, name) || !LookupTechConfig(name, cfg) || cfg.pilotRate <= 0)
                return;
            // A network peer adds pilots only for buildings it owns.
            if (IsRemoteObject(self))
                return;
            const int team = ObjectTeam(self);
            const bool active = found->second.active && IsAlive(self);
            const int grants = Policy::PilotTrickleStep(found->second.pilotTimer, dt, cfg.pilotInterval,
                                                        active, team >= 0 && TeamHasBarracks(team));
            for (int i = 0; i < grants; ++i)
                SafeAddPilot(team, cfg.pilotRate);
        }

        // The engine clears *handle first and returns -1 when the SDF has no such
        // animation. The handle is dropped on purpose: AnimBuilding only stores
        // its own (at +0x238, past the end of a plain Building), and the engine
        // stops an object's animations when the object goes away.
        void StartIdleAnim(void* obj76)
        {
            __try
            {
                int handle = -1;
                g_AnimStart(obj76, kIdleAnimIndex, &handle);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        // BuildingClass vtable slot 1: builds the Building for obj76. Also runs
        // when a save is loaded and for a network peer's copy. Not gated on
        // Active(): that opens at a different time on each peer, and one peer
        // starting the parts while another does not would split their collision.
        // The stock animbuilding also plays on every peer.
        void* __fastcall BuildingCreateHook(void* cls, void* /*edx*/, void* obj76)
        {
            void* const building = g_OriginalBuildingCreate(cls, obj76);
            if (building && obj76 && IsTechClass(cls))
                StartIdleAnim(obj76);
            return building;
        }

        void __fastcall ArmoryUpdateModeListHook(void* self, void* /*edx*/)
        {
            g_OriginalArmoryUpdateModeList(self);
            TechBuildingAfterUpdateModeList(self);
        }

        void NoteScriptOrder(uint32_t handle, const char* odf)
        {
            if (!handle || !odf || !g_FindClass || !Active())
                return;
            void* cls = nullptr;
            __try
            {
                cls = g_FindClass(odf);   // a cache hit: the stock call just looked it up
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                cls = nullptr;
            }
            if (cls && RequirementsForClass(cls))
                g_ScriptOrders[handle] = cls;
        }

        void __cdecl LuaBuildHook(uint32_t handle, const char* odf, int priority)
        {
            g_OriginalLuaBuild(handle, odf, priority);
            NoteScriptOrder(handle, odf);
        }

        void __cdecl LuaBuildAtHook(uint32_t handle, const char* odf, uint32_t target, int priority)
        {
            g_OriginalLuaBuildAt(handle, odf, target, priority);
            NoteScriptOrder(handle, odf);
        }

        void* SafeFindClass(const char* name)
        {
            __try
            {
                return g_FindClass(name);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        // The class to build for `team` instead of `cls`, or `cls`.
        void* SwapClass(void* cls, int team)
        {
            // A partial install (an early redirect patched, a later one failed) forwards only.
            if (!cls || !g_SwapInstalled || !Active() || team < 0 || team >= kTeamCount || g_TeamActive[team].empty() ||
                IsAiTeam(team))
                return cls;
            uint64_t raw = 0, from = 0;
            if (!ReadClassName(cls, raw, from))
                return cls;
            for (const uint64_t techName : g_TeamActive[team])
            {
                Policy::TechConfig cfg;
                if (!LookupTechConfig(techName, cfg))
                    continue;
                const uint64_t to = Policy::FindUpgrade(cfg, from);
                if (to == 0)
                    continue;
                void* toClass = nullptr;
                const auto cached = g_SwapClasses.find(to);
                if (cached != g_SwapClasses.end())
                {
                    toClass = cached->second;
                }
                else
                {
                    char toName[9] = {};
                    Policy::FormatPacked(to, toName);
                    toClass = SafeFindClass(toName);
                    g_SwapClasses[to] = toClass;
                    if (!toClass)
                        LogShimA(LogLevel::Warn, kComponent, "upgradeTo %s has no ODF; building the original", toName);
                }
                if (!toClass)
                    continue;
                if (RateLimit(g_LastSwapLog))
                {
                    char fromText[9] = {}, toText[9] = {};
                    Policy::FormatPacked(from, fromText);
                    Policy::FormatPacked(to, toText);
                    LogShimA(LogLevel::Info, kComponent, "team %d builds %s as %s", team, fromText, toText);
                }
                return toClass;
            }
            return cls;
        }

        // Replaces the two Producer::FinishBuild GameObjectClass::Build calls.
        // Same contract as the callee: ecx = class, then transform, team,
        // independent, sequence, existing on the stack, callee pops 0x14.
        // Producer::FinishBuild dereferences both `cls` before the call and
        // the returned GameObject* unchecked after it, so this thunk only
        // performs the upgrade swap and stays separate from the APC null guard.
        void* __fastcall BuildSwapThunk(void* cls, void* /*edx*/, void* transform, int team,
                                        int independent, int sequence, void* existing)
        {
            return g_Build(SwapClass(cls, team), transform, team, independent, sequence, existing);
        }

        // Replaces APC::Simulate's GameObjectClass::Build call for soldier
        // deploy (TechBuildApcSoldierCall, 0x004707B7). Same __thiscall
        // contract as GameObjectClass::Build (callee pops 0x14).
        // When an APC's soldierType ODF is missing or failed to load, the
        // engine stores null at APCClass+0x5F8 and calls Build with ecx=0,
        // crashing at 0x004E11B7 (#1982). APC::Simulate checks the return
        // value for null (0x004707C2) and still decrements the onboard soldier
        // count (+0x300), so returning null safely skips the broken drop
        // without infinite retries. Runs even when techbuilding swap is off.
        void* __fastcall ApcSoldierBuildThunk(void* cls, void* /*edx*/, void* transform, int team,
                                              int independent, int sequence, void* existing)
        {
            if (!cls)
            {
                if (!g_ApcNullSoldierLogged)
                {
                    g_ApcNullSoldierLogged = true;
                    LogShimA(LogLevel::Warn, kComponent,
                        "APC soldier deploy skipped: soldierType class is null (team=%d; missing or broken soldierType ODF)",
                        team);
                }
                return nullptr;
            }
            return g_Build(SwapClass(cls, team), transform, team, independent, sequence, existing);
        }

        bool InstallApcSoldierNullGuard()
        {
            if (g_ApcNullGuardInstalled)
                return true;
            if (g_ApcNullGuardAttempted)
                return false;
            g_ApcNullGuardAttempted = true;
            uint32_t build = 0, apcCall = 0;
            const HookEngine::EngineRow apcRows[] = {
                { "GameObjectClassBuild", &build },
                { "TechBuildApcSoldierCall", &apcCall },
            };
            if (!HookEngine::BindEngineRows("APC soldier null guard", apcRows))
                return false;
            g_Build = reinterpret_cast<FnBuild>(static_cast<uintptr_t>(build));
            const uintptr_t apcThunk = reinterpret_cast<uintptr_t>(&ApcSoldierBuildThunk);
            g_ApcNullGuardInstalled = Hooks::RedirectCallTarget(apcCall + 6, build, apcThunk);
            if (g_ApcNullGuardInstalled)
            {
                LogShimA(LogLevel::Info, kComponent,
                    "installed APC null soldierType guard at 0x%08X", static_cast<unsigned>(apcCall + 6));
            }
            return g_ApcNullGuardInstalled;
        }

        // --- install helpers ---------------------------------------------------

        bool HookVtableSlot(uint32_t vtable, size_t slot, const char* rttiName, uint32_t expected, void* hook)
        {
            if (!Hooks::VtableTypeNameMatches(vtable, rttiName))
            {
                LogShimA(LogLevel::Warn, kComponent, "%s vtable RTTI mismatch at 0x%08X", rttiName,
                    static_cast<unsigned>(vtable));
                return false;
            }
            const uintptr_t slotAddress = vtable + slot * sizeof(void*);
            uint32_t current = 0;
            if (!ReadU32(slotAddress, current))
                return false;
            if (current == static_cast<uint32_t>(reinterpret_cast<uintptr_t>(hook)))
                return true;
            if (current != expected)
            {
                LogShimA(LogLevel::Warn, kComponent, "%s slot %u holds 0x%08X, expected 0x%08X; not hooked",
                    rttiName, static_cast<unsigned>(slot), current, expected);
                return false;
            }
            return Hooks::WritePointerValue(slotAddress, hook);
        }

        uint32_t OperandAt(uint32_t row, uint32_t offset)
        {
            uint32_t value = 0;
            return ReadU32(row + offset, value) ? value : 0;
        }

        bool InstallCore()
        {
            uint32_t buildingVtable = 0, buildingSimulate = 0, teamTable = 0;
            const HookEngine::EngineRow rows[] = {
                { "BuildingVtable", &buildingVtable },
                { "BuildingSimulate", &buildingSimulate },
                { "TeamPointerTable", &teamTable },
            };
            const uintptr_t objectList = HookEngine::ResolveNamedAddress("GameObject::objectList");
            const uintptr_t openScope = HookEngine::ResolveNamedAddress("ParameterDB::OpenScope");
            const uintptr_t rawGet = HookEngine::ResolveNamedAddress("WeaponPresentation::RawGet");
            const uintptr_t popScope = HookEngine::ResolveNamedAddress("WeaponPresentation::PopScope");
            if (!objectList || !openScope || !rawGet || !popScope ||
                !HookEngine::BindEngineRows("TechBuilding core", rows))
                return false;
            g_ObjectListGlobal = objectList;
            g_OpenScope = reinterpret_cast<FnOpenScope>(openScope);
            g_RawGet = reinterpret_cast<FnRawGet>(rawGet);
            g_PopScope = reinterpret_cast<FnPopScope>(popScope);
            g_TeamPointerTable = teamTable;
            g_OriginalBuildingSimulate = reinterpret_cast<FnSimulate>(static_cast<uintptr_t>(buildingSimulate));
            return HookVtableSlot(buildingVtable, kSimulateSlot, ".?AVBuilding@@", buildingSimulate,
                                  reinterpret_cast<void*>(&BuildingSimulateHook));
        }

        void InstallPieces()
        {
            uint32_t closestPower = 0;
            const HookEngine::EngineRow powerRows[] = { { "ClosestPower", &closestPower } };
            g_PowerBound = HookEngine::BindEngineRows("TechBuilding power", powerRows);
            g_ClosestPower = g_PowerBound ? reinterpret_cast<FnClosestPower>(static_cast<uintptr_t>(closestPower)) : nullptr;

            uint32_t aiTeamTable = 0, aiTeamData = 0;
            const HookEngine::EngineRow aiTeamRows[] = {
                { "AiTeamTable", &aiTeamTable },
                { "AiTeamData", &aiTeamData },
            };
            g_AiTeamsBound = HookEngine::BindEngineRows("TechBuilding AI teams", aiTeamRows);
            g_AiTeamTable = aiTeamTable;
            g_AiTeamData = aiTeamData;

            uint32_t addPilot = 0;
            const HookEngine::EngineRow pilotRows[] = { { "ScriptAddPilot", &addPilot } };
            g_TrickleBound = HookEngine::BindEngineRows("TechBuilding pilot trickle", pilotRows);
            g_ScriptAddPilot = reinterpret_cast<FnScriptAddPilot>(static_cast<uintptr_t>(addPilot));

            uint32_t isNet = 0, isRemote = 0, remoteCopy = 0;
            isNet = HookEngine::EngineAddress("IsNetGameFlag");
            isRemote = HookEngine::EngineAddress("DistributedObjectIsRemote");
            remoteCopy = HookEngine::EngineAddress("GameObjectSimulateRemoteCopy");
            g_MpOwnershipBound = isNet != 0 && isRemote != 0 && remoteCopy != 0;

            // Idle animation.
            uint32_t classVtable = 0, classCreate = 0, animStart = 0;
            const HookEngine::EngineRow animRows[] = {
                { "BuildingClassVtable", &classVtable },
                { "BuildingClassCreate", &classCreate },
                { "AnimObjStart", &animStart },
            };
            if (HookEngine::BindEngineRows("TechBuilding animation", animRows))
            {
                g_AnimStart = reinterpret_cast<FnAnimObjStart>(static_cast<uintptr_t>(animStart));
                g_OriginalBuildingCreate = reinterpret_cast<FnClassCreate>(static_cast<uintptr_t>(classCreate));
                g_AnimHooked = HookVtableSlot(classVtable, kClassCreateSlot, ".?AVBuildingClass@@", classCreate,
                                              reinterpret_cast<void*>(&BuildingCreateHook));
            }

            // Armory build menu grey.
            uint32_t armoryVtable = 0, armoryUpdate = 0;
            const HookEngine::EngineRow armoryRows[] = {
                { "ArmoryVtable", &armoryVtable },
                { "ArmoryUpdateModeList", &armoryUpdate },
            };
            if (HookEngine::BindEngineRows("TechBuilding Armory menu", armoryRows))
            {
                g_OriginalArmoryUpdateModeList = reinterpret_cast<FnUpdateModeList>(static_cast<uintptr_t>(armoryUpdate));
                g_ArmoryHooked = HookVtableSlot(armoryVtable, kUpdateModeListSlot, ".?AVArmory@@", armoryUpdate,
                                                reinterpret_cast<void*>(&ArmoryUpdateModeListHook));
            }

            // AI planning gate.
            uint32_t recompute = 0, prereqTable = 0, prereqCount = 0, unitAt = 0, unitCount = 0;
            uint32_t buildingLoop = 0, buildingCount = 0;
            const HookEngine::EngineRow aiRows[] = {
                { "AiPrereqRecompute", &recompute },
                { "AiPrereqTable", &prereqTable },
                { "AiPrereqCount", &prereqCount },
                { "AiUnitTypeAt", &unitAt },
                { "AiCountsTableSizeB", &unitCount },
                { "AiBuildingTypeLoop", &buildingLoop },
                { "AiCountsTableSizeA", &buildingCount },
            };
            const uintptr_t getPrereq = HookEngine::ResolveNamedAddress("AI GetPrereq");
            if (g_AiTeamsBound && getPrereq && HookEngine::BindEngineRows("TechBuilding AI gate", aiRows))
            {
                // Operands read from the guarded bytes: the recompute's guard
                // byte (movzx eax, byte [imm32] at +6), the unit class vector
                // (mov ecx, imm32 at +7) and the building record table pointer
                // (add ecx, [imm32] at +6).
                g_AiRecomputeGuard = OperandAt(recompute, 9);
                g_AiUnitVector = OperandAt(unitAt, 8);
                g_AiBuildingTable = OperandAt(buildingLoop, 8);
                g_AiPrereqTable = prereqTable;
                g_AiPrereqCount = prereqCount;
                g_AiUnitCount = unitCount;
                g_AiBuildingCount = buildingCount;
                g_GetPrereq = reinterpret_cast<FnGetPrereq>(getPrereq);
                static const uint8_t kRecomputePrologue[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C };
                if (g_AiRecomputeGuard && g_AiUnitVector && g_AiBuildingTable)
                {
                    g_AiGateInstalled = InstallInlineDetour32(
                        g_AiRecomputeDetour, recompute, reinterpret_cast<void*>(&AiPrereqRecomputeHook),
                        sizeof(kRecomputePrologue), kRecomputePrologue, sizeof(kRecomputePrologue),
                        reinterpret_cast<void* volatile*>(&g_OriginalAiRecompute));
                }
            }

            // Mission-script bypass and production swap both need the
            // class-by-name lookup.
            uint32_t findClass = 0, luaBuild = 0, luaBuildAt = 0;
            const HookEngine::EngineRow scriptRows[] = {
                { "GameObjectClassFindByName", &findClass },
                { "LuaBuild", &luaBuild },
                { "LuaBuildAt", &luaBuildAt },
            };
            if (HookEngine::BindEngineRows("TechBuilding script bypass", scriptRows))
            {
                g_FindClass = reinterpret_cast<FnFindClassByName>(static_cast<uintptr_t>(findClass));
                static const uint8_t kLuaBuildPrologue[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x28 };
                static const uint8_t kLuaBuildAtPrologue[5] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF };
                g_ScriptBypassInstalled =
                    InstallInlineDetour32(g_LuaBuildDetour, luaBuild, reinterpret_cast<void*>(&LuaBuildHook),
                                          sizeof(kLuaBuildPrologue), kLuaBuildPrologue, sizeof(kLuaBuildPrologue),
                                          reinterpret_cast<void* volatile*>(&g_OriginalLuaBuild)) &&
                    InstallInlineDetour32(g_LuaBuildAtDetour, luaBuildAt, reinterpret_cast<void*>(&LuaBuildAtHook),
                                          sizeof(kLuaBuildAtPrologue), kLuaBuildAtPrologue, sizeof(kLuaBuildAtPrologue),
                                          reinterpret_cast<void* volatile*>(&g_OriginalLuaBuildAt));
            }

            uint32_t build = 0, structureCall = 0, unitCall = 0;
            const HookEngine::EngineRow swapRows[] = {
                { "GameObjectClassBuild", &build },
                { "TechBuildFinishBuildStructureCall", &structureCall },
                { "TechBuildFinishBuildUnitCall", &unitCall },
            };
            if (g_FindClass && g_AiTeamsBound && g_ApcNullGuardInstalled &&
                HookEngine::BindEngineRows("TechBuilding production swap", swapRows))
            {
                g_Build = reinterpret_cast<FnBuild>(static_cast<uintptr_t>(build));
                const uintptr_t thunk = reinterpret_cast<uintptr_t>(&BuildSwapThunk);
                // Each row ends in the 5-byte call; patch the call, in order,
                // and stop at the first failure (SwapClass checks g_SwapInstalled,
                // so the patched ones only forward). TechBuildApcSoldierCall is
                // already redirected to ApcSoldierBuildThunk by
                // InstallApcSoldierNullGuard().
                g_SwapInstalled =
                    Hooks::RedirectCallTarget(structureCall + 12, build, thunk) &&
                    Hooks::RedirectCallTarget(unitCall + 12, build, thunk);
            }
        }
    }

    bool MatchTechBuildingClassLabel(const char* registeredLabel,
                                     const char* odfLabel,
                                     TechBuildingStricmpFn stricmpFn)
    {
        if (!g_Installed || !registeredLabel || !odfLabel || !stricmpFn)
            return false;
        if (stricmpFn(registeredLabel, kBuildingClassLabel) != 0 ||
            stricmpFn(odfLabel, kTechBuildingClassLabel) != 0)
            return false;
        g_BuildPending = true;
        return true;
    }

    bool ConsumeTechBuildingBuildPending()
    {
        const bool pending = g_BuildPending;
        g_BuildPending = false;
        return pending;
    }

    void OnTechBuildingClassBuilt(void* objectClass, uint32_t odfNameLo, uint32_t odfNameHi)
    {
        if (!objectClass || !StampTechLabel(objectClass))
            return;
        const uint64_t raw = static_cast<uint64_t>(odfNameLo) | (static_cast<uint64_t>(odfNameHi) << 32);
        const uint64_t name = Policy::NormalizePacked(raw);
        Policy::RawTechKeys keys;
        WithOdfScope(raw, [&keys](void* scope) { ReadTechKeys(scope, &keys); });
        const Policy::TechConfig cfg = Policy::ParseTechConfig(keys);
        AcquireSRWLockExclusive(&g_ConfigLock);
        try
        {
            g_TechConfigs[name] = cfg;
        }
        catch (...)
        {
        }
        ReleaseSRWLockExclusive(&g_ConfigLock);
        g_AnyTech = true;

        char text[9] = {};
        Policy::FormatPacked(raw, text);
        LogShimA(LogLevel::Info, kComponent,
            "built ODF %.8s as techbuilding class=%p requirePower=%d upgrades=%d pilotRate=%d pilotInterval=%.1f",
            text, objectClass, cfg.requirePower ? 1 : 0, cfg.upgradeCount, cfg.pilotRate,
            static_cast<double>(cfg.pilotInterval));
    }

    void TechBuildingAfterUpdateModeList(void* producer)
    {
        // Not gated on g_AnyTech: a gated entry stays greyed even before (or
        // without) its tech building ever loading.
        if (!producer || !Active())
            return;
        const int team = ObjectTeam(producer);
        if (team < 0)
            return;
        bool refreshed = false;
        const uintptr_t modeList = reinterpret_cast<uintptr_t>(producer) + kObjModeListOffset;
        uint32_t enabled = 0;
        if (!ReadU32(modeList + kModeListEnabledOffset, enabled) || enabled == 0)
            return;
        uint32_t updated = enabled;
        for (int slot = 1; slot <= 9; ++slot)
        {
            uint32_t mode = 0;
            if ((updated & (1u << slot)) == 0 || !ReadU32(modeList + static_cast<uintptr_t>(slot) * 4, mode) ||
                mode <= kModeLastNamed || Hooks::IsProducerMenuStubMode(mode))
                continue;
            const void* const cls = reinterpret_cast<void*>(static_cast<uintptr_t>(mode));
            if (!RequirementsForClass(cls))
                continue;
            if (!refreshed)
            {
                RefreshTeamsIfDue();   // only menus that hold a gated entry pay for it
                refreshed = true;
            }
            const Policy::Requirements* req = nullptr;
            const int unmet = FirstUnmetFor(team, cls, &req);
            if (unmet >= 0)
                updated &= ~(1u << slot);
            NoteMenuDecision(producer, slot, team, cls, unmet >= 0, req, unmet);
        }
        if (updated == enabled)
            return;
        __try
        {
            *reinterpret_cast<uint32_t*>(modeList + kModeListEnabledOffset) = updated;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
        }
    }

    bool TechBuildingRejectsStartBuild(void* producer, void* buildClass)
    {
        // Without the script bypass a mission's Build() would be refused too,
        // and without AI team detection an AI order could be: stay stock.
        if (!producer || !buildClass || !g_StartBuildHooked || !g_AiTeamsBound || !g_ScriptBypassInstalled || !Active())
            return false;
        const int team = ObjectTeam(producer);
        // AI teams are gated at planning (ApplyAiGate): Build_ConstructUnit
        // ignores this result and would leak its construction count.
        if (team < 0 || IsAiTeam(team))
            return false;
        const Policy::Requirements* req = RequirementsForClass(buildClass);
        if (!req)
            return false;
        const uint32_t handle = SafeGetHandle(producer);
        const auto order = g_ScriptOrders.find(handle);
        // Spent only once stock StartBuild succeeds (TechBuildingOnStartBuildResult):
        // a rig's BuildGoto retries after a scrap/pilot failure and must still pass.
        if (order != g_ScriptOrders.end() && order->second == buildClass)
            return false;
        RefreshTeamsIfDue();
        // RefreshTeams can append to g_Requirements via nested
        // RequirementsFor calls (ApplyAiGate on a newly seen class); a
        // vector reallocation there frees the storage `req` points into,
        // so re-fetch it through FirstUnmetFor before dereferencing (#1403).
        const int unmet = FirstUnmetFor(team, buildClass, &req);
        if (unmet < 0 || !req)
            return false;
        if (RateLimit(g_LastRejectLog))
        {
            char cls[9] = {}, need[9] = {};
            uint64_t raw = 0, name = 0;
            ReadClassName(buildClass, raw, name);
            Policy::FormatPacked(name, cls);
            Policy::FormatPacked(req->names[unmet], need);
            LogShimA(LogLevel::Info, kComponent, "team %d cannot build %s: needs %s%s%s", team, cls, need,
                req->text[unmet][0] ? " - " : "", req->text[unmet]);
        }
        return true;
    }

    void TechBuildingOnStartBuildResult(void* producer, unsigned result)
    {
        if (!producer || (result & 0xFF) == 0 || g_ScriptOrders.empty())
            return;
        g_ScriptOrders.erase(SafeGetHandle(producer));
    }

    void ResetTechBuildings()
    {
        g_MpOptIn = false;
        g_Objects.clear();
        for (auto& team : g_TeamActive)
            team.clear();
        g_LastRefreshMs = 0;
        g_RequirementIndex.clear();
        g_Requirements.clear();
        g_ScriptOrders.clear();
        g_MenuDecisions.clear();
        g_SwapClasses.clear();
        g_ApcNullSoldierLogged = false;
    }

    bool SetTechBuildingNetworkEnabled(bool enabled)
    {
        g_MpOptIn = enabled;
        LogShimA(LogLevel::Info, kComponent, "network-game techbuilding opt-in %s by mission",
            enabled ? "enabled" : "cleared");
        return g_Installed;
    }

    void InstallTechBuildingSupportIfPossible()
    {
        if ((g_Installed || g_InstallAttempted) &&
            (g_ApcNullGuardInstalled || g_ApcNullGuardAttempted))
            return;
        // Always guard APC::Simulate against a null soldierType class (#1982),
        // even when techbuilding itself is disabled or fails to install.
        InstallApcSoldierNullGuard();
        if (g_Installed || g_InstallAttempted)
            return;
        if (IsKillSwitchSet())
        {
            g_InstallAttempted = true;
            LogShimA(LogLevel::Info, kComponent, "disabled by %s", kKillSwitch);
            return;
        }
        // Named resolves can still be settling (SteamStub); retry later.
        if (!HookEngine::ResolveNamedAddress("GameObject::objectList") ||
            !HookEngine::ResolveNamedAddress("ParameterDB::OpenScope") ||
            !HookEngine::ResolveNamedAddress("WeaponPresentation::RawGet") ||
            !HookEngine::ResolveNamedAddress("WeaponPresentation::PopScope"))
            return;
        g_InstallAttempted = true;
        if (!InstallCore())
        {
            LogShimA(LogLevel::Warn, kComponent, "core rows or the Building Simulate slot are unavailable; classLabel techbuilding stays unknown");
            return;
        }
        InstallPieces();
        g_Installed = true;
        LogShimA(LogLevel::Info, kComponent,
            "installed classLabel techbuilding: power=%d armoryMenu=%d aiGate=%d scriptBypass=%d swap=%d apcGuard=%d pilots=%d anim=%d (StartBuild gate on first requireName)",
            g_PowerBound ? 1 : 0, g_ArmoryHooked ? 1 : 0, g_AiGateInstalled ? 1 : 0,
            g_ScriptBypassInstalled ? 1 : 0, g_SwapInstalled ? 1 : 0, g_ApcNullGuardInstalled ? 1 : 0,
            g_TrickleBound ? 1 : 0, g_AnimHooked ? 1 : 0);
    }
}
