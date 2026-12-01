#include "mru_class.h"

#include "bzr_hooks_internal.h"
#include "bzr_object_layout.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "mru_class_policy.h"
#include "shim_log.h"
#include "tracked_vehicle_class.h"
#include "tracked_vehicle_physics.h"

#include <Windows.h>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <unordered_map>
#include <vector>

// classLabel = "mru" (Docs/MRU_CLASS.md), plan steps 1-6 of
// Docs/NIGHTINGALE_RESEARCH.md: the HoverCraftClass alias, the [MruClass]
// key parse, the command-menu entries, and (with [SinglePlayer] MruGameplay)
// pod drops, the deployed flag and the radius service tick.
//
// An mru ODF is built by the stock HoverCraftClass (4CC 'HOVR' and rank
// kept, label stamped "mru"), exactly as tracked does; the label compare and
// the BuildClass/Build detours are the ones tracked_vehicle_class.cpp owns,
// which call in here. An object of an mru class whose ODF has an [MruClass]
// section gets an OpenShim copy of the HoverCraft vtable whose
// UpdateModeList slot (23, 0x004EBD60) runs the stock fill and then puts
// Drop Repair, Drop Ammo and Deploy in slots 7-9 (single player only).
// Every other slot is a jmp through the stock vtable entry, so the stock
// hover, APC, Minelayer and Tug vtables are never written and in-place
// rewrites of the stock table still apply. rts_commands.cpp relabels the
// three entries and hands their picks here. The copy also wraps Simulate
// (slot 15: cooldown, queued pod drop, deploy hold, service tick) and the
// destructor (slot 0: drops the per-object state). The menu entries and the
// gameplay need [SinglePlayer] MruGameplay = 1 in single player, and the
// mission's opt-in (EXU SetMruNetworkEnabled) in a network game, where each
// machine services only its own craft and the owner alone deploys, drops
// and drains (Docs/MRU_CLASS.md "Multiplayer").

namespace BZROpenShim
{
    namespace
    {
        namespace Policy = MruClassPolicy;

        constexpr char kMruClassLabel[] = "mru";
        constexpr char kHoverClassLabel[] = "hover";
        constexpr char kComponent[] = "MRU";
        constexpr char kKillSwitch[] = "OPENSHIM_DISABLE_MRU_CLASS";
        constexpr char kGameplayKillSwitch[] = "OPENSHIM_DISABLE_MRU_GAMEPLAY";
        constexpr char kGameplayOption[] = "MruGameplay";
        constexpr char kAnimKillSwitch[] = "OPENSHIM_DISABLE_MRU_DEPLOY_ANIM";
        // VDF ANIM indices TurretTank plays: 0 deploy, 1 undeploy
        // (TurretTank::Simulate 0x005F2A40 starts index 0 at 0x005F2C86;
        // Docs/MRU_DEPLOY_ANIMATION.md).
        constexpr int kAnimDeployIndex = 0;
        constexpr int kAnimUndeployIndex = 1;
        // AnimObj active list entry (0x20 bytes at 0x02A17498): status at +0
        // (1 running), anim header at +4; the header's obj76 is at +0x38
        // (AnimObj_Start FUN_0062a270.c: the header search compares +0x38,
        // then the slot gets status 1 and the header).
        constexpr size_t kAnimEntryHeader = 0x4;
        constexpr size_t kAnimHeaderObj76 = 0x38;
        constexpr int kAnimRunning = 1;

        // GameObjectClass. class_id at +0x1C (2 STRUCTURE1, 5 SIGN, 7 SCRAP
        // are the ones Dispenser::Simulate builds without the carrier's
        // velocity, FUN_004b5da0.c lines 64 and 80).
        constexpr size_t kClassLabelOffset = 0x18;
        // GameObjectClass team-slot range (categoryMin/Max) and the Utility
        // range from the MENU_ITEM table (Docs/OFFENSIVE_UNIT_SLOT_CAP.md).
        constexpr size_t kClassMinSlotOffset = 0x13C;
        constexpr size_t kClassMaxSlotOffset = 0x140;
        constexpr int kUtilityMinSlot = 25;
        constexpr int kUtilityMaxSlot = 34;
        constexpr size_t kClassPackedNameOffset = 0x30;
        constexpr size_t kClassId = 0x1C;
        // GameObject: obj76 (transform owner), class pointer, ModeList
        // (GameObjectGetModeList row), the current and pending order `what`
        // (GameObject::SetCommand writes +0xCC, FUN_004dbce0;
        // rts_commands.cpp kPendingOrderOffset + 4), the velocity
        // (GetVelocity 0x004624B0 / SetVelocity 0x0046FB20 use +0x12C) and
        // the team Craft::Simulate compares with the user's team
        // (FUN_004ab380.c lines 326-328).
        constexpr size_t kObjObj76 = 0xF4;
        constexpr size_t kObjClass = 0xF8;
        constexpr size_t kObjCurrentWhat = 0xAC;
        constexpr size_t kObjPendingWhat = 0xCC;
        constexpr size_t kObjVelocity = 0x12C;
        constexpr size_t kObjTeam = 0x174;
        constexpr size_t kObjModeList = 0x1A4;
        // ModeList: 11 ids, then the enabled mask.
        constexpr size_t kModeListEnabled = 0x2C;
        // obj76 + 0x20: the 64-byte MAT_3D GameObjectClass::Build takes
        // (right/up/front floats, pad, posit doubles at +0x28; Dispenser
        // copies 16 dwords of it, FUN_004b5da0.c lines 57-63).
        constexpr size_t kObj76Matrix = 0x20;
        constexpr size_t kMatrixBytes = 0x40;
        constexpr size_t kMatrixFront = 0x18;
        constexpr size_t kMatrixPosit = 0x28;

        // HoverCraftVtable (0x0087ABE4) has 42 slots (tracked_vehicle_class.cpp);
        // slot 23 is UpdateModeList, __thiscall(this), no arguments. Slot 15
        // is Simulate, __thiscall(this, float dt), ret 4 (GameObject::Simulate
        // 0x004DEEC0 calls vtable +0x3C, FUN_004deec0.c lines 71 and 103);
        // slot 0 the scalar deleting destructor 0x004E9EC0, __thiscall(this,
        // flags), ret 4. tracked wraps the same two slots in its own copy.
        constexpr size_t kHoverVtableSlots = 42;
        constexpr size_t kDestructorSlot = 0;
        constexpr size_t kSimulateSlot = 15;
        constexpr size_t kUpdateModeListSlot = 23;
        constexpr size_t kThunkStride = 8;

        using FnThisVoid = void (__thiscall*)(void*);
        using FnSimulate = void (__thiscall*)(void*, float);
        using FnDestructor = void* (__thiscall*)(void*, unsigned int);
        // ModeList::SetMode(slot, mode, enabled), thiscall ret 0xC.
        using FnSetMode = void (__thiscall*)(void*, int, int, int);
        using FnOpenScope = void* (__thiscall*)(void*, const char*);
        using FnRawGet = const char* (__thiscall*)(void*, uint32_t, uint32_t);
        using FnPopScope = void (__thiscall*)(void*);

        // Gameplay rows (scripts/patches.json, Docs/MRU_CLASS.md).
        using FnAddHealthByHandle = void (__cdecl*)(uint32_t, float);
        using FnAddAmmoByHandle = void (__cdecl*)(uint32_t, long);
        using FnGetCurHealthByHandle = float (__cdecl*)(uint32_t);
        using FnGetCurAmmoByHandle = long (__cdecl*)(uint32_t);
        using FnFindClassByName = void* (__cdecl*)(const char*);
        // GameObjectClass::Build(matrix, team, independent, seq, existing),
        // thiscall, callee pops 0x14 (call site 0x004B6017).
        using FnBuild = void* (__thiscall*)(void*, const void*, int, int, int, void*);
        using FnAiMissionGetCurrent = void* (__cdecl*)();
        // AiMission vtable +0x1C(GameObject*), thiscall (0x004B6086).
        using FnAiMissionAdd = void (__thiscall*)(void*, void*);
        using FnSetVelocity = void (__thiscall*)(void*, const void*);
        using FnSetOwner = void (__thiscall*)(void*, void*);
        using FnSetCommand = void (__thiscall*)(void*, int);
        using FnIsAlly = uint8_t (__thiscall*)(void*, void*);
        using FnGetHandle = uint32_t (__thiscall*)(void*);
        // AnimObj_Start(obj76, index, int* handle), AnimObj_Status(handle,
        // entry**), AnimObj_Stop(handle); all cdecl (TurretTank's calls at
        // 0x005F2C86 and 0x005F2AB8 pop their own arguments).
        using FnAnimObjStart = int (__cdecl*)(void*, int, int*);
        using FnAnimObjStatus = int (__cdecl*)(int, uint8_t**);
        using FnAnimObjStop = int (__cdecl*)(int);

        FnSetMode g_SetMode = nullptr;
        FnOpenScope g_OpenScope = nullptr;
        FnRawGet g_RawGet = nullptr;
        FnPopScope g_PopScope = nullptr;

        FnAddHealthByHandle g_AddHealth = nullptr;
        FnAddAmmoByHandle g_AddAmmo = nullptr;
        FnGetCurHealthByHandle g_GetCurHealth = nullptr;
        FnGetCurAmmoByHandle g_GetCurAmmo = nullptr;
        FnFindClassByName g_FindClass = nullptr;
        FnBuild g_Build = nullptr;
        FnAiMissionGetCurrent g_AiMissionGetCurrent = nullptr;
        FnSetVelocity g_SetVelocity = nullptr;
        FnSetOwner g_SetOwner = nullptr;
        FnSetCommand g_SetCommand = nullptr;
        FnIsAlly g_IsAlly = nullptr;
        FnGetHandle g_GetHandle = nullptr;
        FnAnimObjStart g_AnimStart = nullptr;
        FnAnimObjStatus g_AnimStatus = nullptr;
        FnAnimObjStop g_AnimStop = nullptr;
        // The three AnimObj rows bound and the anim kill switch unset.
        bool g_AnimOn = false;
        uintptr_t g_ObjectListGlobal = 0;
        // [SinglePlayer] MruGameplay, every row bound, kill switch unset.
        bool g_GameplayOn = false;
        // Every gameplay row bound and the kill switch unset, whatever the
        // option: what a network game's mission opt-in needs.
        bool g_RowsBound = false;

        // Network game (mission opt-in, Docs/MRU_CLASS.md "Multiplayer").
        // Cleared on mission reset. The ownership check is bound on the
        // first opt-in and never retried.
        enum class OwnerCheck : int
        {
            Untried,
            Bound,
            Failed,
        };
        std::atomic<bool> g_NetworkOptIn{ false };
        std::atomic<OwnerCheck> g_OwnerCheck{ OwnerCheck::Untried };
        // DistributedObject (GameObject+0x18) +0x68: 1 local, 2 remote,
        // pinned by rows DistributedObjectIsRemote and
        // GameObjectSimulateRemoteCopy (producer_rally_points.cpp).
        constexpr size_t kObjOwnershipType = 0x18 + 0x68;
        // GameObject::Save "healthRatio" (+0x200) and "ammoRatio" (+0x20C,
        // FUN_004de110.c line 125), maxHealth +0x208 (FUN_004624f0), maxAmmo
        // +0x214 XOR 0x33333333 (FUN_0046d060.c). A remote copy keeps the
        // synced ratios while +0x204 curHealth stays at max
        // (armory_repair_pick.cpp), so remote values are ratio * max.
        constexpr size_t kObjHealthRatio = 0x200;
        constexpr size_t kObjMaxHealth = 0x208;
        constexpr size_t kObjAmmoRatio = 0x20C;

        // Owner deploy changes waiting for the mission script, coalesced by
        // handle (the latest state wins). Game thread in, game thread out.
        struct DeployChange
        {
            uint32_t handle;
            bool deployed;
        };
        constexpr size_t kDeployQueueCap = 64;
        SRWLOCK g_DeployQueueLock = SRWLOCK_INIT;
        std::deque<DeployChange> g_DeployQueue;

        uintptr_t g_HoverVtable = 0;
        // [0] is the stock RTTI locator, so the copy still reads as
        // .?AVHoverCraft@@; an object's vptr points at [1].
        void* g_MruVtable[kHoverVtableSlots + 1] = {};
        uint8_t* g_Thunks = nullptr;
        bool g_Installed = false;
        bool g_GaveUp = false;
        bool g_KillSwitchLogged = false;

        thread_local bool g_MruBuildPending = false;

        // Build decisions, per class (change-only log).
        enum class BuildDecision : int
        {
            Unseen,
            MenuVtable,
            NoSection,
            VtableMismatch,
        };

        struct MruClassData
        {
            Policy::Config config;
            bool sectionPresent = false;
            BuildDecision lastBuild = BuildDecision::Unseen;
            // Set once GameObjectClass lookup by name returned 0 for the
            // repair [0] / ammo [1] pod; that entry stays disabled.
            bool podFailed[2] = {};
        };

