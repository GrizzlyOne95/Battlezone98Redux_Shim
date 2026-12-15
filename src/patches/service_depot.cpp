#include "service_depot.h"

#include "bzr_hooks_internal.h"
#include "bzr_object_layout.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "os_version_handshake.h"
#include "service_depot_policy.h"
#include "shim_log.h"
#include "tracked_vehicle_physics.h"

#include <Windows.h>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <unordered_map>

// classLabel = "servicedepot" (combined Hangar + Supply Depot) and
// [SinglePlayer] DepotMultiUnitService (multi-unit servicing for RepairDepot,
// SupplyDepot, and ServiceDepot).
//
// A servicedepot ODF aliases RepairDepotClass (keeping 4CC 'RDEP', team slots
// 0x3C..0x40, and repairRange at +0x160 so stock Get Repair and AI low-health
// retreat work unmodified) and stamps classLabel = "servicedepot". On
// BuildClass, it also parses standard [SupplyDepotClass] keys (supplyRange,
// supplyDelay, supplyAmount, supplySound) from the same ODF.
//
// Get Reload integration:
// - Team::FindSlot (0x005E0FD0): when querying 0x41..0x45 (SupplyDepot) and
//   none is present, falls back to any live servicedepot in 0x3C..0x40 so
//   UpdateModeList enables Get Reload across all craft classes.
// - ReloadProcess::SelectTarget (0x005FC2B0): if a servicedepot in 0x3C..0x40
//   is closer than any SupplyDepot in 0x41..0x45, seeds the explicit target
//   handle for the stock pathbuilder and restores it afterwards.
// - ReloadProcess::Execute (0x005FC5F0): accepts a servicedepot target until
//   ammo is full, then completes the order (state = 3).

namespace BZROpenShim
{
    namespace
    {
        namespace Policy = ServiceDepotPolicy;

        constexpr char kComponent[] = "SERVICEDEPOT";
        constexpr char kServiceDepotClassLabel[] = "servicedepot";
        constexpr char kRepairDepotClassLabel[] = "repairdepot";
        constexpr char kKillSwitch[] = "OPENSHIM_DISABLE_SERVICE_DEPOT";
        constexpr char kIniSection[] = "SinglePlayer";
        constexpr char kIniKey[] = "DepotMultiUnitService";

        // GameObjectClass layout (GOG Redux 2.2.301).
        constexpr size_t kClassLabelOffset = 0x18;
        constexpr size_t kClassPackedNameOffset = 0x30;
        constexpr size_t kDepotClassRangeOffset = 0x160;
        constexpr size_t kDepotClassDelayOffset = 0x164;
        constexpr size_t kDepotClassAmountOffset = 0x168;
        constexpr size_t kDepotClassSoundOffset = 0x16C;

        // GameObject layout (GOG Redux 2.2.301).
        constexpr size_t kObjInterfaceOffset = 0x18;
        constexpr size_t kObjOwnershipTypeOffset = 0x18 + 0x68;
        constexpr uint8_t kOwnershipRemote = 2;
        constexpr size_t kObjOrderTargetHandleOffset = 0xB0;
        constexpr size_t kObjObj76Offset = ObjectLayout::kGameObjectObj76;
        constexpr size_t kObjClassOffset = 0xF8;
        constexpr size_t kObjPosXOffset = 0x108;
        constexpr size_t kObjPosYOffset = 0x10C;
        constexpr size_t kObjPosZOffset = 0x110;
        constexpr size_t kObjTeamOffset = ObjectLayout::kGameObjectActualTeam;
        constexpr size_t kObjTeamListOffset = 0x17C;
        constexpr size_t kObjMaxHealthOffset = 0x208;
        constexpr size_t kObjMaxAmmoObfOffset = ObjectLayout::kGameObjectMaxAmmoObfuscated;
        constexpr size_t kDepotTimerOffset = 0x23C;

        // ReloadProcess layout (FUN_005FC2B0 / FUN_005FC5F0).
        constexpr size_t kReloadProcStateOffset = 0x20;
        constexpr size_t kReloadProcUnitOffset = 0x34;
        constexpr size_t kReloadProcSubTaskOffset = 0x38;
        constexpr size_t kReloadProcTargetHandleOffset = 0x3C;
        constexpr int32_t kReloadProcStateDone = 3;
        constexpr int kArmoryTeamSlot = 3;
        constexpr float kArmoryPreferDistSq = 90000.0f; // 300m, matches FUN_005FC2B0 line 57

        constexpr size_t kMaxObjects = 2048;

        // Function pointer types.
        using FnDepotSimulate = void (__thiscall*)(void*, float);
        using FnRepairBuildClass = void* (__thiscall*)(void*, uint32_t, uint32_t);
        using FnTeamFindSlot = int (__thiscall*)(void*, int, int);
        using FnReloadProcVoid = void (__thiscall*)(void*);
        using FnIsEnemyTeam = uint8_t (__thiscall*)(void*, int);
        // PlaySound3D(name, pos, ctrl) 0x004376C0 forwards ctrl (a GAS control
        // block, NULL for defaults) to PlayGlobalSound; stock callers pass 0.
        // Omitting it let the game read a stale stack slot as the block and
        // copy garbage sound callbacks into the record (StartGASObject crash).
        using FnPlaySound3D = void* (__cdecl*)(const char*, const void*, const void*);
        using FnFindByHandle = void* (__cdecl*)(uint32_t);
        using FnIfaceGetTeam = int (__thiscall*)(void*);
        using FnIfaceGetPos = const void* (__thiscall*)(void*);
        using FnSubTaskExecute = void (__thiscall*)(void*);
        using FnOpenScope = void (__thiscall*)(void*, const char*);
        using FnRawGet = const char* (__thiscall*)(void*, uint32_t, uint32_t);
        using FnPopScope = void (__thiscall*)(void*);

