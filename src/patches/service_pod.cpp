#include "service_pod.h"

#include "bzr_hooks_internal.h"
#include "bzr_object_layout.h"
#include "hook_engine.h"
#include "os_version_handshake.h"
#include "service_pod_policy.h"
#include "shim_log.h"
#include "tracked_vehicle_physics.h"

#include <Windows.h>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unordered_map>

// classLabel = "servicepod" (combined Repair + Ammo powerup pod).
//
// Aliases HealthPowerupClass ("repairkit", 4CC 'RKIT'), stamps classLabel =
// "servicepod", parses standard [HealthPowerupClass] healthUp +
// [AmmoPowerupClass] ammoUp (with BZ2-style [ServicePowerup] repairAdd /
// ammoAdd fallback), and swaps built servicepod objects onto a 26-slot copy of
// HealthPowerup::vftable whose CanGivePower (slot 24) and GivePower (slot 25)
// accept any unit needing health OR ammo, apply both up to cap, play
// soundPickup, and consume the pod.

namespace BZROpenShim
{
    namespace
    {
        namespace Policy = ServicePodPolicy;

        constexpr char kComponent[] = "SERVICEPOD";
        constexpr char kServicePodClassLabel[] = "servicepod";
        constexpr char kRepairKitClassLabel[] = "repairkit";
        constexpr char kMruClassLabel[] = "mru";
        constexpr char kKillSwitch[] = "OPENSHIM_DISABLE_SERVICE_POD";

        // GameObjectClass / PowerUpClass / HealthPowerupClass layout (GOG 2.2.301).
        constexpr size_t kClassLabelOffset = 0x18;
        constexpr size_t kPowerupSoundPickupOffset = 0x150;
        constexpr size_t kPowerupSoundRejectOffset = 0x160;
        constexpr size_t kHealthPowerupAmountOffset = 0x170;

        // GameObject layout (GOG 2.2.301).
        constexpr size_t kObjInterfaceOffset = 0x18;
        constexpr size_t kObjObj76Offset = ObjectLayout::kGameObjectObj76;
        constexpr size_t kObjClassOffset = 0xF8;
        constexpr size_t kObjWeaponMaskOffset = 0x1A0;
        constexpr size_t kObjCurHealthOffset = 0x204;
        constexpr size_t kObjMaxHealthOffset = 0x208;
        constexpr size_t kObjCurAmmoObfOffset = 0x210;
        constexpr size_t kObjMaxAmmoObfOffset = ObjectLayout::kGameObjectMaxAmmoObfuscated;

        constexpr uint32_t kObj76ConsumedFlag = 0x200u;

        // HealthPowerup::vftable (0x0087AAE0) has 26 slots:
        // slot 24 (+0x60) CanGivePower, slot 25 (+0x64) GivePower.
        constexpr size_t kHealthPowerupVtableSlots = 26;
        constexpr size_t kCanGivePowerSlot = 24;
        constexpr size_t kGivePowerSlot = 25;
        constexpr size_t kThunkStride = 8;

        using FnBuildClass = void* (__thiscall*)(void*, uint32_t, uint32_t);
        using FnHealthPowerupCtor = void* (__thiscall*)(void*, void*, void*);
        using FnSetObjFlags = void (__cdecl*)(void*, uint32_t);
        using FnPlaySound3D = uint32_t (__cdecl*)(const char*, const void*, uint32_t);
        using FnIfaceAddHealth = void (__thiscall*)(void*, float);
        using FnIfaceGetPos = const void* (__thiscall*)(void*);
        using FnObjAddAmmo = void (__thiscall*)(void*, int32_t);
        using FnOpenScope = void (__thiscall*)(void*, const char*);
        using FnRawGet = const char* (__thiscall*)(void*, uint32_t, uint32_t);
        using FnPopScope = void (__thiscall*)(void*);

        InlineDetour32 g_BuildClassDetour;
        InlineDetour32 g_CtorDetour;