        // Keyed by class pointer. Used only while the class still carries
        // the "mru" label pointer; a reused address is overwritten at
        // BuildClass (as tracked's g_ClassData).
        SRWLOCK g_ClassDataLock = SRWLOCK_INIT;
        std::unordered_map<uintptr_t, MruClassData> g_ClassData;

        // Per MRU object (vtable copy), keyed by object pointer; erased in
        // the slot 0 destructor wrapper. Not saved: after a load an MRU is
        // undeployed with its cooldown ready.
        struct MruObjectState
        {
            bool deployed = false;
            bool sawIdleCurrent = false;
            float cooldownLeft = 0.0f;
            float serviceAccumulator = 0.0f;
            float drainCarry = 0.0f;
            Policy::Action pendingDrop = Policy::Action::None;
            // Change-only log state.
            bool serviceWasActive = false;
            bool gaugeWasEmpty = false;
            // Per pod action: a drop was refused for a short gauge (logged
            // once, re-armed when that drop is allowed again).
            bool podBlockLogged[2] = { false, false };
            // Non-combat: the AI process was seen not to be a UnitProcess
            // (a pilot's UserProcess), so independence is left alone.
            bool processSkipLogged = false;
            // Non-combat: an attack sub-state was already saved when
            // independence was first cleared (logged once).
            bool retaliationLogged = false;
            // Network game. remoteDeployed: the owner's deploy state as the
            // mission script relayed it (written only by
            // SetMruRemoteDeployed). reportedDeployed: the owner's state last
            // queued for the script. ownership: last seen owner.
            bool remoteDeployed = false;
            bool reportedDeployed = false;
            Policy::Ownership ownership = Policy::Ownership::Unknown;
            bool ownershipSeen = false;
            bool replicaServiceWasActive = false;
            // Deploy animation (Docs/MRU_DEPLOY_ANIMATION.md). animHandle:
            // our AnimObj active-list slot, -1 none. animDeployed: the state
            // the model was last animated to. animMissing: AnimObj_Start
            // failed for that index (no VDF ANIM), so it is not retried.
            int animHandle = -1;
            bool animDeployed = false;
            bool animMissing[2] = { false, false };
        };

        // Non-combat refusal log, change-only per object: the last order
        // `what` refused (0 after an order that passed). Separate from
        // g_ObjectStates because the SetCommand detours run outside MruTick,
        // which holds a copy of that state. Erased with the object.
        SRWLOCK g_RefusedLock = SRWLOCK_INIT;
        std::unordered_map<uintptr_t, int> g_LastRefused;

        SRWLOCK g_ObjectStateLock = SRWLOCK_INIT;
        std::unordered_map<uintptr_t, MruObjectState> g_ObjectStates;

        // The menu-fill decision, process wide (change-only log): -1 unseen,
        // 0 off (network game), 1 on.
        volatile long g_MenuDecision = -1;
        volatile long g_PickLogBudget = 256;
        volatile long g_DeployLogBudget = 256;
        volatile long g_DropLogBudget = 256;
        volatile long g_PodBlockLogBudget = 256;
        volatile long g_ServiceLogBudget = 256;
        volatile long g_RefuseLogBudget = 256;
        volatile long g_EnemyQueryLogBudget = 256;
        volatile long g_IndependenceLogBudget = 256;
        volatile long g_NetworkLogBudget = 256;
        volatile long g_AnimLogBudget = 256;