        // Detours.
        InlineDetour32 g_RepairSimDetour;
        InlineDetour32 g_SupplySimDetour;
        InlineDetour32 g_RepairBuildClassDetour;
        InlineDetour32 g_TeamFindSlotDetour;
        InlineDetour32 g_ReloadSelectDetour;
        InlineDetour32 g_ReloadExecuteDetour;

        FnDepotSimulate g_OriginalRepairSim = nullptr;
        FnDepotSimulate g_OriginalSupplySim = nullptr;
        FnRepairBuildClass g_OriginalRepairBuildClass = nullptr;
        FnTeamFindSlot g_OriginalTeamFindSlot = nullptr;
        FnReloadProcVoid g_OriginalReloadSelect = nullptr;
        FnReloadProcVoid g_OriginalReloadExecute = nullptr;

        // Engine helpers.
        FnIsEnemyTeam g_IsEnemyTeam = nullptr;
        FnPlaySound3D g_PlaySound3D = nullptr;
        FnFindByHandle g_FindByHandle = nullptr;
        FnOpenScope g_OpenScope = nullptr;
        FnRawGet g_RawGet = nullptr;
        FnPopScope g_PopScope = nullptr;
        uintptr_t g_ObjectListGlobal = 0;
        uintptr_t g_IsNetGameFlag = 0;
        bool g_MpOwnershipBound = false;

        // State.
        bool g_Installed = false;
        bool g_InstallAttempted = false;
        std::atomic<bool> g_IniMultiUnitEnabled{ false };
        std::atomic<bool> g_MpOptIn{ false };

        thread_local bool g_ServiceDepotBuildPending = false;

        SRWLOCK g_ClassConfigLock = SRWLOCK_INIT;
        std::unordered_map<uintptr_t, Policy::SupplyConfig> g_SupplyConfigs;

        SRWLOCK g_SupplyTimerLock = SRWLOCK_INIT;
        std::unordered_map<uintptr_t, float> g_SupplyTimers;

        void* g_ObjectScratch[kMaxObjects] = {};

        bool IsKillSwitchSet()
        {
            char buf[8] = {};
            const DWORD n = GetEnvironmentVariableA(kKillSwitch, buf, static_cast<DWORD>(sizeof(buf)));
            return n > 0 && buf[0] != '0';
        }