        FnBuildClass g_OriginalBuildClass = nullptr;
        FnHealthPowerupCtor g_OriginalCtor = nullptr;
        FnSetObjFlags g_SetObjFlags = nullptr;
        FnPlaySound3D g_PlaySound3D = nullptr;
        FnOpenScope g_OpenScope = nullptr;
        FnRawGet g_RawGet = nullptr;
        FnPopScope g_PopScope = nullptr;

        uintptr_t g_HealthPowerupVtable = 0;
        uint8_t* g_Thunks = nullptr;
        void* g_ServicePodVtable[kHealthPowerupVtableSlots + 1] = {};
        // Stock HealthPowerup CanGivePower/GivePower (__thiscall, ret 4). In a
        // multiplayer session without the OpenShim MP gate lift, a servicepod
        // behaves exactly like a stock repairkit.
        using FnPowerSlot = bool(__thiscall*)(void*, void*);
        FnPowerSlot g_StockCanGivePower = nullptr;
        FnPowerSlot g_StockGivePower = nullptr;

        bool ServicePodActiveInSession()
        {
            return Hooks::IsSinglePlayerSession() || OsVersionHandshake::MpGateLiftActive();
        }

        bool g_Installed = false;
        bool g_InstallAttempted = false;

        thread_local bool g_ServicePodBuildPending = false;

        SRWLOCK g_ConfigLock = SRWLOCK_INIT;
        std::unordered_map<uintptr_t, int32_t> g_AmmoUpByClass;

        bool IsKillSwitchSet()
        {
            char buf[8] = {};
            const DWORD n = GetEnvironmentVariableA(kKillSwitch, buf, static_cast<DWORD>(sizeof(buf)));
            return n > 0 && buf[0] != '0';
        }