        bool IsExecutableAddress(uintptr_t address)
        {
            MEMORY_BASIC_INFORMATION info = {};
            if (!address || VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)) != sizeof(info))
                return false;
            if (info.State != MEM_COMMIT)
                return false;
            const DWORD protect = info.Protect & 0xFF;
            return protect == PAGE_EXECUTE || protect == PAGE_EXECUTE_READ ||
                protect == PAGE_EXECUTE_READWRITE || protect == PAGE_EXECUTE_WRITECOPY;
        }

        // True when address lies in an executable section of the game exe's PE
        // image. Uses section flags, not page protection: the word after the
        // last vtable slot is string data (0x6E757274 "trun" on GOG 2.2.301),
        // and ASLR often maps a system DLL's code there (issue #952).
        bool IsMainImageCode(uintptr_t address)
        {
            const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
            if (!base || address < reinterpret_cast<uintptr_t>(base))
                return false;
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(
                base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
            const uintptr_t rva = address - reinterpret_cast<uintptr_t>(base);
            const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
            for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i)
            {
                const uintptr_t size = section[i].Misc.VirtualSize ? section[i].Misc.VirtualSize : section[i].SizeOfRawData;
                if (rva >= section[i].VirtualAddress && rva < section[i].VirtualAddress + size)
                    return (section[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
            }
            return false;
        }

        bool IsMruClass(const void* objectClass)
        {
            if (!objectClass)
                return false;
            __try
            {
                return *reinterpret_cast<const char* const*>(
                    reinterpret_cast<const uint8_t*>(objectClass) + kClassLabelOffset) == kMruClassLabel;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // An object carrying the MRU vtable copy (only mru classes with an
        // [MruClass] section get it).
        bool HasMruVtable(const void* object)
        {
            if (!object)
                return false;
            __try
            {
                return *reinterpret_cast<const uintptr_t*>(object) ==
                    reinterpret_cast<uintptr_t>(&g_MruVtable[1]);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // ---- class construction --------------------------------------------

        constexpr size_t kRawValueBytes = 32;
        struct RawMruKeys
        {
            char values[Policy::kKeyCount][kRawValueBytes];
        };

        void CopyRaw(const char* value, char (&out)[kRawValueBytes])
        {
            out[0] = 0;
            if (!value)
                return;
            for (size_t i = 0; i + 1 < kRawValueBytes; ++i)
            {
                out[i] = value[i];
                if (!value[i])
                    return;
            }
            out[kRawValueBytes - 1] = 0;
        }

        // Opens the ODF's ParameterDB scope (a cache hit: GameObjectClass::Find
        // holds its own scope on the same file across BuildClass) and copies
        // the [MruClass] values out before popping it, as tracked does.
        bool ReadMruKeys(const char* odfFile, const uint32_t (&keyHashes)[Policy::kKeyCount], RawMruKeys& keys)
        {
            std::memset(&keys, 0, sizeof(keys));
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
                constexpr uint32_t section = TrackedPhysics::OdfHash("MruClass");
                for (int i = 0; i < Policy::kKeyCount; ++i)
                    CopyRaw(g_RawGet(&scope, section, keyHashes[i]), keys.values[i]);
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

        bool StampMruClass(void* objectClass)
        {
            __try
            {
                uint8_t* const bytes = reinterpret_cast<uint8_t*>(objectClass);
                *reinterpret_cast<const char**>(bytes + kClassLabelOffset) = kMruClassLabel;
                // Team-slot range: the Utility category (user, 2026-11-19), not
                // the hover craft's Offense range the class ctor copied from
                // its prototype (1.5 GameObjectClass ctor, all_decompiled.c
                // 189591-189592). The build gate and unit panel read
                // +0x13C/+0x140 (GOG FUN_005ae660.c lines 69-74).
                *reinterpret_cast<int*>(bytes + kClassMinSlotOffset) = kUtilityMinSlot;
                *reinterpret_cast<int*>(bytes + kClassMaxSlotOffset) = kUtilityMaxSlot;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool SwapToMruVtable(void* object)
        {
            __try
            {
                auto* vptr = reinterpret_cast<uintptr_t*>(object);
                if (*vptr != g_HoverVtable)
                    return false;
                *vptr = reinterpret_cast<uintptr_t>(&g_MruVtable[1]);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // ---- the menu --------------------------------------------------------

        void LogMenuDecision(long decision, const void* object)
        {
            if (InterlockedExchange(&g_MenuDecision, decision) == decision)
                return;
            if (decision == 1)
            {
                LogShimA(LogLevel::Info, kComponent,
                    "menu on (single player): obj=%p slots 7/8/9 = Drop Repair (0x%X), Drop Ammo (0x%X), "
                    "Deploy (0x%X); drops enabled when ready",
                    object, Policy::kModeDropRepair, Policy::kModeDropAmmo, Policy::kModeDeploy);
            }
            else if (decision == 2)
            {
                LogShimA(LogLevel::Info, kComponent,
                    "menu on (network game, mission opt-in): obj=%p slots 7/8/9 = Drop Repair, Drop Ammo, Deploy "
                    "on this machine's own MRUs", object);
            }
            else
            {
                LogShimA(LogLevel::Info, kComponent,
                    "menu and gameplay off (network game without the mission opt-in): obj=%p keeps the stock "
                    "hover menu", object);
            }
        }

        bool ReadModeList(const void* object, int32_t (&modes)[Policy::kModeSlots], uint32_t& enabled);
        void EnforceNoIndependence(void* object, MruObjectState& state);
        void ClearAttackSlot(void* self);

        // ---- per-object state ------------------------------------------------

        MruObjectState LoadState(const void* object)
        {
            MruObjectState state;
            AcquireSRWLockShared(&g_ObjectStateLock);
            const auto it = g_ObjectStates.find(reinterpret_cast<uintptr_t>(object));
            if (it != g_ObjectStates.end())
                state = it->second;
            ReleaseSRWLockShared(&g_ObjectStateLock);
            return state;
        }

        void StoreState(const void* object, const MruObjectState& state)
        {
            AcquireSRWLockExclusive(&g_ObjectStateLock);
            try
            {
                g_ObjectStates[reinterpret_cast<uintptr_t>(object)] = state;
            }
            catch (...)
            {
                // Out of memory: the object runs without state this frame.
            }
            ReleaseSRWLockExclusive(&g_ObjectStateLock);
        }

        void EraseState(const void* object)
        {
            AcquireSRWLockExclusive(&g_ObjectStateLock);
            g_ObjectStates.erase(reinterpret_cast<uintptr_t>(object));
            ReleaseSRWLockExclusive(&g_ObjectStateLock);
            AcquireSRWLockExclusive(&g_RefusedLock);
            g_LastRefused.erase(reinterpret_cast<uintptr_t>(object));
            ReleaseSRWLockExclusive(&g_RefusedLock);
        }

        // Records the refusal decision for `object`; true when it differs
        // from the last one (refused `what`, or 0 for an order that passed).
        bool RefusalChanged(const void* object, int refusedWhat)
        {
            bool changed = false;
            AcquireSRWLockExclusive(&g_RefusedLock);
            try
            {
                int& last = g_LastRefused[reinterpret_cast<uintptr_t>(object)];
                changed = last != refusedWhat;
                last = refusedWhat;
            }
            catch (...)
            {
                // Out of memory: log it as a change.
                changed = true;
            }
            ReleaseSRWLockExclusive(&g_RefusedLock);
            return changed;
        }

        // ---- engine calls (each under SEH, no C++ objects inside) -------------

        bool ReadClassPointer(const void* object, void*& objectClass)
        {
            __try
            {
                objectClass = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(object) + kObjClass);
                return objectClass != nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool LookupClassData(const void* object, MruClassData& data, void*& objectClass)
        {
            if (!ReadClassPointer(object, objectClass))
                return false;
            bool found = false;
            AcquireSRWLockShared(&g_ClassDataLock);
            const auto it = g_ClassData.find(reinterpret_cast<uintptr_t>(objectClass));
            if (it != g_ClassData.end())
            {
                data = it->second;
                found = true;
            }
            ReleaseSRWLockShared(&g_ClassDataLock);
            return found;
        }

        uint32_t SafeGetHandle(void* object)
        {
            if (!g_GetHandle || !object)
                return 0;
            __try
            {
                return g_GetHandle(object);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 0;
            }
        }

        // -1 when the handle is dead or the call faults.
        long SafeGetCurAmmo(uint32_t handle)
        {
            if (!handle)
                return -1;
            __try
            {
                return g_GetCurAmmo(handle);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return -1;
            }
        }

        // -1 when the handle is dead or the call faults (the engine returns
        // -1234 for a dead handle).
        float SafeGetCurHealth(uint32_t handle)
        {
            if (!handle)
                return -1.0f;
            __try
            {
                return g_GetCurHealth(handle);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return -1.0f;
            }
        }

        void SafeAddHealth(uint32_t handle, float amount)
        {
            __try
            {
                g_AddHealth(handle, amount);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        void SafeAddAmmo(uint32_t handle, long amount)
        {
            __try
            {
                g_AddAmmo(handle, amount);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        bool SafeSetCommand(void* object, int what)
        {
            __try
            {
                g_SetCommand(object, what);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool ReadWhats(const void* object, int& pendingWhat, int& currentWhat)
        {
            __try
            {
                const auto* p = static_cast<const uint8_t*>(object);
                std::memcpy(&pendingWhat, p + kObjPendingWhat, sizeof(pendingWhat));
                std::memcpy(&currentWhat, p + kObjCurrentWhat, sizeof(currentWhat));
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // What the service scan and the drop read off one object.
        struct ObjectInfo
        {
            int classId;
            int team;
            double posit[3];
        };

        bool ReadObjectInfo(const void* object, ObjectInfo& info)
        {
            __try
            {
                const auto* p = static_cast<const uint8_t*>(object);
                const auto* objectClass = *reinterpret_cast<const uint8_t* const*>(p + kObjClass);
                const auto* obj76 = *reinterpret_cast<const uint8_t* const*>(p + kObjObj76);
                if (!objectClass || !obj76)
                    return false;
                std::memcpy(&info.classId, objectClass + kClassId, sizeof(info.classId));
                std::memcpy(&info.team, p + kObjTeam, sizeof(info.team));
                std::memcpy(info.posit, obj76 + kObj76Matrix + kMatrixPosit, sizeof(info.posit));
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool ReadMatrix(const void* object, uint8_t (&matrix)[kMatrixBytes])
        {
            __try
            {
                const auto* obj76 = *reinterpret_cast<const uint8_t* const*>(
                    static_cast<const uint8_t*>(object) + kObjObj76);
                if (!obj76)
                    return false;
                std::memcpy(matrix, obj76 + kObj76Matrix, sizeof(matrix));
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool SafeIsAlly(void* object, void* other)
        {
            __try
            {
                return g_IsAlly(object, other) != 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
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

        // Dispenser::Simulate's build sequence (FUN_004b5da0.c lines 79-89):
        // Build, the carrier's velocity for a non-structure pod, hand it to
        // the AiMission, SetOwner(carrier). Dispenser's SetTarget (line 88,
        // the carrier's target) is left out: a pod has nothing to aim at.
        // False when a call faulted; `pod` is whatever Build returned.
        bool SafeBuildPod(void* podClass, const uint8_t (&matrix)[kMatrixBytes], int team, void* mru, void*& pod)
        {
            pod = nullptr;
            __try
            {
                pod = g_Build(podClass, matrix, team, 0, -1, nullptr);
                if (!pod)
                    return true;
                int classId = 0;
                std::memcpy(&classId, static_cast<const uint8_t*>(podClass) + kClassId, sizeof(classId));
                if (classId != 2 && classId != 7 && classId != 5)
                    g_SetVelocity(pod, static_cast<const uint8_t*>(mru) + kObjVelocity);
                void* mission = g_AiMissionGetCurrent();
                if (mission)
                {
                    const auto add = reinterpret_cast<FnAiMissionAdd>(
                        (*reinterpret_cast<void* const* const*>(mission))[7]);
                    add(mission, pod);
                }
                g_SetOwner(pod, mru);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                // Whatever was built stays; the caller logs the fault.
                return false;
            }
            return true;
        }

        // The engine's object vector (GameObject::objectList: _Myfirst +0,
        // _Mylast +4), as rts_commands.cpp SnapshotObjects.
        constexpr size_t kMaxObjects = 4096;
        void* g_ObjectScratch[kMaxObjects] = {};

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
                if (available > kMaxObjects)
                    return 0;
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

        // ---- gameplay ---------------------------------------------------------

        bool BudgetLeft(volatile long& budget)
        {
            return InterlockedDecrement(&budget) >= 0;
        }

        int PodIndex(Policy::Action action)
        {
            return action == Policy::Action::DropAmmo ? 1 : 0;
        }

        long GaugeOf(void* object)
        {
            const long gauge = SafeGetCurAmmo(SafeGetHandle(object));
            return gauge > 0 ? gauge : 0;
        }

        // ---- network play (mission opt-in) ----------------------------------

        Policy::Ownership ReadOwnership(const void* object)
        {
            uint8_t type = 0;
            bool readable = false;
            __try
            {
                type = *(static_cast<const uint8_t*>(object) + kObjOwnershipType);
                readable = true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                readable = false;
            }
            return Policy::OwnershipOf(readable, type);
        }

        // A remote copy's synced ratios and its maxima (curHealth and
        // curAmmo are not kept current on a remote copy).
        struct RemoteVitals
        {
            float healthRatio;
            float maxHealth;
            float ammoRatio;
            long maxAmmo;
        };

        bool ReadRemoteVitals(const void* object, RemoteVitals& v)
        {
            __try
            {
                const auto* p = static_cast<const uint8_t*>(object);
                uint32_t maxAmmoRaw = 0;
                std::memcpy(&v.healthRatio, p + kObjHealthRatio, sizeof(float));
                std::memcpy(&v.maxHealth, p + kObjMaxHealth, sizeof(float));
                std::memcpy(&v.ammoRatio, p + kObjAmmoRatio, sizeof(float));
                std::memcpy(&maxAmmoRaw, p + ObjectLayout::kGameObjectMaxAmmoObfuscated, sizeof(maxAmmoRaw));
                v.maxAmmo = static_cast<long>(maxAmmoRaw ^ ObjectLayout::kGameObjectAmmoObfuscationKey);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // -1 when unreadable.
        float RemoteHealth(const RemoteVitals& v)
        {
            if (!std::isfinite(v.healthRatio) || !std::isfinite(v.maxHealth) || !(v.maxHealth > 0.0f))
                return -1.0f;
            return v.healthRatio * v.maxHealth;
        }

        long RemoteAmmo(const RemoteVitals& v)
        {
            if (!std::isfinite(v.ammoRatio) || v.maxAmmo <= 0 || v.ammoRatio < 0.0f)
                return -1;
            return static_cast<long>(v.ammoRatio * static_cast<float>(v.maxAmmo) + 0.5f);
        }

        // Owner side: the latest deploy state per handle for the mission
        // script (EXU PollMruDeployChange). Oldest dropped when full.
        void QueueDeployChange(uint32_t handle, bool deployed)
        {
            if (!handle)
                return;
            bool dropped = false;
            AcquireSRWLockExclusive(&g_DeployQueueLock);
            try
            {
                bool merged = false;
                for (DeployChange& e : g_DeployQueue)
                {
                    if (e.handle == handle)
                    {
                        e.deployed = deployed;
                        merged = true;
                        break;
                    }
                }
                if (!merged)
                {
                    if (g_DeployQueue.size() >= kDeployQueueCap)
                    {
                        g_DeployQueue.pop_front();
                        dropped = true;
                    }
                    g_DeployQueue.push_back(DeployChange{ handle, deployed });
                }
            }
            catch (...)
            {
            }
            ReleaseSRWLockExclusive(&g_DeployQueueLock);
            if (dropped && BudgetLeft(g_NetworkLogBudget))
            {
                LogShimA(LogLevel::Warn, kComponent,
                    "network: deploy change queue full (%u, mission script not polling); oldest dropped",
                    static_cast<unsigned>(kDeployQueueCap));
            }
        }

        Policy::GameplayMode CurrentMode()
        {
            if (!g_RowsBound)
                return Policy::GameplayMode::Off;
            return Policy::ModeFor(Hooks::IsSinglePlayerSession(), g_GameplayOn,
                g_NetworkOptIn.load(std::memory_order_acquire),
                g_OwnerCheck.load(std::memory_order_acquire) == OwnerCheck::Bound);
        }

        // The MRU entries show in single player, and in a network game only
        // on this machine's own MRUs.
        bool MenuOn(const void* object)
        {
            const Policy::GameplayMode mode = CurrentMode();
            return mode == Policy::GameplayMode::SinglePlayer ||
                (mode == Policy::GameplayMode::Network && ReadOwnership(object) == Policy::Ownership::Local);
        }

        const char* RoleName(Policy::ServiceRole role)
        {
            switch (role)
            {
            case Policy::ServiceRole::Owner:
                return "owner";
            case Policy::ServiceRole::Replica:
                return "replica";
            default:
                return "single player";
            }
        }

        // Change-only decision line for a pod refused on gauge: once per
        // object until a drop passes again.
        void NotePodBlock(void* object, MruObjectState& state, const Policy::Config& c,
            Policy::Action action, Policy::DropBlock block, long gauge)
        {
            bool& logged = state.podBlockLogged[PodIndex(action)];
            if (block == Policy::DropBlock::None)
                logged = false;
            if (block != Policy::DropBlock::Gauge || logged)
                return;
            logged = true;
            if (BudgetLeft(g_PodBlockLogBudget))
            {
                LogShimA(LogLevel::Info, kComponent, "obj=%p %s pod blocked: gauge %ld < cost %ld", object,
                    Policy::ActionName(action), gauge, Policy::PodCost(c, action));
            }
        }

        void DeployMru(void* object, MruObjectState& state, const char* why)
        {
            state.deployed = true;
            state.sawIdleCurrent = false;
            const bool stopped = SafeSetCommand(object, Policy::kWhatStop);
            if (BudgetLeft(g_DeployLogBudget))
            {
                LogShimA(LogLevel::Info, kComponent, "obj=%p deployed (%s); Stop order %s", object, why,
                    stopped ? "given" : "faulted");
            }
        }

        void PackMru(void* object, MruObjectState& state, const char* why)
        {
            state.deployed = false;
            state.sawIdleCurrent = false;
            if (BudgetLeft(g_DeployLogBudget))
                LogShimA(LogLevel::Info, kComponent, "obj=%p undeployed (%s)", object, why);
        }

        void MarkPodFailed(void* objectClass, int index, const char* name)
        {
            bool first = false;
            AcquireSRWLockExclusive(&g_ClassDataLock);
            const auto it = g_ClassData.find(reinterpret_cast<uintptr_t>(objectClass));
            if (it != g_ClassData.end() && !it->second.podFailed[index])
            {
                it->second.podFailed[index] = true;
                first = true;
            }
            ReleaseSRWLockExclusive(&g_ClassDataLock);
            if (first)
            {
                LogShimA(LogLevel::Warn, kComponent,
                    "class %p: pod class \"%s\" not found; Drop %s stays disabled", objectClass, name,
                    index == 0 ? "Repair" : "Ammo");
            }
        }

        // Builds the pod behind the MRU and charges the gauge. True when a
        // pod was built (the cooldown then restarts).
        bool DropPod(void* object, void* objectClass, const Policy::Config& c, Policy::Action action)
        {
            const char* name = Policy::PodClass(c, action);
            void* podClass = SafeFindClass(name);
            if (!podClass)
            {
                MarkPodFailed(objectClass, PodIndex(action), name);
                return false;
            }
            uint8_t matrix[kMatrixBytes] = {};
            ObjectInfo self{};
            if (!ReadMatrix(object, matrix) || !ReadObjectInfo(object, self))
                return false;
            double posit[3] = {};
            float front[3] = {};
            std::memcpy(posit, matrix + kMatrixPosit, sizeof(posit));
            std::memcpy(front, matrix + kMatrixFront, sizeof(front));
            double dropAt[3] = {};
            Policy::DropPosition(posit, front, Policy::kPodDropBackOffset, dropAt);
            std::memcpy(matrix + kMatrixPosit, dropAt, sizeof(dropAt));

            void* pod = nullptr;
            const bool clean = SafeBuildPod(podClass, matrix, self.team, object, pod);
            // A pod that exists is charged and starts the cooldown, even if
            // a later step (velocity, mission, owner) faulted.
            const bool built = pod != nullptr;
            const long cost = Policy::PodCost(c, action);
            if (built && cost > 0)
                SafeAddAmmo(SafeGetHandle(object), -cost);
            if (BudgetLeft(g_DropLogBudget))
            {
                LogShimA(built && clean ? LogLevel::Info : LogLevel::Warn, kComponent,
                    "obj=%p %s: pod \"%s\" %s team=%d at (%.1f, %.1f, %.1f) cost=%ld",
                    object, Policy::ActionName(action), name,
                    !built ? (clean ? "Build returned null" : "Build faulted")
                           : (clean ? "built" : "built, a follow-up call faulted"),
                    self.team, dropAt[0], dropAt[1], dropAt[2], built ? cost : 0L);
            }
            return built;
        }

        // Hook point for an AI deploy rule. None by design: the user chose
        // "commands only" (2026-11-19). MRUs deploy only when ordered
        // (Docs/MRU_CLASS.md "AI deploy"). A future rule must leave player-team
        // MRUs alone (the user's team is [0x00917B00], FUN_004ab380.c lines
        // 326-328) and must hold its own order still: the deploy hold packs
        // an MRU whose pending or current order moves.
        enum class AiDeployRequest : int
        {
            None,
            Deploy,
            Pack,
        };

        // Test-only: OPENSHIM_TEST_MRU_DEPLOY_CYCLE_S=N (1..600) deploys every
        // MRU for N seconds, packs it for N seconds, and repeats, so a
        // background live test can see the deploy/pack animation without
        // menu input (key picks don't reach a background window). Unset = 0.
        DWORD TestDeployCycleMs()
        {
            static const DWORD cycleMs = []() -> DWORD {
                char value[16] = {};
                const DWORD len = GetEnvironmentVariableA("OPENSHIM_TEST_MRU_DEPLOY_CYCLE_S", value,
                                                          static_cast<DWORD>(sizeof(value)));
                if (len == 0 || len >= sizeof(value))
                    return 0;
                const long seconds = std::strtol(value, nullptr, 10);
                if (seconds < 1 || seconds > 600)
                    return 0;
                LogShimA(LogLevel::Warn, kComponent, "TEST deploy cycle on: %ld s deployed, %ld s packed", seconds,
                    seconds);
                return static_cast<DWORD>(seconds) * 1000u;
            }();
            return cycleMs;
        }

        AiDeployRequest AiDeployHook(void* /*object*/, const MruObjectState& state,
                                     const Policy::Config& /*config*/)
        {
            const DWORD cycleMs = TestDeployCycleMs();
            if (cycleMs == 0)
                return AiDeployRequest::None;
            const bool wantDeployed = ((GetTickCount64() / cycleMs) % 2u) == 1u;
            if (wantDeployed && !state.deployed)
                return AiDeployRequest::Deploy;
            if (!wantDeployed && state.deployed)
                return AiDeployRequest::Pack;
            return AiDeployRequest::None;
        }

        // One service tick: every friendly helicopter/vehicle inside the
        // radius (any order, moving or not), at most kMaxServiceTargets.
        // Owner (network game): writes local targets and charges remote ones
        // what their own machine grants (capped at their synced headroom).
        // Replica: writes only this machine's craft, from the synced gauge,
        // and drains nothing (the owner's drain replicates).
        void ServiceTick(void* object, const Policy::Config& c, MruObjectState& state, Policy::ServiceRole role)
        {
            ObjectInfo self{};
            if (!ReadObjectInfo(object, self))
                return;
            const bool replica = role == Policy::ServiceRole::Replica;
            const uint32_t selfHandle = SafeGetHandle(object);
            long gauge = -1;
            if (replica)
            {
                RemoteVitals sv{};
                if (ReadRemoteVitals(object, sv))
                    gauge = RemoteAmmo(sv);
            }
            else
            {
                gauge = SafeGetCurAmmo(selfHandle);
            }
            if (gauge < 0)
                gauge = 0;
            const size_t n = SnapshotObjects(g_ObjectScratch, kMaxObjects);
            int targets = 0;
            float healed = 0.0f;
            long reloaded = 0;
            long drained = 0;
            long remoteCharged = 0;
            for (size_t i = 0; i < n && targets < Policy::kMaxServiceTargets; ++i)
            {
                void* const other = g_ObjectScratch[i];
                const bool isSelf = other == object;
                if (isSelf && !c.serviceSelf)
                    continue;
                ObjectInfo t{};
                if (!ReadObjectInfo(other, t) || !Policy::IsServiceClassId(t.classId))
                    continue;
                const bool ally = t.team > 0 && t.team != self.team && SafeIsAlly(object, other);
                if (!Policy::IsFriendlyTeam(self.team, t.team, ally))
                    continue;
                if (!Policy::InRadius(t.posit[0] - self.posit[0], t.posit[1] - self.posit[1],
                                      t.posit[2] - self.posit[2], c.serviceRadius))
                    continue;
                const Policy::Ownership owner = role == Policy::ServiceRole::SinglePlayer
                    ? Policy::Ownership::Unknown : ReadOwnership(other);
                if (!Policy::RoleServes(role, owner))
                    continue;
                const bool remoteTarget = role == Policy::ServiceRole::Owner && owner == Policy::Ownership::Remote;
                const uint32_t handle = isSelf ? selfHandle : SafeGetHandle(other);
                RemoteVitals v{};
                float before = -1.0f;
                if (remoteTarget)
                {
                    if (ReadRemoteVitals(other, v))
                        before = RemoteHealth(v);
                }
                else
                {
                    before = SafeGetCurHealth(handle);
                }
                if (!(before > 0.0f))
                    continue;
                ++targets;

                const float repair = Policy::RepairGrant(c.repairPerTick, c.ammoPerRepair,
                                                         static_cast<float>(gauge) - state.drainCarry);
                if (repair > 0.0f)
                {
                    float served = 0.0f;
                    if (remoteTarget)
                    {
                        served = Policy::RemoteServed(repair, before, v.maxHealth);
                    }
                    else
                    {
                        SafeAddHealth(handle, repair);
                        served = SafeGetCurHealth(handle) - before;
                    }
                    if (served > 0.0f)
                    {
                        healed += served;
                        const long d = Policy::TakeDrain(state.drainCarry, served, c.ammoPerRepair, gauge);
                        if (d > 0)
                        {
                            if (!replica)
                                SafeAddAmmo(selfHandle, -d);
                            gauge -= d;
                            drained += d;
                            if (remoteTarget)
                                remoteCharged += d;
                        }
                    }
                }

                // Reloading itself from its own gauge would only move ammo
                // in a circle.
                if (isSelf)
                    continue;
                const long reload = Policy::ReloadGrant(c.reloadPerTick, c.ammoPerReload,
                                                        static_cast<float>(gauge) - state.drainCarry);
                if (reload <= 0)
                    continue;
                long served = 0;
                if (remoteTarget)
                {
                    const long ammoBefore = RemoteAmmo(v);
                    if (ammoBefore < 0)
                        continue;
                    served = static_cast<long>(Policy::RemoteServed(static_cast<float>(reload),
                        static_cast<float>(ammoBefore), static_cast<float>(v.maxAmmo)));
                }
                else
                {
                    const long ammoBefore = SafeGetCurAmmo(handle);
                    if (ammoBefore < 0)
                        continue;
                    SafeAddAmmo(handle, reload);
                    served = SafeGetCurAmmo(handle) - ammoBefore;
                }
                if (served > 0)
                {
                    reloaded += served;
                    const long d = Policy::TakeDrain(state.drainCarry, static_cast<float>(served),
                                                     c.ammoPerReload, gauge);
                    if (d > 0)
                    {
                        if (!replica)
                            SafeAddAmmo(selfHandle, -d);
                        gauge -= d;
                        drained += d;
                        if (remoteTarget)
                            remoteCharged += d;
                    }
                }
            }

            const bool costed = c.ammoPerRepair > 0.0f || c.ammoPerReload > 0.0f;
            const bool empty = costed && gauge <= 0;
            if (empty != state.gaugeWasEmpty)
            {
                state.gaugeWasEmpty = empty;
                LogShimA(LogLevel::Info, kComponent, "obj=%p (%s) gauge %s", object, RoleName(role),
                    empty ? "empty: costed service stops (free service continues)" : "refilled: costed service resumes");
            }
            if ((healed > 0.0f || reloaded > 0) && BudgetLeft(g_ServiceLogBudget))
            {
                LogShimA(LogLevel::Info, kComponent,
                    "obj=%p service tick (%s): %d unit(s) in range, healed=%.0f reloaded=%ld drained=%ld "
                    "remoteCharged=%ld gauge=%ld%s",
                    object, RoleName(role), targets, healed, reloaded, drained, remoteCharged, gauge,
                    replica ? " (synced gauge, not drained here)" : "");
            }
        }

        // ---- deploy animation (Docs/MRU_DEPLOY_ANIMATION.md) ---------------

        void* ReadObj76(void* object)
        {
            __try
            {
                return *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(object) + kObjObj76);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        // 1: the slot is ours and running. 0: ours but finished (stop it).
        // -1: freed (the entity delete callback stops an object's anims) or
        // reused by another object, so it must not be stopped: AnimObj_Stop
        // lowers the active count whatever the slot holds (FUN_0062a5d0.c).
        int DeployAnimSlot(int handle, const void* obj76)
        {
            __try
            {
                uint8_t* entry = nullptr;
                if (g_AnimStatus(handle, &entry) != 0 || !entry)
                    return -1;
                const auto* header = *reinterpret_cast<const uint8_t* const*>(entry + kAnimEntryHeader);
                if (!header || *reinterpret_cast<const void* const*>(header + kAnimHeaderObj76) != obj76)
                    return -1;
                return *reinterpret_cast<const int*>(entry) == kAnimRunning ? 1 : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return -1;
            }
        }

        void SafeAnimStop(int handle)
        {
            __try
            {
                g_AnimStop(handle);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        int SafeAnimStart(void* obj76, int index)
        {
            __try
            {
                int handle = -1;
                return g_AnimStart(obj76, index, &handle) == 0 ? handle : -1;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return -1;
            }
        }

        // Plays VDF ANIM 0 when `deployed` turns on and ANIM 1 when it turns
        // off, as TurretTank::Simulate does, and stops a finished one
        // (TurretTank's reap, 1.5 TurretTank_Simulate). Local and visual:
        // driven by the owner's deploy state or the relayed remote one.
        void SyncDeployAnim(void* object, MruObjectState& state, bool deployed)
        {
            // Single player only until a network test shows the moving parts'
            // collision cannot desync a lockstep game (Docs/MRU_DEPLOY_ANIMATION.md).
            if (!g_AnimOn || !Hooks::IsSinglePlayerSession())
                return;
            void* obj76 = ReadObj76(object);
            if (!obj76)
                return;
            if (state.animHandle >= 0)
            {
                const int slot = DeployAnimSlot(state.animHandle, obj76);
                if (slot == 0)
                    SafeAnimStop(state.animHandle);
                if (slot != 1)
                    state.animHandle = -1;
            }
            if (deployed == state.animDeployed)
                return;
            state.animDeployed = deployed;
            const int index = deployed ? kAnimDeployIndex : kAnimUndeployIndex;
            if (state.animHandle >= 0)
            {
                SafeAnimStop(state.animHandle);
                state.animHandle = -1;
            }
            if (state.animMissing[index])
                return;
            const int handle = SafeAnimStart(obj76, index);
            if (handle >= 0)
            {
                state.animHandle = handle;
                if (BudgetLeft(g_AnimLogBudget))
                {
                    LogShimA(LogLevel::Info, kComponent, "obj=%p %s animation started (VDF ANIM index %d, slot %d)",
                        object, deployed ? "deploy" : "undeploy", index, handle);
                }
                return;
            }
            state.animMissing[index] = true;
            if (BudgetLeft(g_AnimLogBudget))
            {
                LogShimA(LogLevel::Info, kComponent,
                    "obj=%p no %s animation (AnimObj_Start failed for VDF ANIM index %d); the model stays still",
                    object, deployed ? "deploy" : "undeploy", index);
            }
        }

        // A remote MRU in a network game: service this machine's craft while
        // the owner's relayed deploy state (or serviceDeployed 0) allows.
        void ReplicaTick(void* object, const Policy::Config& c, MruObjectState& state, float dt)
        {
            const bool active = Policy::ServiceActive(c, state.remoteDeployed);
            if (active != state.replicaServiceWasActive)
            {
                state.replicaServiceWasActive = active;
                state.serviceAccumulator = 0.0f;
                if (BudgetLeft(g_NetworkLogBudget))
                {
                    LogShimA(LogLevel::Info, kComponent,
                        "obj=%p replica service %s (owner %s, relayed by the mission script)", object,
                        active ? "on" : "off", state.remoteDeployed ? "deployed" : "packed");
                }
            }
            if (active && Policy::ConsumeTick(state.serviceAccumulator, dt, c.serviceInterval))
                ServiceTick(object, c, state, Policy::ServiceRole::Replica);
        }

        // Slot 15 work after the stock Simulate: cooldown, the queued drop,
        // the deploy hold, the AI hook point, the service tick. In a network
        // game only the owner runs this; a remote copy runs ReplicaTick.
        void MruTick(void* object, float dt, Policy::GameplayMode mode)
        {
            MruClassData data;
            void* objectClass = nullptr;
            if (!LookupClassData(object, data, objectClass))
                return;
            const Policy::Config& c = data.config;
            MruObjectState state = LoadState(object);
            Policy::ServiceRole role = Policy::ServiceRole::SinglePlayer;
            if (mode == Policy::GameplayMode::Network)
            {
                const Policy::Ownership owner = ReadOwnership(object);
                const Policy::OwnershipReset reset = Policy::OnOwnership(state.ownership, state.ownershipSeen, owner);
                if (reset.changed)
                {
                    if (reset.clearDeployed)
                        state.deployed = false;
                    if (reset.clearRemoteDeployed)
                        state.remoteDeployed = false;
                    state.pendingDrop = Policy::Action::None;
                    state.sawIdleCurrent = false;
                    // A new owner reports its packed state to the others.
                    state.reportedDeployed = owner == Policy::Ownership::Local;
                    if (BudgetLeft(g_NetworkLogBudget))
                    {
                        LogShimA(LogLevel::Info, kComponent,
                            "obj=%p owner changed (now %s): deploy states cleared", object,
                            owner == Policy::Ownership::Local ? "this machine"
                            : owner == Policy::Ownership::Remote ? "another machine" : "unknown");
                    }
                }
                if (owner == Policy::Ownership::Remote)
                {
                    ReplicaTick(object, c, state, dt);
                    SyncDeployAnim(object, state, state.remoteDeployed);
                }
                if (owner != Policy::Ownership::Local)
                {
                    StoreState(object, state);
                    return;
                }
                role = Policy::ServiceRole::Owner;
            }
            state.cooldownLeft = Policy::TickCooldown(state.cooldownLeft, dt);

            if (state.pendingDrop != Policy::Action::None)
            {
                const Policy::Action action = state.pendingDrop;
                state.pendingDrop = Policy::Action::None;
                const long gauge = GaugeOf(object);
                const Policy::DropBlock block = Policy::WhyNoDrop(
                    c, action, state.cooldownLeft, gauge, data.podFailed[PodIndex(action)]);
                NotePodBlock(object, state, c, action, block, gauge);
                if (block == Policy::DropBlock::None)
                {
                    if (DropPod(object, objectClass, c, action))
                        state.cooldownLeft = c.podCooldown;
                }
                else if (BudgetLeft(g_DropLogBudget))
                {
                    LogShimA(LogLevel::Info, kComponent, "obj=%p %s refused at drop time: %s", object,
                        Policy::ActionName(action), Policy::DropBlockName(block));
                }
            }

            EnforceNoIndependence(object, state);

            if (state.deployed)
            {
                int pendingWhat = 0;
                int currentWhat = 0;
                if (ReadWhats(object, pendingWhat, currentWhat) &&
                    !Policy::KeepsDeploy(pendingWhat, currentWhat, state.sawIdleCurrent))
                {
                    PackMru(object, state, "given a move order");
                }
            }

            switch (AiDeployHook(object, state, c))
            {
            case AiDeployRequest::Deploy:
                if (!state.deployed)
                    DeployMru(object, state, "AI rule");
                break;
            case AiDeployRequest::Pack:
                if (state.deployed)
                    PackMru(object, state, "AI rule");
                break;
            default:
                break;
            }

            const bool active = Policy::ServiceActive(c, state.deployed);
            if (active != state.serviceWasActive)
            {
                state.serviceWasActive = active;
                state.serviceAccumulator = 0.0f;
                LogShimA(LogLevel::Info, kComponent, "obj=%p service %s (radius %.1f, %s)", object,
                    active ? "on" : "off", c.serviceRadius,
                    c.serviceRadius <= 0.0f ? "serviceRadius 0"
                    : c.serviceDeployed     ? (state.deployed ? "deployed" : "not deployed")
                                            : "serviceDeployed 0");
            }
            if (active && Policy::ConsumeTick(state.serviceAccumulator, dt, c.serviceInterval))
                ServiceTick(object, c, state, role);

            if (mode == Policy::GameplayMode::Network &&
                Policy::TakeDeployChange(state.deployed, state.reportedDeployed))
            {
                QueueDeployChange(SafeGetHandle(object), state.deployed);
            }

            SyncDeployAnim(object, state, state.deployed);
            StoreState(object, state);
        }

        // Slot 15 of the MRU vtable copy. A remote copy runs it too.
        void __fastcall MruSimulateHook(void* self, void* /*edx*/, float dt)
        {
            reinterpret_cast<FnSimulate>(g_Thunks + kSimulateSlot * kThunkStride)(self, dt);
            const Policy::GameplayMode mode = CurrentMode();
            if (mode == Policy::GameplayMode::Off)
                return;
            MruTick(self, dt, mode);
        }

        // Slot 0 of the MRU vtable copy.
        void* __fastcall MruDestructorHook(void* self, void* /*edx*/, unsigned int flags)
        {
            EraseState(self);
            return reinterpret_cast<FnDestructor>(g_Thunks + kDestructorSlot * kThunkStride)(self, flags);
        }

        // Enabled bits for slots 7-9: a drop when it could go now, Deploy
        // (or Undeploy) always.
        void MenuEnables(void* object, int (&enables)[Policy::kMenuEntryCount])
        {
            for (int i = 0; i < Policy::kMenuEntryCount; ++i)
                enables[i] = 1;
            MruClassData data;
            void* objectClass = nullptr;
            if (!LookupClassData(object, data, objectClass))
                return;
            MruObjectState state = LoadState(object);
            const long gauge = GaugeOf(object);
            const bool wasLogged[2] = { state.podBlockLogged[0], state.podBlockLogged[1] };
            for (int i = 0; i < Policy::kMenuEntryCount; ++i)
            {
                const Policy::Action action = Policy::kMenuEntries[i].action;
                if (Policy::IsPodAction(action))
                {
                    // A greyed entry's key and click never reach the pick
                    // hook, so the gauge refusal is logged here.
                    const Policy::DropBlock block = Policy::WhyNoDrop(data.config, action, state.cooldownLeft,
                        gauge, data.podFailed[PodIndex(action)]);
                    NotePodBlock(object, state, data.config, action, block, gauge);
                    enables[i] = block == Policy::DropBlock::None ? 1 : 0;
                }
            }
            if (state.podBlockLogged[0] != wasLogged[0] || state.podBlockLogged[1] != wasLogged[1])
                StoreState(object, state);
        }

        // Stock Cloak/Decloak (FUN_004aefa0(7) in HoverCraft::UpdateModeList) owns slot 7 on a
        // cloak-capable craft; leave it there so a cloaked MRU can still decloak.
        constexpr int32_t kModeCloak = 0x18;
        constexpr int32_t kModeDecloak = 0x19;
        bool g_CloakSkipLogged = false;

        // attackInSlot3: the list read before the fill shows the stock
        // Attack entry (0xE) in slot 3; non-combat clears it then.
        void FillMruMenu(void* self, const int (&enables)[Policy::kMenuEntryCount], bool& attackInSlot3)
        {
            auto* modeList = static_cast<uint8_t*>(self) + kObjModeList;
            int32_t modes[Policy::kModeSlots] = {};
            uint32_t enabled = 0;
            const bool listRead = ReadModeList(self, modes, enabled);
            attackInSlot3 = listRead && Policy::ClearsAttackSlot(modes);
            for (int i = 0; i < Policy::kMenuEntryCount; ++i)
            {
                const Policy::MenuEntry& e = Policy::kMenuEntries[i];
                if (listRead && (modes[e.slot] == kModeCloak || modes[e.slot] == kModeDecloak))
                {
                    if (!g_CloakSkipLogged)
                    {
                        g_CloakSkipLogged = true;
                        LogShimA(LogLevel::Info, kComponent,
                            "menu probe: obj=%p slot %d holds stock Cloak/Decloak (0x%X); MRU entry 0x%X skipped",
                            self, e.slot, modes[e.slot], e.mode);
                    }
                    continue;
                }
                g_SetMode(modeList, e.slot, e.mode, enables[i]);
            }
        }

        // Slot 23 of the MRU vtable copy. Craft::Simulate calls it every
        // frame for a unit on the user's team (FUN_004ab380.c lines
        // 326-328), so the enabled bits follow the cooldown and gauge.
        void __fastcall MruUpdateModeListHook(void* self, void* /*edx*/)
        {
            reinterpret_cast<FnThisVoid>(g_Thunks + kUpdateModeListSlot * kThunkStride)(self);
            if (!g_RowsBound)
                return;
            const Policy::GameplayMode mode = CurrentMode();
            if (mode == Policy::GameplayMode::SinglePlayer)
            {
                LogMenuDecision(1, self);
            }
            else if (mode == Policy::GameplayMode::Network)
            {
                // Another machine's MRU keeps the stock menu here.
                if (ReadOwnership(self) != Policy::Ownership::Local)
                    return;
                LogMenuDecision(2, self);
            }
            else
            {
                if (!Hooks::IsSinglePlayerSession())
                    LogMenuDecision(0, self);
                return;
            }
            int enables[Policy::kMenuEntryCount] = {};
            MenuEnables(self, enables);
            bool attackInSlot3 = false;
            __try
            {
                FillMruMenu(self, enables, attackInSlot3);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                // Fail closed: the stock fill above stands.
            }
            if (attackInSlot3)
                ClearAttackSlot(self);
        }

        bool ReadModeList(const void* object, int32_t (&modes)[Policy::kModeSlots], uint32_t& enabled)
        {
            __try
            {
                const auto* list = static_cast<const uint8_t*>(object) + kObjModeList;
                std::memcpy(modes, list, sizeof(modes));
                std::memcpy(&enabled, list + kModeListEnabled, sizeof(enabled));
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool ReadPendingWhat(const void* object, int& what)
        {
            __try
            {
                std::memcpy(&what, static_cast<const uint8_t*>(object) + kObjPendingWhat, sizeof(what));
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // ---- non-combat (user, 2026-11-20) -----------------------------------
        //
        // An MRU is pure utility, like the Tug or Scavenger: no Attack entry,
        // no attack order from any source, and no targets picked on its own,
        // whatever its aiName or weapons. Same gate as the rest of the
        // gameplay: an object with the MRU vtable copy, MruGameplay on,
        // single player.
        //
        //  * Menu: slot 3 (HoverCraft::UpdateModeList puts Attack 0xE there,
        //    FUN_004ebd60.c line 19) is set to 0, as stock
        //    TurretTank::UpdateModeList does (FUN_005f5a50.c line 19).
        //  * Orders: entry detours on both GameObject::SetCommand variants
        //    drop CMD_ATTACK for an MRU before anything is written, so its
        //    pending order (+0xC8..) stays as it was:
        //    - SetCommand(what, GameObject*) 0x004DBD60, which
        //      ControlPanel::BroadcastCommand calls per selected unit
        //      (FUN_004a7050.c lines 9-13): right-click, the Attack submenu,
        //      OverView. The other selected units still get the order.
        //    - SetCommand(AiCmdInfo*) 0x004DBAF0, which copies the 8-dword
        //      command to +0xC8 (FUN_004dbaf0.c; what is dword 1, +0xCC):
        //      the native Attack(me, him, priority) builds what = 4 and calls
        //      it (FUN_005cb820.c, the Lua "Attack" binding 0x00504440).
        //  * Own targets: the AI process's independence (UnitProcess +0x18;
        //    1.5 PDB fields.tsv UnitProcess.independence at 20, Redux +4) is
        //    held at 0, the write stock SetIndependence makes
        //    (FUN_005cb620.c: process = [obj+0xFC], process+0x18 = v), so
        //    OffensiveProcess::DoSubTask returns at once (FUN_00583520.c
        //    lines 29-31) and picks no target. The closest-enemy query
        //    0x00463240 answers none for an MRU, which covers the FollowTask
        //    cover fire independence does not gate (FUN_004d3b80.c lines
        //    113-151, non-dispenser weapons only).

        using FnSetCommandObj = void (__thiscall*)(void*, int, void*);
        using FnSetCommandInfo = void (__thiscall*)(void*, const void*);
        using FnSetCommandWhat = void (__thiscall*)(void*, int);
        using FnEnemyWithin = void* (__cdecl*)(void*, float*);

        // Stolen prologues, all position independent.
        // 0x004DBD60: push ebp; mov ebp,esp; push -1 (SEH frame setup follows).
        constexpr uint8_t kSetCommandObjPrologue[5] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF };
        // 0x004DBAF0: push ebp; mov ebp,esp; push ecx; push esi.
        constexpr uint8_t kSetCommandInfoPrologue[5] = { 0x55, 0x8B, 0xEC, 0x51, 0x56 };
        // 0x004DBCE0: push ebp; mov ebp,esp; push ecx; mov [ebp-4],ecx
        // (1+2+1+3 bytes: a 5-byte steal would split the mov).
        constexpr uint8_t kSetCommandWhatPrologue[7] = { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC };
        // 0x00463240: push ebp; mov ebp,esp; sub esp,100h.
        constexpr uint8_t kEnemyWithinPrologue[9] = { 0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x00, 0x01, 0x00, 0x00 };
        constexpr size_t kCmdInfoWhat = 4;
        constexpr size_t kObjAiProcess = 0xFC;
        constexpr size_t kProcessIndependence = 0x18;
        constexpr size_t kProcessSaveState = 0x24;
        constexpr char kUnitProcessType[] = ".?AVUnitProcess@@";

        InlineDetour32 g_SetCommandObjDetour;
        InlineDetour32 g_SetCommandInfoDetour;
        InlineDetour32 g_SetCommandWhatDetour;
        InlineDetour32 g_EnemyWithinDetour;
        FnSetCommandObj g_OrigSetCommandObj = nullptr;
        FnSetCommandInfo g_OrigSetCommandInfo = nullptr;
        FnSetCommandWhat g_OrigSetCommandWhat = nullptr;
        FnEnemyWithin g_OrigEnemyWithin = nullptr;
        bool g_AttackSlotLogged = false;

        bool IsNonCombatMru(const void* object)
        {
            return g_Installed && g_RowsBound && HasMruVtable(object) &&
                CurrentMode() != Policy::GameplayMode::Off;
        }

        bool ReadCmdInfoWhat(const void* info, int& what)
        {
            if (!info)
                return false;
            __try
            {
                std::memcpy(&what, static_cast<const uint8_t*>(info) + kCmdInfoWhat, sizeof(what));
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // True when the order must be dropped for `object`. Called only
        // for an MRU (HasMruVtable already true). Logs change-only per
        // object and order (an order that passes resets it), with the global
        // budget as a backstop against a script that alternates orders.
        bool RefuseForMru(const void* object, int what, const char* path)
        {
            if (!IsNonCombatMru(object))
                return false;
            const bool refuse = Policy::RefusesOrder(what);
            const bool changed = RefusalChanged(object, refuse ? what : 0);
            if (refuse && changed && BudgetLeft(g_RefuseLogBudget))
            {
                LogShimA(LogLevel::Info, kComponent,
                    "obj=%p order what=%d (%s) via %s refused: mru takes no attack or hunt orders (pending order kept)",
                    object, what, what == Policy::kWhatHunt ? "Hunt" : "Attack", path);
            }
            return refuse;
        }

        // GameObject::SetCommand(AiCommand what, GameObject* who), thiscall ret 8.
        void __fastcall SetCommandObjHook(void* self, void* /*edx*/, int what, void* who)
        {
            if (HasMruVtable(self) && RefuseForMru(self, what, "SetCommand(what, target)"))
                return;
            g_OrigSetCommandObj(self, what, who);
        }

        // GameObject::SetCommand(const AiCmdInfo*), thiscall ret 4.
        void __fastcall SetCommandInfoHook(void* self, void* /*edx*/, const void* info)
        {
            int what = 0;
            if (HasMruVtable(self) && ReadCmdInfoWhat(info, what) && RefuseForMru(self, what, "SetCommand(AiCmdInfo)"))
                return;
            g_OrigSetCommandInfo(self, info);
        }

        // GameObject::SetCommand(AiCommand what), thiscall ret 4
        // (FUN_004dbce0: priority, who and path cleared, what at +0xCC).
        // Also the path of the MRU's own Deploy Stop (SafeSetCommand), which
        // passes.
        void __fastcall SetCommandWhatHook(void* self, void* /*edx*/, int what)
        {
            if (HasMruVtable(self) && RefuseForMru(self, what, "SetCommand(what)"))
                return;
            g_OrigSetCommandWhat(self, what);
        }

        // Closest-enemy query (craft, float* range), cdecl; null = none.
        void* __cdecl EnemyWithinHook(void* craft, float* range)
        {
            if (IsNonCombatMru(craft))
            {
                if (BudgetLeft(g_EnemyQueryLogBudget))
                {
                    LogShimA(LogLevel::Info, kComponent,
                        "obj=%p closest-enemy query answered none: mru picks no targets", craft);
                }
                return nullptr;
            }
            return g_OrigEnemyWithin(craft, range);
        }

        // ---- pod pickup gate --------------------------------------------------
        //
        // An MRU never collects a repair or ammo pod (it would eat its own
        // drop). PowerUp::RegCollision (GOG FUN_005a9ea0, main vtable slot
        // 18) calls main-vtable slot 25 (+0x64) with the collider GameObject
        // when the collider is class 1/6/2, the pod is not consumed (flags
        // 0x1000200) and the collider is local (FUN_005a9ea0.c lines 191-196).
        // Slot 25 is HealthPowerup::GivePower 0x004E9220 (vtable 0x0087AAE0)
        // and AmmoPowerup::GivePower 0x0046D1C0 (vtable 0x008755A4); both
        // are __thiscall(pod, GameObject* target), RET 4, al = applied.
        // Each asks slot 24 (+0x60, can-give) first; on false it plays the
        // reject sound and returns false, on true it adds health/ammo, plays
        // the pickup sound and sets pod flag 0x200 (consumed). A false return
        // makes RegCollision take its normal-collision branch (clsn_info
        // copy, FUN_005a9ea0.c lines 233-245), so the pod stays untouched.
        // The hook returns false for an MRU target without calling the
        // original: no power, no sound, no flag. `target` is the complete
        // GameObject (Ammo reads its +0 vtable, Health its +0x18 one), the
        // pointer HasMruVtable reads.
        using FnGivePower = bool (__thiscall*)(void*, void*);
        // Both entries: push ebp; mov ebp,esp; sub esp,0Ch (1+2+3 bytes).
        constexpr uint8_t kGivePowerPrologue[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C };

        InlineDetour32 g_HealthGivePowerDetour;
        InlineDetour32 g_AmmoGivePowerDetour;
        FnGivePower g_OrigHealthGivePower = nullptr;
        FnGivePower g_OrigAmmoGivePower = nullptr;
        volatile long g_PodSkipLogBudget = 256;
        // Change-only log: the collision repeats every frame while the MRU
        // rests on the pod. Game thread only.
        void* g_LastSkipMru = nullptr;
        void* g_LastSkipPod = nullptr;

        bool SkipPodPickupForMru(void* pod, void* target)
        {
            if (!IsNonCombatMru(target))
                return false;
            if ((pod != g_LastSkipPod || target != g_LastSkipMru) && BudgetLeft(g_PodSkipLogBudget))
            {
                char odf[16] = {};
                if (!Hooks::TryGetCraftOdfName(pod, odf, sizeof(odf)))
                    std::snprintf(odf, sizeof(odf), "?");
                LogShimA(LogLevel::Info, kComponent, "obj=%p skipped pod pickup \"%s\" pod=%p", target, odf, pod);
            }
            g_LastSkipMru = target;
            g_LastSkipPod = pod;
            return true;
        }

        bool __fastcall HealthGivePowerHook(void* self, void* /*edx*/, void* target)
        {
            if (SkipPodPickupForMru(self, target))
                return false;
            return g_OrigHealthGivePower(self, target);
        }

        bool __fastcall AmmoGivePowerHook(void* self, void* /*edx*/, void* target)
        {
            if (SkipPodPickupForMru(self, target))
                return false;
            return g_OrigAmmoGivePower(self, target);
        }

        bool ReadAiProcess(const void* object, uintptr_t& process, uintptr_t& vtable)
        {
            process = 0;
            vtable = 0;
            __try
            {
                process = *reinterpret_cast<const uintptr_t*>(static_cast<const uint8_t*>(object) + kObjAiProcess);
                if (process)
                    vtable = *reinterpret_cast<const uintptr_t*>(process);
                return process != 0 && vtable != 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Reads the field into `before`; writes 0 when it was not 0.
        bool ClearIndependence(uintptr_t process, int& before)
        {
            __try
            {
                auto* field = reinterpret_cast<int*>(process + kProcessIndependence);
                before = *field;
                if (before != 0)
                    *field = 0;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // UnitProcess.saveState (1.5 PDB fields.tsv: 32, Redux +4 = 0x24).
        bool ReadSaveState(uintptr_t process, int& saveState)
        {
            __try
            {
                saveState = *reinterpret_cast<const int*>(process + kProcessSaveState);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // From MruTick (slot 15, gameplay gated), every frame: a script's
        // SetIndependence(h, 1) or a fresh process is undone within a frame.
        void EnforceNoIndependence(void* object, MruObjectState& state)
        {
            uintptr_t process = 0;
            uintptr_t vtable = 0;
            if (!ReadAiProcess(object, process, vtable))
                return;
            // Only a UnitProcess has independence at +0x18; a piloted MRU
            // runs a UserProcess, whose +0x18 is something else (1.5 PDB
            // fields.tsv: UserProcess.nav at 20).
            if (!Hooks::VtableDerivesFrom(vtable, kUnitProcessType))
            {
                if (!state.processSkipLogged)
                {
                    state.processSkipLogged = true;
                    LogShimA(LogLevel::Info, kComponent,
                        "obj=%p AI process %p is not a UnitProcess (piloted?); independence left alone",
                        object, reinterpret_cast<void*>(process));
                }
                return;
            }
            state.processSkipLogged = false;
            int before = 0;
            if (!ClearIndependence(process, before) || before == 0)
                return;
            if (BudgetLeft(g_IndependenceLogBudget))
            {
                LogShimA(LogLevel::Info, kComponent,
                    "obj=%p independence %d -> 0: mru picks no targets", object, before);
            }
            // S1: an attack sub-state entered before the clamp (FUN_00583520.c
            // lines 160-178 save state/who into +0x24/+0x28) is not reverted
            // here. The stock revert (lines 179-189) runs only inside
            // DoSubTask, which now returns early on independence 0 (lines
            // 29-31), and its return 1 drives the transition in the caller;
            // writing nextState from outside is not verified safe. Log it.
            int saveState = 0;
            if (!state.retaliationLogged && ReadSaveState(process, saveState) && saveState != 0)
            {
                state.retaliationLogged = true;
                LogShimA(LogLevel::Info, kComponent,
                    "obj=%p retaliation in progress at clamp (saveState=%d); attack sub-state left to finish",
                    object, saveState);
            }
        }

        bool SafeClearAttackSlot(void* self)
        {
            __try
            {
                g_SetMode(static_cast<uint8_t*>(self) + kObjModeList, Policy::kSlotAttack, 0, 0);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // From MruUpdateModeListHook after the MRU entries: no Attack entry.
        void ClearAttackSlot(void* self)
        {
            if (SafeClearAttackSlot(self) && !g_AttackSlotLogged)
            {
                g_AttackSlotLogged = true;
                LogShimA(LogLevel::Info, kComponent,
                    "menu: obj=%p slot %d Attack removed (mru takes no attack orders)", self, Policy::kSlotAttack);
            }
        }

        // The order and query gates. Each row is verified before its detour
        // goes in (ResolveEngineAddress then keeps it bound, so the features
        // that call these functions still bind after the JMP). A detour that
        // does not install leaves that path stock and says so.
        void InstallNonCombatGates()
        {
            uint32_t setCommandObj = 0, setCommandInfo = 0, setCommandWhat = 0, enemyWithin = 0;
            const HookEngine::EngineRow rows[] = {
                { "GameObjectSetCommandObj", &setCommandObj },
                { "GameObjectSetCommandInfo", &setCommandInfo },
                { "GameObjectSetCommand", &setCommandWhat },
                { "AiFireBlockHelperGetEnemyWithin", &enemyWithin },
            };
            if (!HookEngine::BindEngineRows("MRU non-combat", rows))
            {
                LogShimA(LogLevel::Warn, kComponent,
                    "non-combat order gates off: an engine row did not bind (attack orders reach the mru)");
                return;
            }
            const bool obj = InstallInlineDetour32(g_SetCommandObjDetour, setCommandObj,
                reinterpret_cast<void*>(&SetCommandObjHook), sizeof(kSetCommandObjPrologue),
                kSetCommandObjPrologue, sizeof(kSetCommandObjPrologue),
                reinterpret_cast<void* volatile*>(&g_OrigSetCommandObj));
            const bool info = InstallInlineDetour32(g_SetCommandInfoDetour, setCommandInfo,
                reinterpret_cast<void*>(&SetCommandInfoHook), sizeof(kSetCommandInfoPrologue),
                kSetCommandInfoPrologue, sizeof(kSetCommandInfoPrologue),
                reinterpret_cast<void* volatile*>(&g_OrigSetCommandInfo));
            const bool what = InstallInlineDetour32(g_SetCommandWhatDetour, setCommandWhat,
                reinterpret_cast<void*>(&SetCommandWhatHook), sizeof(kSetCommandWhatPrologue),
                kSetCommandWhatPrologue, sizeof(kSetCommandWhatPrologue),
                reinterpret_cast<void* volatile*>(&g_OrigSetCommandWhat));
            const bool enemy = InstallInlineDetour32(g_EnemyWithinDetour, enemyWithin,
                reinterpret_cast<void*>(&EnemyWithinHook), sizeof(kEnemyWithinPrologue),
                kEnemyWithinPrologue, sizeof(kEnemyWithinPrologue),
                reinterpret_cast<void* volatile*>(&g_OrigEnemyWithin));
            LogShimA((obj && info && what && enemy) ? LogLevel::Info : LogLevel::Warn, kComponent,
                "non-combat gates: SetCommand(what, target) 0x%08X %s, SetCommand(AiCmdInfo) 0x%08X %s, "
                "SetCommand(what) 0x%08X %s, closest-enemy query 0x%08X %s; "
                "attack and hunt refused, menu slot 3 cleared when it holds Attack, independence held at 0",
                setCommandObj, obj ? "detoured" : "NOT installed (stock)",
                setCommandInfo, info ? "detoured" : "NOT installed (stock)",
                setCommandWhat, what ? "detoured" : "NOT installed (stock)",
                enemyWithin, enemy ? "detoured" : "NOT installed (stock)");
        }

        void InstallPodPickupGate()
        {
            uint32_t healthGive = 0, ammoGive = 0;
            const HookEngine::EngineRow rows[] = {
                { "HealthPowerupGivePower", &healthGive },
                { "AmmoPowerupGivePower", &ammoGive },
            };
            if (!HookEngine::BindEngineRows("MRU pod pickup", rows))
            {
                LogShimA(LogLevel::Warn, kComponent,
                    "pod pickup gate off: an engine row did not bind (an mru collects pods)");
                return;
            }
            const bool health = InstallInlineDetour32(g_HealthGivePowerDetour, healthGive,
                reinterpret_cast<void*>(&HealthGivePowerHook), sizeof(kGivePowerPrologue),
                kGivePowerPrologue, sizeof(kGivePowerPrologue),
                reinterpret_cast<void* volatile*>(&g_OrigHealthGivePower));
            const bool ammo = InstallInlineDetour32(g_AmmoGivePowerDetour, ammoGive,
                reinterpret_cast<void*>(&AmmoGivePowerHook), sizeof(kGivePowerPrologue),
                kGivePowerPrologue, sizeof(kGivePowerPrologue),
                reinterpret_cast<void* volatile*>(&g_OrigAmmoGivePower));
            LogShimA((health && ammo) ? LogLevel::Info : LogLevel::Warn, kComponent,
                "pod pickup gate: HealthPowerup::GivePower 0x%08X %s, AmmoPowerup::GivePower 0x%08X %s; "
                "an mru collects no repair or ammo pod",
                healthGive, health ? "detoured" : "NOT installed (stock)",
                ammoGive, ammo ? "detoured" : "NOT installed (stock)");
        }

        // ---- install ---------------------------------------------------------

        bool BuildMruVtable(uintptr_t stockVtable, uintptr_t stockUpdateModeList)
        {
            void* stock[kHoverVtableSlots + 2] = {};
            if (!HookEngine::ReadMemory(static_cast<uint32_t>(stockVtable - sizeof(void*)), stock, sizeof(stock)))
                return false;
            // stock[0] is the RTTI locator, stock[1 + i] slot i, and
            // stock[1 + 42] must not be game code: that pins the slot count.
            for (size_t i = 0; i < kHoverVtableSlots; ++i)
            {
                if (!IsExecutableAddress(reinterpret_cast<uintptr_t>(stock[1 + i])))
                    return false;
            }
            if (IsMainImageCode(reinterpret_cast<uintptr_t>(stock[1 + kHoverVtableSlots])))
                return false;
            if (reinterpret_cast<uintptr_t>(stock[1 + kUpdateModeListSlot]) != stockUpdateModeList)
                return false;

            if (!g_Thunks)
            {
                g_Thunks = static_cast<uint8_t*>(VirtualAlloc(nullptr, kHoverVtableSlots * kThunkStride,
                                                              MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
                if (!g_Thunks)
                    return false;
                for (size_t i = 0; i < kHoverVtableSlots; ++i)
                {
                    // jmp dword ptr [stockVtable + 4*i]; int3; int3
                    uint8_t* thunk = g_Thunks + i * kThunkStride;
                    const uint32_t slotAddress = static_cast<uint32_t>(stockVtable + i * sizeof(void*));
                    thunk[0] = 0xFF;
                    thunk[1] = 0x25;
                    std::memcpy(thunk + 2, &slotAddress, sizeof(slotAddress));
                    thunk[6] = 0xCC;
                    thunk[7] = 0xCC;
                }
                DWORD oldProtect = 0;
                if (!VirtualProtect(g_Thunks, kHoverVtableSlots * kThunkStride, PAGE_EXECUTE_READ, &oldProtect))
                {
                    VirtualFree(g_Thunks, 0, MEM_RELEASE);
                    g_Thunks = nullptr;
                    return false;
                }
                FlushInstructionCache(GetCurrentProcess(), g_Thunks, kHoverVtableSlots * kThunkStride);
            }

            g_MruVtable[0] = stock[0];
            for (size_t i = 0; i < kHoverVtableSlots; ++i)
                g_MruVtable[1 + i] = g_Thunks + i * kThunkStride;
            g_MruVtable[1 + kUpdateModeListSlot] = reinterpret_cast<void*>(&MruUpdateModeListHook);
            g_MruVtable[1 + kSimulateSlot] = reinterpret_cast<void*>(&MruSimulateHook);
            g_MruVtable[1 + kDestructorSlot] = reinterpret_cast<void*>(&MruDestructorHook);
            return true;
        }

        void GiveUp(const char* what)
        {
            g_GaveUp = true;
            LogShimA(LogLevel::Warn, kComponent, "classLabel=mru not installed: %s", what);
        }

        // [SinglePlayer] MruGameplay (default off, read once): single player
        // only. A network game needs the mission's opt-in instead.
        bool ReadGameplayOption()
        {
            bool option = false;
            if (!TryGetUserConfigBool(Hooks::kUserConfigSinglePlayerSection, kGameplayOption, option))
                option = false;
            if (!option)
            {
                LogShimA(LogLevel::Info, kComponent,
                    "gameplay off in single player ([SinglePlayer] %s = 0); a network game needs the mission opt-in",
                    kGameplayOption);
            }
            return option;
        }

        // The deploy animation's rows, bound apart so a miss turns off only
        // the animation.
        bool BindAnimRows()
        {
            if (EnvFlagEnabled(kAnimKillSwitch))
            {
                LogShimA(LogLevel::Info, kComponent, "deploy animation off (%s set)", kAnimKillSwitch);
                return false;
            }
            uint32_t start = 0, status = 0, stop = 0;
            const HookEngine::EngineRow rows[] = {
                { "AnimObjStart", &start },
                { "AnimObjStatus", &status },
                { "AnimObjStop", &stop },
            };
            if (!HookEngine::BindEngineRows("MRU deploy animation", rows))
            {
                LogShimA(LogLevel::Warn, kComponent, "deploy animation off: an AnimObj row did not bind");
                return false;
            }
            g_AnimStart = reinterpret_cast<FnAnimObjStart>(start);
            g_AnimStatus = reinterpret_cast<FnAnimObjStatus>(status);
            g_AnimStop = reinterpret_cast<FnAnimObjStop>(stop);
            return true;
        }

        // The gameplay rows, needed by the option and the mission opt-in
        // alike. Missing rows or the kill switch leave the class a plain
        // hover with the `mru` label: no menu entries, no service.
        bool BindGameplayRows()
        {
            if (EnvFlagEnabled(kGameplayKillSwitch))
            {
                LogShimA(LogLevel::Info, kComponent, "gameplay off (%s set)", kGameplayKillSwitch);
                return false;
            }
            uint32_t addHealth = 0, addAmmo = 0, getHealth = 0, getAmmo = 0, findClass = 0, aiMission = 0;
            uint32_t setVelocity = 0, setOwner = 0, setCommand = 0, isAlly = 0;
            const HookEngine::EngineRow rows[] = {
                { "MruAddHealthByHandle", &addHealth },
                { "MruAddAmmoByHandle", &addAmmo },
                { "MruGetCurHealthByHandle", &getHealth },
                { "MruGetCurAmmoByHandle", &getAmmo },
                { "GameObjectClassFindByName", &findClass },
                { "AiMissionGetCurrent", &aiMission },
                { "GameObjectSetVelocity", &setVelocity },
                { "GameObjectSetOwner", &setOwner },
                { "GameObjectSetCommand", &setCommand },
                { "RtsPowerIsAlly", &isAlly },
            };
            if (!HookEngine::BindEngineRows("MRU gameplay", rows))
            {
                LogShimA(LogLevel::Warn, kComponent, "gameplay off: an engine row did not bind");
                return false;
            }
            const uintptr_t build = HookEngine::ResolveNamedAddress("GameObjectClass::Build");
            const uintptr_t objectList = HookEngine::ResolveNamedAddress("GameObject::objectList");
            if (!build || !objectList || !g_GameObjectGetHandleAddr)
            {
                LogShimA(LogLevel::Warn, kComponent,
                    "gameplay off: GameObjectClass::Build, GameObject::objectList or GameObject::GetHandle unresolved");
                return false;
            }
            g_AddHealth = reinterpret_cast<FnAddHealthByHandle>(addHealth);
            g_AddAmmo = reinterpret_cast<FnAddAmmoByHandle>(addAmmo);
            g_GetCurHealth = reinterpret_cast<FnGetCurHealthByHandle>(getHealth);
            g_GetCurAmmo = reinterpret_cast<FnGetCurAmmoByHandle>(getAmmo);
            g_FindClass = reinterpret_cast<FnFindClassByName>(findClass);
            g_AiMissionGetCurrent = reinterpret_cast<FnAiMissionGetCurrent>(aiMission);
            g_SetVelocity = reinterpret_cast<FnSetVelocity>(setVelocity);
            g_SetOwner = reinterpret_cast<FnSetOwner>(setOwner);
            g_SetCommand = reinterpret_cast<FnSetCommand>(setCommand);
            g_IsAlly = reinterpret_cast<FnIsAlly>(isAlly);
            g_Build = reinterpret_cast<FnBuild>(build);
            g_ObjectListGlobal = objectList;
            g_GetHandle = reinterpret_cast<FnGetHandle>(g_GameObjectGetHandleAddr);
            return true;
        }
    }

    bool MatchMruClassLabel(const char* registeredLabel,
                            const char* odfLabel,
                            int (__cdecl* stricmp)(const char*, const char*))
    {
        if (!g_Installed || !registeredLabel || !odfLabel || !stricmp)
            return false;
        if (stricmp(registeredLabel, kHoverClassLabel) != 0 || stricmp(odfLabel, kMruClassLabel) != 0)
            return false;
        g_MruBuildPending = true;
        return true;
    }

    bool TakeMruBuildPending()
    {
        const bool pending = g_MruBuildPending;
        g_MruBuildPending = false;
        return pending;
    }

    void ConfigureMruClass(void* objectClass, uint32_t odfNameLo, uint32_t odfNameHi)
    {
        if (!g_Installed || !objectClass)
            return;
        if (!StampMruClass(objectClass))
        {
            LogShimA(LogLevel::Warn, kComponent, "HoverCraftClass returned an unreadable class object");
            return;
        }

        char odfName[9] = {};
        std::memcpy(odfName, &odfNameLo, sizeof(odfNameLo));
        std::memcpy(odfName + 4, &odfNameHi, sizeof(odfNameHi));
        char odfFile[16] = {};
        std::snprintf(odfFile, sizeof(odfFile), "%.8s.odf", odfName);

        uint32_t keyHashes[Policy::kKeyCount] = {};
        for (int i = 0; i < Policy::kKeyCount; ++i)
            keyHashes[i] = TrackedPhysics::OdfHash(Policy::KeyName(i));

        RawMruKeys keys{};
        Policy::RawKeys raw;
        const bool read = ReadMruKeys(odfFile, keyHashes, keys);
        if (read)
        {
            for (int i = 0; i < Policy::kKeyCount; ++i)
                raw.values[i] = keys.values[i];
        }
        else
        {
            LogShimA(LogLevel::Warn, kComponent,
                "ODF %.8s: [MruClass] could not be read; plain hover", odfName);
        }
        const Policy::ParseResult parsed = Policy::ParseConfig(raw);
        if (parsed.repairPodNameTooLong || parsed.ammoPodNameTooLong)
        {
            LogShimA(LogLevel::Warn, kComponent,
                "ODF %.8s: %s longer than %u characters; ignored", odfName,
                parsed.repairPodNameTooLong ? "repairPodClass" : "ammoPodClass",
                static_cast<unsigned>(Policy::kPodClassBytes - 1));
        }

        MruClassData data;
        data.config = parsed.config;
        data.sectionPresent = parsed.sectionPresent;
        AcquireSRWLockExclusive(&g_ClassDataLock);
        g_ClassData[reinterpret_cast<uintptr_t>(objectClass)] = data;
        ReleaseSRWLockExclusive(&g_ClassDataLock);

        const Policy::Config& c = data.config;
        LogShimA(LogLevel::Info, kComponent,
            "built ODF %.8s as mru class=%p [MruClass] %s: serviceRadius=%.1f serviceInterval=%.2f "
            "repairPerTick=%.1f reloadPerTick=%.1f ammoPerRepair=%.2f ammoPerReload=%.2f serviceSelf=%d "
            "serviceDeployed=%d podCooldown=%.1f repairPodClass=%s ammoPodClass=%s ammoPerRepairPod=%.1f "
            "ammoPerAmmoPod=%.1f (single player needs [SinglePlayer] %s = 1: %s; a network game needs the mission "
            "opt-in)",
            odfName, objectClass, data.sectionPresent ? "present" : "absent (plain hover menu)",
            c.serviceRadius, c.serviceInterval, c.repairPerTick, c.reloadPerTick, c.ammoPerRepair,
            c.ammoPerReload, c.serviceSelf ? 1 : 0, c.serviceDeployed ? 1 : 0, c.podCooldown,
            c.repairPodClass[0] ? c.repairPodClass : "-", c.ammoPodClass[0] ? c.ammoPodClass : "-",
            c.ammoPerRepairPod, c.ammoPerAmmoPod, kGameplayOption, g_GameplayOn ? "on" : "off");
    }

    void OnHoverObjectBuilt(void* objectClass, void* object)
    {
        if (!g_Installed || !object || !IsMruClass(objectClass))
            return;

        bool sectionPresent = false;
        BuildDecision last = BuildDecision::Unseen;
        AcquireSRWLockShared(&g_ClassDataLock);
        const auto it = g_ClassData.find(reinterpret_cast<uintptr_t>(objectClass));
        if (it != g_ClassData.end())
        {
            sectionPresent = it->second.sectionPresent;
            last = it->second.lastBuild;
        }
        ReleaseSRWLockShared(&g_ClassDataLock);

        BuildDecision decision = BuildDecision::NoSection;
        if (sectionPresent)
            decision = SwapToMruVtable(object) ? BuildDecision::MenuVtable : BuildDecision::VtableMismatch;
        if (decision == last)
            return;

        AcquireSRWLockExclusive(&g_ClassDataLock);
        const auto entry = g_ClassData.find(reinterpret_cast<uintptr_t>(objectClass));
        if (entry != g_ClassData.end())
            entry->second.lastBuild = decision;
        ReleaseSRWLockExclusive(&g_ClassDataLock);

        switch (decision)
        {
        case BuildDecision::MenuVtable:
            LogShimA(LogLevel::Info, kComponent,
                "class %p: objects get the MRU vtable copy (UpdateModeList slot %u), first obj=%p",
                objectClass, static_cast<unsigned>(kUpdateModeListSlot), object);
            break;
        case BuildDecision::NoSection:
            LogShimA(LogLevel::Info, kComponent,
                "class %p: no [MruClass] section; objects stay plain hover, first obj=%p", objectClass, object);
            break;
        default:
            LogShimA(LogLevel::Warn, kComponent,
                "class %p built object %p without the HoverCraft vtable; left as is", objectClass, object);
            break;
        }
    }

    bool IsMruMenuObject(void* object)
    {
        return g_Installed && g_RowsBound && HasMruVtable(object) && MenuOn(object);
    }

    bool IsMruDeployed(void* object)
    {
        return IsMruMenuObject(object) && LoadState(object).deployed;
    }

    bool NoteMruMenuPick(void* object, uint32_t handle, int mode, bool packAll)
    {
        if (!IsMruMenuObject(object))
            return false;

        int32_t modes[Policy::kModeSlots] = {};
        uint32_t enabled = 0;
        const bool listRead = ReadModeList(object, modes, enabled);
        const Policy::Action action = Policy::ActionForMode(mode);
        // An MRU entry is consumed whenever it sits in its slot, even when
        // disabled: its reused id must never reach the stock dispatch.
        const bool consumed = listRead && action != Policy::Action::None &&
            Policy::EntryInItsSlot(modes, mode);
        int pendingWhat = -1;
        ReadPendingWhat(object, pendingWhat);

        const char* result = "stock dispatch";
        if (consumed)
        {
            MruClassData data;
            void* objectClass = nullptr;
            MruObjectState state = LoadState(object);
            if (action == Policy::Action::Deploy)
            {
                if (packAll)
                {
                    if (state.deployed)
                        PackMru(object, state, "menu");
                    result = "undeployed";
                }
                else if (!state.deployed)
                {
                    DeployMru(object, state, "menu");
                    result = "deployed";
                }
                else
                {
                    result = "already deployed";
                }
                StoreState(object, state);
            }
            else if (!LookupClassData(object, data, objectClass))
            {
                result = "no class data, ignored";
            }
            else
            {
                const long gauge = GaugeOf(object);
                const Policy::DropBlock block = Policy::WhyNoDrop(data.config, action, state.cooldownLeft,
                    gauge, data.podFailed[PodIndex(action)]);
                if (block == Policy::DropBlock::None)
                {
                    // Dropped in the next Simulate, as Dispenser::Trigger
                    // arms and Dispenser::Simulate builds.
                    state.pendingDrop = action;
                    result = "drop queued for the next Simulate";
                }
                else
                {
                    NotePodBlock(object, state, data.config, action, block, gauge);
                    result = Policy::DropBlockName(block);
                }
                StoreState(object, state);
            }
        }

        if (InterlockedDecrement(&g_PickLogBudget) >= 0)
        {
            LogShimA(LogLevel::Info, kComponent,
                "menu pick mode=0x%X (%s) on mru obj=%p handle=0x%08X pendingWhat=%d: %s%s",
                mode, consumed ? Policy::ActionName(action) : "stock entry", object, handle, pendingWhat,
                consumed ? "consumed, " : "", result);
        }
        return consumed;
    }

    void InstallMruClassIfPossible()
    {
        if (g_Installed || g_GaveUp)
            return;
        if (EnvFlagEnabled(kKillSwitch))
        {
            if (!g_KillSwitchLogged)
            {
                g_KillSwitchLogged = true;
                LogShimA(LogLevel::Info, kComponent, "classLabel=mru off (%s set)", kKillSwitch);
            }
            return;
        }
        // The alias rides on the Find label compare (pond) and the
        // HoverCraftClass BuildClass/Build detours (tracked).
        if (!IsTrackedVehicleClassInstalled())
            return;

        uint32_t updateModeList = 0;
        uint32_t setMode = 0;
        const HookEngine::EngineRow rows[] = {
            { "HoverCraftUpdateModeList", &updateModeList },
            { "ModeListSetMode", &setMode },
        };
        if (!HookEngine::BindEngineRows("MRU class", rows))
        {
            GiveUp("HoverCraftUpdateModeList or ModeListSetMode did not bind");
            return;
        }
        const uintptr_t openScope = HookEngine::ResolveNamedAddress("ParameterDB::OpenScope");
        const uintptr_t rawGet = HookEngine::ResolveNamedAddress("WeaponPresentation::RawGet");
        const uintptr_t popScope = HookEngine::ResolveNamedAddress("WeaponPresentation::PopScope");
        if (!openScope || !rawGet || !popScope)
        {
            GiveUp("ParameterDB resolves missing");
            return;
        }
        const uintptr_t hoverVtable = HookEngine::EngineAddress("HoverCraftVtable");
        if (!hoverVtable || !Hooks::VtableTypeNameMatches(hoverVtable, ".?AVHoverCraft@@"))
        {
            GiveUp("HoverCraftVtable row missing or not .?AVHoverCraft@@");
            return;
        }
        if (!BuildMruVtable(hoverVtable, updateModeList))
        {
            GiveUp("HoverCraftVtable is not the expected 42-slot table with UpdateModeList in slot 23");
            return;
        }

        g_SetMode = reinterpret_cast<FnSetMode>(setMode);
        g_OpenScope = reinterpret_cast<FnOpenScope>(openScope);
        g_RawGet = reinterpret_cast<FnRawGet>(rawGet);
        g_PopScope = reinterpret_cast<FnPopScope>(popScope);
        g_HoverVtable = hoverVtable;
        g_RowsBound = BindGameplayRows();
        g_AnimOn = g_RowsBound && BindAnimRows();
        g_GameplayOn = g_RowsBound && ReadGameplayOption();
        g_Installed = true;
        // The gates pass through unless MRU gameplay runs (single player
        // option or a mission's network opt-in, which can come later).
        if (g_RowsBound)
        {
            InstallNonCombatGates();
            InstallPodPickupGate();
        }
        LogShimA(LogLevel::Info, kComponent,
            "installed classLabel=mru (HoverCraftClass alias; vtable copy slots %u UpdateModeList, %u Simulate, "
            "%u destructor; kill switch %s); deploy animation %s; gameplay %s",
            static_cast<unsigned>(kUpdateModeListSlot), static_cast<unsigned>(kSimulateSlot),
            static_cast<unsigned>(kDestructorSlot), kKillSwitch, g_AnimOn ? "on" : "off",
            g_GameplayOn ? "on in single player (menu slots 7/8/9, pods, deploy, service); network games need "
                           "the mission opt-in"
            : g_RowsBound ? "off in single player; network games need the mission opt-in"
                          : "off (plain hover menu, no service)");
    }

    bool IsMruClassInstalled()
    {
        return g_Installed;
    }

    bool SetMruNetworkEnabled(bool enabled)
    {
        if (!g_Installed || !g_RowsBound)
        {
            if (enabled && BudgetLeft(g_NetworkLogBudget))
            {
                LogShimA(LogLevel::Info, kComponent, "network-game opt-in refused: mru class %s",
                    g_Installed ? "gameplay rows not bound" : "not installed");
            }
            return false;
        }
        if (enabled && g_OwnerCheck.load(std::memory_order_acquire) == OwnerCheck::Untried)
        {
            // Layout guards, as in producer_rally_points.cpp: IsRemote pins
            // DistributedObject+0x68, SimulateRemoteCopy pins
            // DistributedObject at GameObject+0x18. Not retried.
            uint32_t isRemote = 0;
            uint32_t remoteCopy = 0;
            const HookEngine::EngineRow rows[] = {
                { "DistributedObjectIsRemote", &isRemote },
                { "GameObjectSimulateRemoteCopy", &remoteCopy },
            };
            const bool bound = HookEngine::BindEngineRows("MRU network check", rows) &&
                               isRemote != 0 && remoteCopy != 0;
            g_OwnerCheck.store(bound ? OwnerCheck::Bound : OwnerCheck::Failed, std::memory_order_release);
        }
        if (enabled && g_OwnerCheck.load(std::memory_order_acquire) != OwnerCheck::Bound)
        {
            if (BudgetLeft(g_NetworkLogBudget))
                LogShimA(LogLevel::Warn, kComponent, "network-game opt-in refused: ownership check rows not bound");
            return false;
        }
        const bool was = g_NetworkOptIn.exchange(enabled, std::memory_order_acq_rel);
        if (!enabled)
        {
            AcquireSRWLockExclusive(&g_DeployQueueLock);
            g_DeployQueue.clear();
            ReleaseSRWLockExclusive(&g_DeployQueueLock);
        }
        if (was != enabled)
        {
            LogShimA(LogLevel::Info, kComponent,
                "network-game opt-in %s by the mission (each machine services its own craft; owners deploy, drop "
                "and drain)", enabled ? "set" : "cleared");
        }
        return true;
    }

    bool PollMruDeployChange(uint32_t& handle, bool& deployed)
    {
        bool got = false;
        AcquireSRWLockExclusive(&g_DeployQueueLock);
        if (!g_DeployQueue.empty())
        {
            handle = g_DeployQueue.front().handle;
            deployed = g_DeployQueue.front().deployed;
            g_DeployQueue.pop_front();
            got = true;
        }
        ReleaseSRWLockExclusive(&g_DeployQueueLock);
        return got;
    }

    namespace
    {
        void* SafeObjectFromHandle(uint32_t handle)
        {
            if (!handle)
                return nullptr;
            __try
            {
                return GameObjectFromHandleGog(static_cast<int>(handle));
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }
    }

    int SetMruRemoteDeployed(uint32_t handle, bool deployed)
    {
        if (!g_Installed || CurrentMode() != Policy::GameplayMode::Network)
            return -2;
        void* const object = SafeObjectFromHandle(handle);
        if (!object)
            return -1;
        if (!HasMruVtable(object) || ReadOwnership(object) != Policy::Ownership::Remote)
            return -2;
        int result = 0;
        AcquireSRWLockExclusive(&g_ObjectStateLock);
        try
        {
            MruObjectState& state = g_ObjectStates[reinterpret_cast<uintptr_t>(object)];
            if (state.remoteDeployed != deployed)
            {
                state.remoteDeployed = deployed;
                result = 1;
            }
        }
        catch (...)
        {
            result = -1;
        }
        ReleaseSRWLockExclusive(&g_ObjectStateLock);
        if (result == 1 && BudgetLeft(g_NetworkLogBudget))
        {
            LogShimA(LogLevel::Info, kComponent, "obj=%p handle=0x%08X owner %s (relayed)", object, handle,
                deployed ? "deployed" : "packed");
        }
        return result;
    }

    int GetLocalMruDeployStates(uint32_t* handles, int* deployed, int capacity)
    {
        if (!handles || !deployed || capacity <= 0 || !g_Installed ||
            CurrentMode() != Policy::GameplayMode::Network)
            return 0;
        std::vector<std::pair<void*, bool>> local;
        AcquireSRWLockShared(&g_ObjectStateLock);
        try
        {
            for (const auto& kv : g_ObjectStates)
            {
                if (kv.second.ownershipSeen && kv.second.ownership == Policy::Ownership::Local)
                    local.emplace_back(reinterpret_cast<void*>(kv.first), kv.second.deployed);
            }
        }
        catch (...)
        {
        }
        ReleaseSRWLockShared(&g_ObjectStateLock);
        int count = 0;
        for (const auto& e : local)
        {
            if (count >= capacity)
                break;
            // The cached owner can lag a migration by one tick.
            if (ReadOwnership(e.first) != Policy::Ownership::Local)
                continue;
            const uint32_t handle = SafeGetHandle(e.first);
            if (!handle)
                continue;
            handles[count] = handle;
            deployed[count] = e.second ? 1 : 0;
            ++count;
        }
        return count;
    }

    void ResetMruNetwork()
    {
        const bool was = g_NetworkOptIn.exchange(false, std::memory_order_acq_rel);
        AcquireSRWLockExclusive(&g_DeployQueueLock);
        g_DeployQueue.clear();
        ReleaseSRWLockExclusive(&g_DeployQueueLock);
        if (was)
            LogShimA(LogLevel::Info, kComponent, "network-game opt-in cleared (mission reset)");
    }
}