        bool IsNetGameNow()
        {
            if (!g_IsNetGameFlag)
                return false;
            __try
            {
                return *reinterpret_cast<const uint8_t*>(g_IsNetGameFlag) != 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool IsRemoteObject(const void* obj)
        {
            if (!obj || !g_MpOwnershipBound)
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

        bool IsMultiUnitActive()
        {
            const bool isNet = IsNetGameNow();
            if (isNet && !g_MpOwnershipBound)
                return false;
            return Policy::ShouldMultiUnitService(
                g_IniMultiUnitEnabled.load(std::memory_order_relaxed),
                isNet,
                g_MpOptIn.load(std::memory_order_relaxed),
                OsVersionHandshake::MpGateLiftActive());
        }

        bool IsServiceDepotClass(const void* objectClass)
        {
            if (!objectClass)
                return false;
            __try
            {
                const char* label = *reinterpret_cast<const char* const*>(
                    static_cast<const uint8_t*>(objectClass) + kClassLabelOffset);
                return label == kServiceDepotClassLabel;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool IsServiceDepotObject(const void* obj)
        {
            if (!obj)
                return false;
            __try
            {
                const void* cls = *reinterpret_cast<void* const*>(
                    static_cast<const uint8_t*>(obj) + kObjClassOffset);
                return IsServiceDepotClass(cls);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool LookupSupplyConfig(const void* objectClass, Policy::SupplyConfig& out)
        {
            if (!objectClass)
                return false;
            AcquireSRWLockShared(&g_ClassConfigLock);
            const auto it = g_SupplyConfigs.find(reinterpret_cast<uintptr_t>(objectClass));
            const bool found = (it != g_SupplyConfigs.end());
            if (found)
                out = it->second;
            ReleaseSRWLockShared(&g_ClassConfigLock);
            return found;
        }

        void StoreSupplyConfig(const void* objectClass, const Policy::SupplyConfig& cfg)
        {
            AcquireSRWLockExclusive(&g_ClassConfigLock);
            try
            {
                g_SupplyConfigs[reinterpret_cast<uintptr_t>(objectClass)] = cfg;
            }
            catch (...)
            {
            }
            ReleaseSRWLockExclusive(&g_ClassConfigLock);
        }

        void CopyRaw(const char* src, char (&dst)[64])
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

        bool ReadSupplyDepotKeys(const char* odfFile, Policy::RawSupplyKeys& out)
        {
            std::memset(&out, 0, sizeof(out));
            if (!g_OpenScope || !g_RawGet || !g_PopScope || !odfFile)
                return false;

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
                constexpr uint32_t kSection = TrackedPhysics::OdfHash("SupplyDepotClass");
                constexpr uint32_t kKeyRange = TrackedPhysics::OdfHash("supplyRange");
                constexpr uint32_t kKeyDelay = TrackedPhysics::OdfHash("supplyDelay");
                constexpr uint32_t kKeyAmount = TrackedPhysics::OdfHash("supplyAmount");
                constexpr uint32_t kKeySound = TrackedPhysics::OdfHash("supplySound");

                CopyRaw(g_RawGet(&scope, kSection, kKeyRange), out.range);
                CopyRaw(g_RawGet(&scope, kSection, kKeyDelay), out.delay);
                CopyRaw(g_RawGet(&scope, kSection, kKeyAmount), out.amount);
                CopyRaw(g_RawGet(&scope, kSection, kKeySound), out.sound);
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

        uint32_t SafeGetHandle(const void* obj)
        {
            if (!obj)
                return 0;
            __try
            {
                // GameObject::GetHandle (0x00462380): packs (+0x160 << 20) | (+0x15C & 0xFFFFF).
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

        bool SafeReadPosition(const void* obj, float& x, float& y, float& z)
        {
            if (!obj)
                return false;
            __try
            {
                const auto* b = static_cast<const uint8_t*>(obj);
                x = *reinterpret_cast<const float*>(b + kObjPosXOffset);
                y = *reinterpret_cast<const float*>(b + kObjPosYOffset);
                z = *reinterpret_cast<const float*>(b + kObjPosZOffset);
                return std::isfinite(x) && std::isfinite(y) && std::isfinite(z);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        int SafeGetTeam(void* obj)
        {
            if (!obj)
                return -1;
            __try
            {
                void* iface = static_cast<uint8_t*>(obj) + kObjInterfaceOffset;
                void** vtbl = *reinterpret_cast<void***>(iface);
                if (!vtbl || !vtbl[1])
                    return -1;
                return reinterpret_cast<FnIfaceGetTeam>(vtbl[1])(iface);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return -1;
            }
        }

        bool SafeTeamAllowsService(void* depot, void* target)
        {
            if (!g_IsEnemyTeam || !depot || !target)
                return false;
            __try
            {
                const int targetTeam = SafeGetTeam(target);
                const bool depotSeesEnemy = g_IsEnemyTeam(depot, targetTeam) != 0;
                if (!depotSeesEnemy)
                    return true;
                const int depotTeam = *reinterpret_cast<const int*>(
                    static_cast<const uint8_t*>(depot) + kObjTeamOffset);
                const bool targetSeesEnemy = g_IsEnemyTeam(target, depotTeam) != 0;
                return Policy::ServiceTeamAllowed(depotSeesEnemy, targetSeesEnemy);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void SafePlaySoundAt(const char* soundName, void* target)
        {
            if (!g_PlaySound3D || !soundName || soundName[0] == '\0' || !target)
                return;
            __try
            {
                void* iface = static_cast<uint8_t*>(target) + kObjInterfaceOffset;
                void** vtbl = *reinterpret_cast<void***>(iface);
                if (!vtbl || !vtbl[12]) // +0x30 = slot 12
                    return;
                const void* pos = reinterpret_cast<FnIfaceGetPos>(vtbl[12])(iface);
                if (pos)
                    g_PlaySound3D(soundName, pos, nullptr);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        // Direct vtable calls matching stock RepairDepot::Simulate (+0x28 on
        // interface subobject) and SupplyDepot::Simulate (+0x18 on complete
        // object), so we don't depend on handle-lookup indirection.
        using FnIfaceAddHealth = void (__thiscall*)(void*, float);
        using FnObjAddAmmo = void (__thiscall*)(void*, int32_t);

        void SafeApplyRepair(void* target, float amount)
        {
            if (!target || !(amount > 0.0f))
                return;
            __try
            {
                void* iface = static_cast<uint8_t*>(target) + kObjInterfaceOffset;
                void** vtbl = *reinterpret_cast<void***>(iface);
                if (vtbl && vtbl[10]) // +0x28 = slot 10
                    reinterpret_cast<FnIfaceAddHealth>(vtbl[10])(iface, amount);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        void SafeApplySupply(void* target, int32_t amount)
        {
            if (!target || amount <= 0)
                return;
            __try
            {
                void** vtbl = *reinterpret_cast<void***>(target);
                if (vtbl && vtbl[6]) // +0x18 = slot 6
                    reinterpret_cast<FnObjAddAmmo>(vtbl[6])(target, amount);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        bool SafeNeedsRepair(void* target)
        {
            if (!target)
                return false;
            __try
            {
                const auto* b = static_cast<const uint8_t*>(target);
                const float maxHealth = *reinterpret_cast<const float*>(b + kObjMaxHealthOffset);
                if (!(maxHealth > 0.0f))
                    return false;
                // GameObject::GetCurHealth reads +0x204 (float, un-obfuscated
                // on local objects; matches FUN_0046FBD0).
                const float curHealth = *reinterpret_cast<const float*>(b + 0x204);
                return curHealth > 0.0f && curHealth < maxHealth;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool SafeNeedsSupply(void* target)
        {
            if (!target)
                return false;
            __try
            {
                const auto* b = static_cast<const uint8_t*>(target);
                const int32_t maxAmmo = static_cast<int32_t>(
                    *reinterpret_cast<const uint32_t*>(b + kObjMaxAmmoObfOffset) ^
                    ObjectLayout::kGameObjectAmmoObfuscationKey);
                if (maxAmmo <= 0)
                    return false;
                // GameObject::GetCurAmmo reads +0x210 XOR 0x33333333
                // (matches FUN_00417C80).
                const int32_t curAmmo = static_cast<int32_t>(
                    *reinterpret_cast<const uint32_t*>(b + 0x210) ^
                    ObjectLayout::kGameObjectAmmoObfuscationKey);
                return curAmmo >= 0 && curAmmo < maxAmmo;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void RunRepairService(void* depot, float range, float amount, const char* sound, bool multiUnit)
        {
            if (!(range > 0.0f) || !(amount > 0.0f))
                return;
            float dx0 = 0.0f, dy0 = 0.0f, dz0 = 0.0f;
            if (!SafeReadPosition(depot, dx0, dy0, dz0))
                return;

            const bool isNet = IsNetGameNow();
            const size_t n = SnapshotObjects(g_ObjectScratch, kMaxObjects);
            void* closestTarget = nullptr;
            float closestDistSq = range * range;
            size_t servicedCount = 0;

            for (size_t i = 0; i < n; ++i)
            {
                void* other = g_ObjectScratch[i];
                if (!other)
                    continue;
                if (!Policy::ShouldServiceTarget(isNet, IsRemoteObject(other)))
                    continue;
                if (!SafeTeamAllowsService(depot, other))
                    continue;
                if (!SafeNeedsRepair(other))
                    continue;

                float ox = 0.0f, oy = 0.0f, oz = 0.0f;
                if (!SafeReadPosition(other, ox, oy, oz))
                    continue;
                float distSq = 0.0f;
                if (!Policy::InRangeSq(ox - dx0, oy - dy0, oz - dz0, range, distSq))
                    continue;

                if (multiUnit)
                {
                    if (servicedCount < Policy::kMaxServiceTargets)
                    {
                        SafeApplyRepair(other, amount);
                        ++servicedCount;
                        if (!closestTarget || distSq < closestDistSq)
                        {
                            closestTarget = other;
                            closestDistSq = distSq;
                        }
                    }
                }
                else
                {
                    if (distSq < closestDistSq)
                    {
                        closestTarget = other;
                        closestDistSq = distSq;
                    }
                }
            }

            if (!multiUnit && closestTarget)
            {
                SafeApplyRepair(closestTarget, amount);
                servicedCount = 1;
            }

            if (servicedCount > 0 && closestTarget)
            {
                SafePlaySoundAt(sound, closestTarget);
            }
        }

        void RunSupplyService(void* depot, float range, int32_t amount, const char* sound, bool multiUnit)
        {
            if (!(range > 0.0f) || amount <= 0)
                return;
            float dx0 = 0.0f, dy0 = 0.0f, dz0 = 0.0f;
            if (!SafeReadPosition(depot, dx0, dy0, dz0))
                return;

            const bool isNet = IsNetGameNow();
            const size_t n = SnapshotObjects(g_ObjectScratch, kMaxObjects);
            void* closestTarget = nullptr;
            float closestDistSq = range * range;
            size_t servicedCount = 0;

            for (size_t i = 0; i < n; ++i)
            {
                void* other = g_ObjectScratch[i];
                if (!other)
                    continue;
                if (!Policy::ShouldServiceTarget(isNet, IsRemoteObject(other)))
                    continue;
                if (!SafeTeamAllowsService(depot, other))
                    continue;
                if (!SafeNeedsSupply(other))
                    continue;

                float ox = 0.0f, oy = 0.0f, oz = 0.0f;
                if (!SafeReadPosition(other, ox, oy, oz))
                    continue;
                float distSq = 0.0f;
                if (!Policy::InRangeSq(ox - dx0, oy - dy0, oz - dz0, range, distSq))
                    continue;

                if (multiUnit)
                {
                    if (servicedCount < Policy::kMaxServiceTargets)
                    {
                        SafeApplySupply(other, amount);
                        ++servicedCount;
                        if (!closestTarget || distSq < closestDistSq)
                        {
                            closestTarget = other;
                            closestDistSq = distSq;
                        }
                    }
                }
                else
                {
                    if (distSq < closestDistSq)
                    {
                        closestTarget = other;
                        closestDistSq = distSq;
                    }
                }
            }

            if (!multiUnit && closestTarget)
            {
                SafeApplySupply(closestTarget, amount);
                servicedCount = 1;
            }

            if (servicedCount > 0 && closestTarget)
            {
                SafePlaySoundAt(sound, closestTarget);
            }
        }

        // Runs the stock Simulate with the depot timer suppressed so build-anim
        // completion (+0x238) and Building::Simulate(dt) execute identically to
        // stock without performing the stock single-target service block.
        void RunStockSimulateWithoutService(FnDepotSimulate originalFn, void* depot, float dt, float& outNewTimer)
        {
            float savedTimer = 0.0f;
            __try
            {
                auto* timerPtr = reinterpret_cast<float*>(
                    static_cast<uint8_t*>(depot) + kDepotTimerOffset);
                savedTimer = *timerPtr;
                *timerPtr = -1.0e9f;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                originalFn(depot, dt);
                outNewTimer = 0.0f;
                return;
            }

            originalFn(depot, dt);

            outNewTimer = savedTimer + dt;
            __try
            {
                *reinterpret_cast<float*>(
                    static_cast<uint8_t*>(depot) + kDepotTimerOffset) = outNewTimer;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        bool AdvanceSupplyTimer(void* depot, float dt, float delay)
        {
            bool fireSupply = false;
            AcquireSRWLockExclusive(&g_SupplyTimerLock);
            try
            {
                float& t = g_SupplyTimers[reinterpret_cast<uintptr_t>(depot)];
                t += dt;
                if (t > delay)
                {
                    t -= delay;
                    fireSupply = true;
                }
            }
            catch (...)
            {
            }
            ReleaseSRWLockExclusive(&g_SupplyTimerLock);
            return fireSupply;
        }

        void __fastcall RepairDepotSimulateHook(void* thisPtr, void* /*edx*/, float dt)
        {
            if (!g_OriginalRepairSim)
                return;

            const bool isServiceDepot = IsServiceDepotObject(thisPtr);
            const bool multiUnit = IsMultiUnitActive();

            if (!isServiceDepot && !multiUnit)
            {
                g_OriginalRepairSim(thisPtr, dt);
                return;
            }

            float newTimer = 0.0f;
            RunStockSimulateWithoutService(g_OriginalRepairSim, thisPtr, dt, newTimer);

            // Repair tick from RepairDepotClass (+0x160..+0x16C).
            float range = 0.0f;
            float delay = 0.0f;
            float amount = 0.0f;
            char sound[16] = {};
            void* objClass = nullptr;
            bool readOk = false;
            __try
            {
                objClass = *reinterpret_cast<void**>(
                    static_cast<uint8_t*>(thisPtr) + kObjClassOffset);
                if (objClass)
                {
                    const auto* cb = static_cast<const uint8_t*>(objClass);
                    range = *reinterpret_cast<const float*>(cb + kDepotClassRangeOffset);
                    delay = *reinterpret_cast<const float*>(cb + kDepotClassDelayOffset);
                    amount = *reinterpret_cast<const float*>(cb + kDepotClassAmountOffset);
                    std::memcpy(sound, cb + kDepotClassSoundOffset, sizeof(sound));
                    sound[sizeof(sound) - 1] = '\0';
                    readOk = true;
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                readOk = false;
            }

            if (readOk && delay > 0.0f && newTimer > delay)
            {
                const float updated = newTimer - delay;
                __try
                {
                    *reinterpret_cast<float*>(
                        static_cast<uint8_t*>(thisPtr) + kDepotTimerOffset) = updated;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
                RunRepairService(thisPtr, range, amount, sound, multiUnit);
            }

            // Supply tick for combined servicedepot.
            if (isServiceDepot && objClass)
            {
                Policy::SupplyConfig supCfg;
                if (LookupSupplyConfig(objClass, supCfg) && supCfg.delay > 0.0f && supCfg.amount > 0)
                {
                    if (AdvanceSupplyTimer(thisPtr, dt, supCfg.delay))
                    {
                        RunSupplyService(thisPtr, supCfg.range, supCfg.amount, supCfg.sound, multiUnit);
                    }
                }
            }
        }

        void __fastcall SupplyDepotSimulateHook(void* thisPtr, void* /*edx*/, float dt)
        {
            if (!g_OriginalSupplySim)
                return;

            if (!IsMultiUnitActive())
            {
                g_OriginalSupplySim(thisPtr, dt);
                return;
            }

            float newTimer = 0.0f;
            RunStockSimulateWithoutService(g_OriginalSupplySim, thisPtr, dt, newTimer);

            float range = 0.0f;
            float delay = 0.0f;
            int32_t amount = 0;
            char sound[16] = {};
            bool readOk = false;
            __try
            {
                void* objClass = *reinterpret_cast<void**>(
                    static_cast<uint8_t*>(thisPtr) + kObjClassOffset);
                if (objClass)
                {
                    const auto* cb = static_cast<const uint8_t*>(objClass);
                    range = *reinterpret_cast<const float*>(cb + kDepotClassRangeOffset);
                    delay = *reinterpret_cast<const float*>(cb + kDepotClassDelayOffset);
                    amount = *reinterpret_cast<const int32_t*>(cb + kDepotClassAmountOffset);
                    std::memcpy(sound, cb + kDepotClassSoundOffset, sizeof(sound));
                    sound[sizeof(sound) - 1] = '\0';
                    readOk = true;
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                readOk = false;
            }

            if (readOk && delay > 0.0f && newTimer > delay)
            {
                const float updated = newTimer - delay;
                __try
                {
                    *reinterpret_cast<float*>(
                        static_cast<uint8_t*>(thisPtr) + kDepotTimerOffset) = updated;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
                RunSupplyService(thisPtr, range, amount, sound, true);
            }
        }

        void* __fastcall RepairDepotClassBuildClassHook(void* thisPtr,
                                                        void* /*edx*/,
                                                        uint32_t odfNameLo,
                                                        uint32_t odfNameHi)
        {
            const bool buildService = g_ServiceDepotBuildPending;
            g_ServiceDepotBuildPending = false;

            void* objectClass = g_OriginalRepairBuildClass
                ? g_OriginalRepairBuildClass(thisPtr, odfNameLo, odfNameHi)
                : nullptr;
            if (!buildService || !objectClass)
                return objectClass;

            char odfName[9] = {};
            std::memcpy(odfName, &odfNameLo, sizeof(odfNameLo));
            std::memcpy(odfName + sizeof(odfNameLo), &odfNameHi, sizeof(odfNameHi));
            odfName[8] = '\0';

            __try
            {
                *reinterpret_cast<const char**>(
                    static_cast<uint8_t*>(objectClass) + kClassLabelOffset) = kServiceDepotClassLabel;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return objectClass;
            }

            char odfFile[16] = {};
            std::snprintf(odfFile, sizeof(odfFile), "%.8s.odf", odfName);

            Policy::RawSupplyKeys raw{};
            ReadSupplyDepotKeys(odfFile, raw);
            const Policy::SupplyConfig cfg = Policy::ParseSupplyConfig(raw);
            StoreSupplyConfig(objectClass, cfg);

            LogShimA(LogLevel::Info, kComponent,
                "built ODF %.8s as servicedepot class=%p supplyRange=%.1f supplyDelay=%.2f supplyAmount=%d supplySound=%s",
                odfName, objectClass, cfg.range, cfg.delay, cfg.amount, cfg.sound);

            return objectClass;
        }

        int __fastcall TeamFindSlotHook(void* teamPtr, void* /*edx*/, int minSlot, int maxSlot)
        {
            const int stockSlot = g_OriginalTeamFindSlot
                ? g_OriginalTeamFindSlot(teamPtr, minSlot, maxSlot)
                : -1;
            // [Gameplay] ExtendedBuildingCap: an overflow structure carries
            // teamSlot -1, so a full range reads empty to this scan. Ask the
            // live-object fallback first - it answers for barracks (75-79),
            // silo (70-74) and the two depot ranges, and every caller of this
            // function treats the result as a boolean.
            if (stockSlot < 0 && Hooks::OffenseOverflowBuildingPresence(teamPtr, minSlot, maxSlot))
                return minSlot;
            if (stockSlot >= 0 || !teamPtr || !Policy::IsSupplySlotQuery(minSlot, maxSlot))
                return stockSlot;

            __try
            {
                void* const* slots = reinterpret_cast<void* const*>(teamPtr);
                for (int s = Policy::kRepairSlotMin; s <= Policy::kRepairSlotMax; ++s)
                {
                    if (slots[s] && IsServiceDepotObject(slots[s]))
                        return s;
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            return -1;
        }

        void __fastcall ReloadProcessSelectTargetHook(void* procPtr, void* /*edx*/)
        {
            if (!g_OriginalReloadSelect)
                return;

            void* unit = nullptr;
            uint32_t existingTargetHandle = 0;
            void* teamPtr = nullptr;
            __try
            {
                const auto* pb = static_cast<const uint8_t*>(procPtr);
                unit = *reinterpret_cast<void* const*>(pb + kReloadProcUnitOffset);
                if (unit)
                {
                    existingTargetHandle = *reinterpret_cast<const uint32_t*>(
                        static_cast<const uint8_t*>(unit) + kObjOrderTargetHandleOffset);
                    teamPtr = *reinterpret_cast<void* const*>(
                        static_cast<const uint8_t*>(unit) + kObjTeamListOffset);
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                g_OriginalReloadSelect(procPtr);
                return;
            }

            if (!unit || !teamPtr || existingTargetHandle != 0)
            {
                g_OriginalReloadSelect(procPtr);
                return;
            }

            float ux = 0.0f, uy = 0.0f, uz = 0.0f;
            if (!SafeReadPosition(unit, ux, uy, uz))
            {
                g_OriginalReloadSelect(procPtr);
                return;
            }

            // Find closest SupplyDepot (0x41..0x45) and closest ServiceDepot (0x3C..0x40).
            float bestSupplyDistSq = std::numeric_limits<float>::max();
            float bestServiceDistSq = std::numeric_limits<float>::max();
            void* bestServiceObj = nullptr;
            bool hasArmory = false;

            __try
            {
                void* const* slots = reinterpret_cast<void* const*>(teamPtr);
                hasArmory = (slots[kArmoryTeamSlot] != nullptr);
                for (int s = Policy::kSupplySlotMin; s <= Policy::kSupplySlotMax; ++s)
                {
                    if (!slots[s])
                        continue;
                    float sx = 0.0f, sy = 0.0f, sz = 0.0f;
                    if (SafeReadPosition(slots[s], sx, sy, sz))
                    {
                        const float dx = sx - ux, dy = sy - uy, dz = sz - uz;
                        const float d2 = dx * dx + dy * dy + dz * dz;
                        if (d2 < bestSupplyDistSq)
                            bestSupplyDistSq = d2;
                    }
                }
                for (int s = Policy::kRepairSlotMin; s <= Policy::kRepairSlotMax; ++s)
                {
                    if (!slots[s] || !IsServiceDepotObject(slots[s]))
                        continue;
                    float sx = 0.0f, sy = 0.0f, sz = 0.0f;
                    if (SafeReadPosition(slots[s], sx, sy, sz))
                    {
                        const float dx = sx - ux, dy = sy - uy, dz = sz - uz;
                        const float d2 = dx * dx + dy * dy + dz * dz;
                        if (d2 < bestServiceDistSq)
                        {
                            bestServiceDistSq = d2;
                            bestServiceObj = slots[s];
                        }
                    }
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                bestServiceObj = nullptr;
            }

            if (bestServiceObj &&
                bestServiceDistSq < bestSupplyDistSq &&
                (!hasArmory || bestServiceDistSq < kArmoryPreferDistSq))
            {
                // Seed unit->orderTargetHandle (+0xB0) so stock SelectTarget
                // builds the path to this servicedepot directly, then restore 0.
                const uint32_t handle = SafeGetHandle(bestServiceObj);
                if (handle != 0)
                {
                    auto* targetField = reinterpret_cast<uint32_t*>(
                        static_cast<uint8_t*>(unit) + kObjOrderTargetHandleOffset);
                    *targetField = handle;
                    g_OriginalReloadSelect(procPtr);
                    *targetField = 0;
                    return;
                }
            }

            g_OriginalReloadSelect(procPtr);
        }

        void __fastcall ReloadProcessExecuteHook(void* procPtr, void* /*edx*/)
        {
            if (!g_OriginalReloadExecute)
                return;

            if (g_FindByHandle)
            {
                void* subTask = nullptr;
                uint32_t targetHandle = 0;
                void* unit = nullptr;
                __try
                {
                    const auto* pb = static_cast<const uint8_t*>(procPtr);
                    subTask = *reinterpret_cast<void* const*>(pb + kReloadProcSubTaskOffset);
                    targetHandle = *reinterpret_cast<const uint32_t*>(pb + kReloadProcTargetHandleOffset);
                    unit = *reinterpret_cast<void* const*>(pb + kReloadProcUnitOffset);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    subTask = nullptr;
                }

                if (subTask && targetHandle != 0 && unit)
                {
                    void* target = nullptr;
                    __try
                    {
                        target = g_FindByHandle(targetHandle);
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        target = nullptr;
                    }

                    if (target && IsServiceDepotObject(target))
                    {
                        if (!SafeNeedsSupply(unit))
                        {
                            __try
                            {
                                *reinterpret_cast<int32_t*>(
                                    static_cast<uint8_t*>(procPtr) + kReloadProcStateOffset) = kReloadProcStateDone;
                            }
                            __except (EXCEPTION_EXECUTE_HANDLER)
                            {
                            }
                            return;
                        }

                        __try
                        {
                            void** vtbl = *reinterpret_cast<void***>(subTask);
                            if (vtbl && vtbl[7]) // +0x1C = slot 7
                                reinterpret_cast<FnSubTaskExecute>(vtbl[7])(subTask);
                        }
                        __except (EXCEPTION_EXECUTE_HANDLER)
                        {
                        }
                        return;
                    }
                }
            }

            g_OriginalReloadExecute(procPtr);
        }

        void ReadIniConfig()
        {
            bool enabled = false;
            if (TryGetUserConfigBool(kIniSection, kIniKey, enabled))
                g_IniMultiUnitEnabled.store(enabled, std::memory_order_relaxed);
            else
                g_IniMultiUnitEnabled.store(false, std::memory_order_relaxed);
        }
    }

    bool MatchServiceDepotClassLabel(const char* registeredLabel,
                                     const char* odfLabel,
                                     ServiceDepotStricmpFn stricmpFn)
    {
        if (!g_Installed || !registeredLabel || !odfLabel || !stricmpFn)
            return false;
        if (stricmpFn(registeredLabel, kRepairDepotClassLabel) != 0 ||
            stricmpFn(odfLabel, kServiceDepotClassLabel) != 0)
        {
            return false;
        }
        g_ServiceDepotBuildPending = true;
        return true;
    }

    void RefreshDepotMultiUnitServiceState()
    {
        ReadIniConfig();
    }

    void ResetDepotMultiUnitService()
    {
        g_MpOptIn.store(false, std::memory_order_relaxed);
        AcquireSRWLockExclusive(&g_SupplyTimerLock);
        g_SupplyTimers.clear();
        ReleaseSRWLockExclusive(&g_SupplyTimerLock);
        RefreshDepotMultiUnitServiceState();
    }

    bool SetDepotMultiUnitServiceNetworkEnabled(bool enabled)
    {
        g_MpOptIn.store(enabled, std::memory_order_relaxed);
        LogShimA(LogLevel::Info, kComponent,
            "network-game multi-unit depot opt-in %s by mission",
            enabled ? "enabled" : "cleared");
        return g_Installed;
    }

    void InstallServiceDepotSupportIfPossible()
    {
        if (g_Installed || g_InstallAttempted)
            return;
        if (IsKillSwitchSet())
        {
            g_InstallAttempted = true;
            LogShimA(LogLevel::Info, kComponent, "disabled by %s", kKillSwitch);
            return;
        }

        ReadIniConfig();

        const uintptr_t repairSimAddr = HookEngine::ResolveNamedAddress("RepairDepot::Simulate");
        const uintptr_t supplySimAddr = HookEngine::ResolveNamedAddress("SupplyDepot::Simulate");
        const uintptr_t repairBuildAddr = HookEngine::ResolveNamedAddress("RepairDepotClass::BuildClass");
        const uintptr_t teamFindSlotAddr = HookEngine::ResolveNamedAddress("Team::FindSlot");
        const uintptr_t reloadSelectAddr = HookEngine::ResolveNamedAddress("ReloadProcess::SelectTarget");
        const uintptr_t reloadExecuteAddr = HookEngine::ResolveNamedAddress("ReloadProcess::Execute");
        const uintptr_t isEnemyAddr = HookEngine::ResolveNamedAddress("GameObject::IsEnemyTeam");
        const uintptr_t playSoundAddr = HookEngine::ResolveNamedAddress("PlaySound3D");
        const uintptr_t findByHandleAddr = HookEngine::ResolveNamedAddress("GameObject::FindByHandle");
        const uintptr_t objectListAddr = HookEngine::ResolveNamedAddress("GameObject::objectList");
        const uintptr_t openScopeAddr = HookEngine::ResolveNamedAddress("ParameterDB::OpenScope");
        const uintptr_t rawGetAddr = HookEngine::ResolveNamedAddress("WeaponPresentation::RawGet");
        const uintptr_t popScopeAddr = HookEngine::ResolveNamedAddress("WeaponPresentation::PopScope");

        if (!repairSimAddr || !supplySimAddr || !repairBuildAddr ||
            !teamFindSlotAddr || !reloadSelectAddr || !reloadExecuteAddr ||
            !isEnemyAddr || !playSoundAddr || !findByHandleAddr || !objectListAddr)
        {
            return;
        }

        g_InstallAttempted = true;

        g_IsEnemyTeam = reinterpret_cast<FnIsEnemyTeam>(isEnemyAddr);
        g_PlaySound3D = reinterpret_cast<FnPlaySound3D>(playSoundAddr);
        g_FindByHandle = reinterpret_cast<FnFindByHandle>(findByHandleAddr);
        g_ObjectListGlobal = objectListAddr;
        g_OpenScope = reinterpret_cast<FnOpenScope>(openScopeAddr);
        g_RawGet = reinterpret_cast<FnRawGet>(rawGetAddr);
        g_PopScope = reinterpret_cast<FnPopScope>(popScopeAddr);

        g_IsNetGameFlag = HookEngine::EngineAddress("IsNetGameFlag");
        const uintptr_t isRemote = HookEngine::EngineAddress("DistributedObjectIsRemote");
        const uintptr_t remoteCopy = HookEngine::EngineAddress("GameObjectSimulateRemoteCopy");
        g_MpOwnershipBound = (g_IsNetGameFlag != 0 && isRemote != 0 && remoteCopy != 0);

        static const uint8_t kRepairSimPrologue[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x58 };
        static const uint8_t kSupplySimPrologue[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x4C };
        static const uint8_t kBuildClassPrologue[5] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF };
        static const uint8_t kTeamFindSlotPrologue[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08 };
        static const uint8_t kReloadPrologue[5] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF };

        if (!InstallInlineDetour32(g_RepairSimDetour, repairSimAddr,
                reinterpret_cast<void*>(&RepairDepotSimulateHook),
                sizeof(kRepairSimPrologue), kRepairSimPrologue, sizeof(kRepairSimPrologue), BZROpenShim::PublishTrampolineSlot(g_OriginalRepairSim)))
        {
            LogShimA(LogLevel::Warn, kComponent, "failed to detour RepairDepot::Simulate at 0x%08X",
                static_cast<unsigned>(repairSimAddr));
            return;
        }
        g_OriginalRepairSim = reinterpret_cast<FnDepotSimulate>(g_RepairSimDetour.trampoline);

        if (!InstallInlineDetour32(g_SupplySimDetour, supplySimAddr,
                reinterpret_cast<void*>(&SupplyDepotSimulateHook),
                sizeof(kSupplySimPrologue), kSupplySimPrologue, sizeof(kSupplySimPrologue), BZROpenShim::PublishTrampolineSlot(g_OriginalSupplySim)))
        {
            LogShimA(LogLevel::Warn, kComponent, "failed to detour SupplyDepot::Simulate at 0x%08X",
                static_cast<unsigned>(supplySimAddr));
            return;
        }
        g_OriginalSupplySim = reinterpret_cast<FnDepotSimulate>(g_SupplySimDetour.trampoline);

        if (!InstallInlineDetour32(g_RepairBuildClassDetour, repairBuildAddr,
                reinterpret_cast<void*>(&RepairDepotClassBuildClassHook),
                sizeof(kBuildClassPrologue), kBuildClassPrologue, sizeof(kBuildClassPrologue), BZROpenShim::PublishTrampolineSlot(g_OriginalRepairBuildClass)))
        {
            LogShimA(LogLevel::Warn, kComponent, "failed to detour RepairDepotClass::BuildClass at 0x%08X",
                static_cast<unsigned>(repairBuildAddr));
            return;
        }
        g_OriginalRepairBuildClass = reinterpret_cast<FnRepairBuildClass>(g_RepairBuildClassDetour.trampoline);

        if (!InstallInlineDetour32(g_TeamFindSlotDetour, teamFindSlotAddr,
                reinterpret_cast<void*>(&TeamFindSlotHook),
                sizeof(kTeamFindSlotPrologue), kTeamFindSlotPrologue, sizeof(kTeamFindSlotPrologue), BZROpenShim::PublishTrampolineSlot(g_OriginalTeamFindSlot)))
        {
            LogShimA(LogLevel::Warn, kComponent, "failed to detour Team::FindSlot at 0x%08X",
                static_cast<unsigned>(teamFindSlotAddr));
            return;
        }
        g_OriginalTeamFindSlot = reinterpret_cast<FnTeamFindSlot>(g_TeamFindSlotDetour.trampoline);

        if (!InstallInlineDetour32(g_ReloadSelectDetour, reloadSelectAddr,
                reinterpret_cast<void*>(&ReloadProcessSelectTargetHook),
                sizeof(kReloadPrologue), kReloadPrologue, sizeof(kReloadPrologue), BZROpenShim::PublishTrampolineSlot(g_OriginalReloadSelect)))
        {
            LogShimA(LogLevel::Warn, kComponent, "failed to detour ReloadProcess::SelectTarget at 0x%08X",
                static_cast<unsigned>(reloadSelectAddr));
            return;
        }
        g_OriginalReloadSelect = reinterpret_cast<FnReloadProcVoid>(g_ReloadSelectDetour.trampoline);

        if (!InstallInlineDetour32(g_ReloadExecuteDetour, reloadExecuteAddr,
                reinterpret_cast<void*>(&ReloadProcessExecuteHook),
                sizeof(kReloadPrologue), kReloadPrologue, sizeof(kReloadPrologue), BZROpenShim::PublishTrampolineSlot(g_OriginalReloadExecute)))
        {
            LogShimA(LogLevel::Warn, kComponent, "failed to detour ReloadProcess::Execute at 0x%08X",
                static_cast<unsigned>(reloadExecuteAddr));
            return;
        }
        g_OriginalReloadExecute = reinterpret_cast<FnReloadProcVoid>(g_ReloadExecuteDetour.trampoline);

        g_Installed = true;
        LogShimA(LogLevel::Info, kComponent,
            "installed servicedepot classLabel and DepotMultiUnitService=%d (mpOwnership=%s)",
            g_IniMultiUnitEnabled.load(std::memory_order_relaxed) ? 1 : 0,
            g_MpOwnershipBound ? "bound" : "unbound");
    }
}