        bool IsExecutableAddress(uintptr_t addr)
        {
            if (addr < 0x10000u)
                return false;
            MEMORY_BASIC_INFORMATION mbi{};
            if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) != sizeof(mbi))
                return false;
            if (mbi.State != MEM_COMMIT)
                return false;
            const DWORD prot = mbi.Protect & 0xFFu;
            return prot == PAGE_EXECUTE || prot == PAGE_EXECUTE_READ ||
                   prot == PAGE_EXECUTE_READWRITE || prot == PAGE_EXECUTE_WRITECOPY;
        }

        bool IsMainImageCode(uintptr_t addr)
        {
            const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            if (!base || addr < base)
                return false;
            __try
            {
                const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
                if (dos->e_magic != IMAGE_DOS_SIGNATURE)
                    return false;
                const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
                if (nt->Signature != IMAGE_NT_SIGNATURE)
                    return false;
                const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
                for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i)
                {
                    if ((sec[i].Characteristics & IMAGE_SCN_CNT_CODE) == 0)
                        continue;
                    const uintptr_t start = base + sec[i].VirtualAddress;
                    const uintptr_t end = start + sec[i].Misc.VirtualSize;
                    if (addr >= start && addr < end)
                        return true;
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            return false;
        }

        bool IsServicePodClass(const void* objectClass)
        {
            if (!objectClass)
                return false;
            __try
            {
                const char* label = *reinterpret_cast<const char* const*>(
                    static_cast<const uint8_t*>(objectClass) + kClassLabelOffset);
                return label == kServicePodClassLabel;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool IsMruTarget(const void* target)
        {
            if (!target)
                return false;
            __try
            {
                const void* cls = *reinterpret_cast<void* const*>(
                    static_cast<const uint8_t*>(target) + kObjClassOffset);
                if (!cls)
                    return false;
                const char* label = *reinterpret_cast<const char* const*>(
                    static_cast<const uint8_t*>(cls) + kClassLabelOffset);
                return label && _stricmp(label, kMruClassLabel) == 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        int32_t LookupAmmoUp(const void* objectClass)
        {
            int32_t ammoUp = Policy::kDefaultAmmoUp;
            AcquireSRWLockShared(&g_ConfigLock);
            const auto it = g_AmmoUpByClass.find(reinterpret_cast<uintptr_t>(objectClass));
            if (it != g_AmmoUpByClass.end())
                ammoUp = it->second;
            ReleaseSRWLockShared(&g_ConfigLock);
            return ammoUp;
        }

        void StoreAmmoUp(const void* objectClass, int32_t ammoUp)
        {
            AcquireSRWLockExclusive(&g_ConfigLock);
            try
            {
                g_AmmoUpByClass[reinterpret_cast<uintptr_t>(objectClass)] = ammoUp;
            }
            catch (...)
            {
            }
            ReleaseSRWLockExclusive(&g_ConfigLock);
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

        bool ReadPodKeys(const char* odfFile, Policy::RawPodKeys& out)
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
                constexpr uint32_t kAmmoSection = TrackedPhysics::OdfHash("AmmoPowerupClass");
                constexpr uint32_t kKeyAmmoUp = TrackedPhysics::OdfHash("ammoUp");
                constexpr uint32_t kSvcSection = TrackedPhysics::OdfHash("ServicePowerup");
                constexpr uint32_t kKeyAmmoAdd = TrackedPhysics::OdfHash("ammoAdd");
                constexpr uint32_t kKeyRepairAdd = TrackedPhysics::OdfHash("repairAdd");

                CopyRaw(g_RawGet(&scope, kAmmoSection, kKeyAmmoUp), out.ammoUp);
                CopyRaw(g_RawGet(&scope, kSvcSection, kKeyAmmoAdd), out.ammoAdd);
                CopyRaw(g_RawGet(&scope, kSvcSection, kKeyRepairAdd), out.repairAdd);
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

        bool EvaluateTargetNeeds(const void* pod,
                                 const void* target,
                                 bool& outNeedsHealth,
                                 bool& outNeedsAmmo,
                                 float& outHealthUp,
                                 int32_t& outAmmoUp)
        {
            outNeedsHealth = false;
            outNeedsAmmo = false;
            outHealthUp = 0.0f;
            outAmmoUp = 0;
            if (!pod || !target)
                return false;

            void* podClass = nullptr;
            __try
            {
                podClass = *reinterpret_cast<void* const*>(
                    static_cast<const uint8_t*>(pod) + kObjClassOffset);
                if (!podClass)
                    return false;
                outHealthUp = *reinterpret_cast<const float*>(
                    static_cast<const uint8_t*>(podClass) + kHealthPowerupAmountOffset);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }

            outAmmoUp = LookupAmmoUp(podClass);
            const bool isMru = IsMruTarget(target);

            __try
            {
                const auto* tb = static_cast<const uint8_t*>(target);
                const float curHealth = *reinterpret_cast<const float*>(tb + kObjCurHealthOffset);
                const float maxHealth = *reinterpret_cast<const float*>(tb + kObjMaxHealthOffset);
                outNeedsHealth = Policy::NeedsHealth(curHealth, maxHealth, outHealthUp);

                const int32_t curAmmo = static_cast<int32_t>(
                    *reinterpret_cast<const uint32_t*>(tb + kObjCurAmmoObfOffset) ^
                    ObjectLayout::kGameObjectAmmoObfuscationKey);
                const int32_t maxAmmo = static_cast<int32_t>(
                    *reinterpret_cast<const uint32_t*>(tb + kObjMaxAmmoObfOffset) ^
                    ObjectLayout::kGameObjectAmmoObfuscationKey);
                const uint32_t weaponMask = *reinterpret_cast<const uint32_t*>(tb + kObjWeaponMaskOffset);
                outNeedsAmmo = Policy::NeedsAmmo(curAmmo, maxAmmo, weaponMask, outAmmoUp);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }

            return Policy::CanGiveService(isMru, outNeedsHealth, outNeedsAmmo);
        }

        bool __fastcall ServicePodCanGivePowerHook(void* thisPtr, void* /*edx*/, void* target)
        {
            if (!ServicePodActiveInSession())
                return g_StockCanGivePower(thisPtr, target);
            bool needsHealth = false;
            bool needsAmmo = false;
            float healthUp = 0.0f;
            int32_t ammoUp = 0;
            return EvaluateTargetNeeds(thisPtr, target, needsHealth, needsAmmo, healthUp, ammoUp);
        }

        bool __fastcall ServicePodGivePowerHook(void* thisPtr, void* /*edx*/, void* target)
        {
            if (!ServicePodActiveInSession())
                return g_StockGivePower(thisPtr, target);
            bool needsHealth = false;
            bool needsAmmo = false;
            float healthUp = 0.0f;
            int32_t ammoUp = 0;
            const bool canGive = EvaluateTargetNeeds(
                thisPtr, target, needsHealth, needsAmmo, healthUp, ammoUp);

            __try
            {
                const auto* pb = static_cast<const uint8_t*>(thisPtr);
                void* obj76 = *reinterpret_cast<void* const*>(pb + kObjObj76Offset);
                const auto* podClass = *reinterpret_cast<const uint8_t* const*>(pb + kObjClassOffset);
                if (!podClass)
                    return false;

                if (!canGive)
                {
                    if (g_PlaySound3D)
                    {
                        const char* rejectSound = reinterpret_cast<const char*>(
                            podClass + kPowerupSoundRejectOffset);
                        if (rejectSound[0] != '\0')
                            g_PlaySound3D(rejectSound, obj76, 0);
                    }
                    return false;
                }

                if (needsHealth)
                {
                    void* iface = static_cast<uint8_t*>(target) + kObjInterfaceOffset;
                    void** vtbl = *reinterpret_cast<void***>(iface);
                    if (vtbl && vtbl[10]) // +0x28 = AddHealth
                        reinterpret_cast<FnIfaceAddHealth>(vtbl[10])(iface, healthUp);
                }

                if (needsAmmo)
                {
                    void** vtbl = *reinterpret_cast<void***>(target);
                    if (vtbl && vtbl[6]) // +0x18 = AddAmmo
                        reinterpret_cast<FnObjAddAmmo>(vtbl[6])(target, ammoUp);
                }

                if (g_SetObjFlags && obj76)
                    g_SetObjFlags(obj76, kObj76ConsumedFlag);

                if (g_PlaySound3D)
                {
                    const char* pickupSound = reinterpret_cast<const char*>(
                        podClass + kPowerupSoundPickupOffset);
                    if (pickupSound[0] != '\0')
                    {
                        void* iface = static_cast<uint8_t*>(target) + kObjInterfaceOffset;
                        void** vtbl = *reinterpret_cast<void***>(iface);
                        const void* pos = (vtbl && vtbl[12])
                            ? reinterpret_cast<FnIfaceGetPos>(vtbl[12])(iface)
                            : nullptr;
                        if (pos)
                            g_PlaySound3D(pickupSound, pos, 0);
                    }
                }

                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void* __fastcall HealthPowerupClassBuildClassHook(void* thisPtr,
                                                          void* /*edx*/,
                                                          uint32_t odfNameLo,
                                                          uint32_t odfNameHi)
        {
            const bool buildServicePod = g_ServicePodBuildPending;
            g_ServicePodBuildPending = false;

            void* objectClass = g_OriginalBuildClass
                ? g_OriginalBuildClass(thisPtr, odfNameLo, odfNameHi)
                : nullptr;
            if (!buildServicePod || !objectClass)
                return objectClass;

            char odfName[9] = {};
            std::memcpy(odfName, &odfNameLo, sizeof(odfNameLo));
            std::memcpy(odfName + sizeof(odfNameLo), &odfNameHi, sizeof(odfNameHi));
            odfName[8] = '\0';

            char odfFile[16] = {};
            std::snprintf(odfFile, sizeof(odfFile), "%.8s.odf", odfName);

            Policy::RawPodKeys raw{};
            ReadPodKeys(odfFile, raw);
            const Policy::PodConfig cfg = Policy::ParsePodConfig(raw);

            float healthUp = 0.0f;
            __try
            {
                auto* bytes = static_cast<uint8_t*>(objectClass);
                *reinterpret_cast<const char**>(bytes + kClassLabelOffset) = kServicePodClassLabel;
                if (cfg.hasRepairOverride)
                    *reinterpret_cast<float*>(bytes + kHealthPowerupAmountOffset) = cfg.repairOverride;
                healthUp = *reinterpret_cast<const float*>(bytes + kHealthPowerupAmountOffset);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return objectClass;
            }

            StoreAmmoUp(objectClass, cfg.ammoUp);
            LogShimA(LogLevel::Info, kComponent,
                "built ODF %.8s as servicepod class=%p healthUp=%.1f ammoUp=%d",
                odfName, objectClass, healthUp, cfg.ammoUp);
            return objectClass;
        }

        void* __fastcall HealthPowerupCtorHook(void* thisPtr,
                                               void* /*edx*/,
                                               void* proto,
                                               void* objectClass)
        {
            void* result = g_OriginalCtor
                ? g_OriginalCtor(thisPtr, proto, objectClass)
                : nullptr;
            if (!result || !IsServicePodClass(objectClass))
                return result;

            __try
            {
                auto* vptr = reinterpret_cast<uintptr_t*>(result);
                if (*vptr == g_HealthPowerupVtable)
                    *vptr = reinterpret_cast<uintptr_t>(&g_ServicePodVtable[1]);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            return result;
        }

        bool BuildServicePodVtable(uintptr_t stockVtable, uintptr_t stockCanGivePower)
        {
            void* stock[kHealthPowerupVtableSlots + 2] = {};
            if (!HookEngine::ReadMemory(static_cast<uint32_t>(stockVtable - sizeof(void*)), stock, sizeof(stock)))
                return false;
            for (size_t i = 0; i < kHealthPowerupVtableSlots; ++i)
            {
                if (!IsExecutableAddress(reinterpret_cast<uintptr_t>(stock[1 + i])))
                    return false;
            }
            if (IsMainImageCode(reinterpret_cast<uintptr_t>(stock[1 + kHealthPowerupVtableSlots])))
                return false;
            if (reinterpret_cast<uintptr_t>(stock[1 + kCanGivePowerSlot]) != stockCanGivePower)
                return false;

            if (!g_Thunks)
            {
                g_Thunks = static_cast<uint8_t*>(VirtualAlloc(nullptr, kHealthPowerupVtableSlots * kThunkStride,
                                                              MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
                if (!g_Thunks)
                    return false;
                for (size_t i = 0; i < kHealthPowerupVtableSlots; ++i)
                {
                    uint8_t* thunk = g_Thunks + i * kThunkStride;
                    const uint32_t slotAddress = static_cast<uint32_t>(stockVtable + i * sizeof(void*));
                    thunk[0] = 0xFF;
                    thunk[1] = 0x25;
                    std::memcpy(thunk + 2, &slotAddress, sizeof(slotAddress));
                    thunk[6] = 0xCC;
                    thunk[7] = 0xCC;
                }
                DWORD oldProtect = 0;
                if (!VirtualProtect(g_Thunks, kHealthPowerupVtableSlots * kThunkStride, PAGE_EXECUTE_READ, &oldProtect))
                {
                    VirtualFree(g_Thunks, 0, MEM_RELEASE);
                    g_Thunks = nullptr;
                    return false;
                }
                FlushInstructionCache(GetCurrentProcess(), g_Thunks, kHealthPowerupVtableSlots * kThunkStride);
            }

            g_StockCanGivePower = reinterpret_cast<FnPowerSlot>(stock[1 + kCanGivePowerSlot]);
            g_StockGivePower = reinterpret_cast<FnPowerSlot>(stock[1 + kGivePowerSlot]);
            g_ServicePodVtable[0] = stock[0];
            for (size_t i = 0; i < kHealthPowerupVtableSlots; ++i)
                g_ServicePodVtable[1 + i] = g_Thunks + i * kThunkStride;
            g_ServicePodVtable[1 + kCanGivePowerSlot] = reinterpret_cast<void*>(&ServicePodCanGivePowerHook);
            g_ServicePodVtable[1 + kGivePowerSlot] = reinterpret_cast<void*>(&ServicePodGivePowerHook);
            return true;
        }
    }

    bool MatchServicePodClassLabel(const char* registeredLabel,
                                   const char* odfLabel,
                                   ServicePodStricmpFn stricmpFn)
    {
        if (!g_Installed || !registeredLabel || !odfLabel || !stricmpFn)
            return false;
        if (stricmpFn(registeredLabel, kRepairKitClassLabel) != 0 ||
            stricmpFn(odfLabel, kServicePodClassLabel) != 0)
        {
            return false;
        }
        g_ServicePodBuildPending = true;
        return true;
    }

    void InstallServicePodSupportIfPossible()
    {
        if (g_Installed || g_InstallAttempted)
            return;
        if (IsKillSwitchSet())
        {
            g_InstallAttempted = true;
            LogShimA(LogLevel::Info, kComponent, "disabled by %s", kKillSwitch);
            return;
        }

        const uintptr_t buildClassAddr = HookEngine::ResolveNamedAddress("HealthPowerupClass::BuildClass");
        const uintptr_t ctorAddr = HookEngine::ResolveNamedAddress("HealthPowerup::ctor");
        const uintptr_t vtableAddr = HookEngine::ResolveNamedAddress("HealthPowerup::vftable");
        const uintptr_t canGiveAddr = HookEngine::ResolveNamedAddress("HealthPowerup::CanGivePower");
        const uintptr_t setFlagsAddr = HookEngine::ResolveNamedAddress("Obj76::SetFlags");
        const uintptr_t playSoundAddr = HookEngine::ResolveNamedAddress("PlaySound3D");
        const uintptr_t openScopeAddr = HookEngine::ResolveNamedAddress("ParameterDB::OpenScope");
        const uintptr_t rawGetAddr = HookEngine::ResolveNamedAddress("WeaponPresentation::RawGet");
        const uintptr_t popScopeAddr = HookEngine::ResolveNamedAddress("WeaponPresentation::PopScope");

        if (!buildClassAddr || !ctorAddr || !vtableAddr || !canGiveAddr || !setFlagsAddr || !playSoundAddr)
            return;

        g_InstallAttempted = true;

        g_SetObjFlags = reinterpret_cast<FnSetObjFlags>(setFlagsAddr);
        g_PlaySound3D = reinterpret_cast<FnPlaySound3D>(playSoundAddr);
        g_OpenScope = reinterpret_cast<FnOpenScope>(openScopeAddr);
        g_RawGet = reinterpret_cast<FnRawGet>(rawGetAddr);
        g_PopScope = reinterpret_cast<FnPopScope>(popScopeAddr);

        if (!BuildServicePodVtable(vtableAddr, canGiveAddr))
        {
            LogShimA(LogLevel::Warn, kComponent,
                "HealthPowerup::vftable (0x%08X) did not match expected 26-slot table",
                static_cast<unsigned>(vtableAddr));
            return;
        }
        g_HealthPowerupVtable = vtableAddr;

        static const uint8_t kBuildClassPrologue[5] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF };
        static const uint8_t kCtorPrologue[7] = { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC };

        if (!InstallInlineDetour32(g_BuildClassDetour, buildClassAddr,
                reinterpret_cast<void*>(&HealthPowerupClassBuildClassHook),
                sizeof(kBuildClassPrologue), kBuildClassPrologue, sizeof(kBuildClassPrologue),
                reinterpret_cast<void* volatile*>(&g_OriginalBuildClass)))
        {
            LogShimA(LogLevel::Warn, kComponent, "failed to detour HealthPowerupClass::BuildClass at 0x%08X",
                static_cast<unsigned>(buildClassAddr));
            return;
        }
        g_OriginalBuildClass = reinterpret_cast<FnBuildClass>(g_BuildClassDetour.trampoline);

        if (!InstallInlineDetour32(g_CtorDetour, ctorAddr,
                reinterpret_cast<void*>(&HealthPowerupCtorHook),
                sizeof(kCtorPrologue), kCtorPrologue, sizeof(kCtorPrologue),
                reinterpret_cast<void* volatile*>(&g_OriginalCtor)))
        {
            LogShimA(LogLevel::Warn, kComponent, "failed to detour HealthPowerup::ctor at 0x%08X",
                static_cast<unsigned>(ctorAddr));
            return;
        }
        g_OriginalCtor = reinterpret_cast<FnHealthPowerupCtor>(g_CtorDetour.trampoline);

        g_Installed = true;
        LogShimA(LogLevel::Info, kComponent,
            "installed servicepod classLabel (HealthPowerup alias, vtable=0x%08X)",
            static_cast<unsigned>(vtableAddr));
    }
}
