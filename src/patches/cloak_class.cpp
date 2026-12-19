#include "cloak_class.h"

#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "cloak_class_policy.h"
#include "dx11_enhanced_refraction_policy.h"
#include "hook_engine.h"
#include "os_version_handshake.h"
#include "shim_log.h"

#include <Windows.h>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

// [WeaponClass] classLabel = "cloak" (Docs/CLOAK_CLASS.md, #1590): BzE's
// special item that is a Phantom VIR and a RED Field in one.
//
// A cloak ODF is built by the stock ImageRefractClass (4CC 'IREF' kept, label
// stamped "cloak"), so every [SpecialItemClass] setting, the toggle, the
// per-second ammoCost drain and the switch-off at empty ammo are the stock
// special item's own. Two call sites inside WeaponClass::Find (0x00611E30) are
// redirected and nothing else in the engine is written:
//
//   0x0061200E  the class-label compare: "cloak" also matches the registered
//               "imagerefract" class;
//   0x00612028  the matched class's Build(lo, hi) call: the class built for a
//               cloak ODF is moved onto an OpenShim copy of the
//               ImageRefractClass vtable.
//
// That copy's BuildWeapon slot moves each weapon onto an OpenShim copy of the
// ImageRefract vtable, whose Activate adds the RED Field bits after the stock
// Phantom VIR ones, whose Deactivate clears them, and whose destructor clears
// them when the weapon is removed while on. Every other slot is a jmp through
// the stock vtable entry, so the stock tables are never written and stock
// Phantom VIR and RED Field items are untouched.
//
// The effect is balance-changing: a network game needs the mission's opt-in
// (SDK OpenShimSetCloakClassNetworkEnabled) or the lifted gates. Without
// either the item mounts and toggles but sets no state and drains no ammo.

namespace BZROpenShim
{
    namespace
    {
        namespace Policy = CloakClassPolicy;

        static_assert(Policy::kImageRefractActiveBits == RefractionPolicy::kImageRefractActiveBits,
                      "the cloak and the refraction effect must agree on the Phantom VIR bits");
        static_assert(Policy::kRadarDamperActiveBits == RefractionPolicy::kRadarDamperActiveBits,
                      "the cloak and the refraction effect must agree on the RED Field bits");

        constexpr char kComponent[] = "CLOAK";
        constexpr char kKillSwitch[] = "OPENSHIM_DISABLE_CLOAK_CLASS";
        constexpr size_t kThunkStride = 8;
        // The two sites are 0x1A bytes apart in the one function.
        constexpr uintptr_t kDispatchAfterCompare = 0x1A;

        using FnStricmp = int (__cdecl*)(const char*, const char*);
        using FnBuildClass = void* (__thiscall*)(void* prototype, uint32_t odfNameLo, uint32_t odfNameHi);
        using FnBuildWeapon = void* (__thiscall*)(void* weaponClass, void* owner);
        using FnWeaponVoid = void (__thiscall*)(void* weapon);
        using FnWeaponDestructor = void* (__thiscall*)(void* weapon, uint32_t flags);

        bool g_Installed = false;
        bool g_GaveUp = false;
        bool g_KillSwitchLogged = false;
        bool g_UnresolvedLogged = false;
        bool g_MismatchLogged = false;
        FnStricmp g_Stricmp = nullptr;
        uintptr_t g_StockClassVtable = 0;
        uintptr_t g_StockWeaponVtable = 0;
        uint8_t* g_Thunks = nullptr;
        // [0] is the RTTI locator, [1 + i] slot i.
        void* g_ClassVtable[Policy::kClassVtableSlots + 1] = {};
        void* g_WeaponVtable[Policy::kWeaponVtableSlots + 1] = {};

        // Set by the label compare when it lets a cloak ODF match, read and
        // cleared by the Build call that follows it in the same function.
        thread_local bool t_CloakBuildPending = false;

        std::atomic<bool> g_MissionAllowsNetwork{ false };
        volatile long g_ClassLogBudget = 16;
        volatile long g_ActivateLogBudget = 8;
        volatile long g_GateLogBudget = 4;
        volatile long g_FailureLogBudget = 8;

        bool BudgetLeft(volatile long& budget)
        {
            return InterlockedDecrement(&budget) >= 0;
        }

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

        // True when address lies in an executable section of the game exe.
        // Section flags, not page protection: the word after a vtable's last
        // slot is data, and ASLR can map a system DLL's code at its value.
        bool IsMainImageCode(uintptr_t address)
        {
            const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
            if (!base || address < reinterpret_cast<uintptr_t>(base))
                return false;
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(
                base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
            const uintptr_t rva = address - reinterpret_cast<uintptr_t>(base);
            const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
            for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section)
            {
                if ((section->Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0)
                    continue;
                if (rva >= section->VirtualAddress && rva < section->VirtualAddress + section->Misc.VirtualSize)
                    return true;
            }
            return false;
        }

        void FormatOdfName(uint32_t lo, uint32_t hi, char (&out)[9])
        {
            std::memset(out, 0, sizeof(out));
            std::memcpy(out, &lo, sizeof(lo));
            std::memcpy(out + sizeof(lo), &hi, sizeof(hi));
        }

        template <typename Fn>
        Fn StockSlot(uintptr_t stockVtable, size_t slot)
        {
            // Read live, so an in-place rewrite of the stock slot still applies.
            return reinterpret_cast<Fn>(reinterpret_cast<void* const*>(stockVtable)[slot]);
        }

        bool CloakMayRun()
        {
            return Policy::ShouldCloakRun(Hooks::IsSinglePlayerSession(),
                                          g_MissionAllowsNetwork.load(std::memory_order_acquire),
                                          OsVersionHandshake::MpGateLiftActive());
        }

        bool ReadOwnerFlags(void* weapon, uint32_t& flags)
        {
            __try
            {
                const uint8_t* const owner =
                    *reinterpret_cast<uint8_t* const*>(static_cast<uint8_t*>(weapon) + Policy::kWeaponOwnerOffset);
                if (!owner)
                    return false;
                flags = *reinterpret_cast<const uint32_t*>(owner + Policy::kOwnerFlagsOffset);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool WriteOwnerFlags(void* weapon, uint32_t flags)
        {
            __try
            {
                uint8_t* const owner =
                    *reinterpret_cast<uint8_t* const*>(static_cast<uint8_t*>(weapon) + Policy::kWeaponOwnerOffset);
                if (!owner)
                    return false;
                *reinterpret_cast<uint32_t*>(owner + Policy::kOwnerFlagsOffset) = flags;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // ---- weapon vtable copy ---------------------------------------------

        void __fastcall CloakActivateHook(void* weapon, void* /*edx*/)
        {
            if (!CloakMayRun())
            {
                if (BudgetLeft(g_GateLogBudget))
                {
                    LogShimA(LogLevel::Info, kComponent,
                             "cloak left off: a network game needs the mission opt-in or the lifted gates");
                }
                return;
            }
            StockSlot<FnWeaponVoid>(g_StockWeaponVtable, Policy::kWeaponActivateSlot)(weapon);
            uint32_t flags = 0;
            if (!ReadOwnerFlags(weapon, flags) || !WriteOwnerFlags(weapon, Policy::AfterActivate(flags)))
            {
                if (BudgetLeft(g_FailureLogBudget))
                    LogShimA(LogLevel::Warn, kComponent, "activate: owner flags not writable, weapon=%p", weapon);
                return;
            }
            if (BudgetLeft(g_ActivateLogBudget))
            {
                LogShimA(LogLevel::Info, kComponent, "cloak on weapon=%p owner flags 0x%08X -> 0x%08X", weapon, flags,
                         Policy::AfterActivate(flags));
            }
        }

        void __fastcall CloakDeactivateHook(void* weapon, void* /*edx*/)
        {
            StockSlot<FnWeaponVoid>(g_StockWeaponVtable, Policy::kWeaponDeactivateSlot)(weapon);
            uint32_t flags = 0;
            if (!ReadOwnerFlags(weapon, flags) || !WriteOwnerFlags(weapon, Policy::AfterDeactivate(flags)))
            {
                if (BudgetLeft(g_FailureLogBudget))
                    LogShimA(LogLevel::Warn, kComponent, "deactivate: owner flags not writable, weapon=%p", weapon);
                return;
            }
            if (BudgetLeft(g_ActivateLogBudget))
            {
                LogShimA(LogLevel::Info, kComponent, "cloak off weapon=%p owner flags 0x%08X -> 0x%08X", weapon, flags,
                         Policy::AfterDeactivate(flags));
            }
        }

        void* __fastcall CloakDestructorHook(void* weapon, void* /*edx*/, uint32_t deleteFlags)
        {
            // The stock destructor (0x004F2C70) restores the stock vtable and
            // then calls the stock IsActive and Deactivate directly, which
            // clear the Phantom VIR half only. Clear the RED Field half first,
            // while the owner is as valid as the stock code needs it to be.
            uint32_t flags = 0;
            if (ReadOwnerFlags(weapon, flags) && Policy::IsActive(flags))
                WriteOwnerFlags(weapon, Policy::AfterDeactivate(flags));
            return StockSlot<FnWeaponDestructor>(g_StockWeaponVtable, Policy::kWeaponDestructorSlot)(weapon,
                                                                                                     deleteFlags);
        }

        bool SwapToCloakWeaponVtable(void* weapon)
        {
            __try
            {
                auto* const vptr = static_cast<uintptr_t*>(weapon);
                if (*vptr != g_StockWeaponVtable)
                    return false;
                *vptr = reinterpret_cast<uintptr_t>(&g_WeaponVtable[1]);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // ---- class vtable copy ----------------------------------------------

        void* __fastcall CloakBuildWeaponHook(void* weaponClass, void* /*edx*/, void* owner)
        {
            void* const weapon =
                StockSlot<FnBuildWeapon>(g_StockClassVtable, Policy::kClassBuildWeaponSlot)(weaponClass, owner);
            if (weapon && !SwapToCloakWeaponVtable(weapon) && BudgetLeft(g_FailureLogBudget))
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "weapon %p of a cloak class is not a stock ImageRefract; it stays a Phantom VIR", weapon);
            }
            return weapon;
        }

        bool StampCloakClass(void* weaponClass)
        {
            __try
            {
                auto* const vptr = static_cast<uintptr_t*>(weaponClass);
                if (*vptr != g_StockClassVtable)
                    return false;
                *reinterpret_cast<const char**>(static_cast<uint8_t*>(weaponClass) +
                                                Policy::kWeaponClassLabelOffset) = Policy::kCloakLabel;
                *vptr = reinterpret_cast<uintptr_t>(&g_ClassVtable[1]);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // ---- the two WeaponClass::Find call sites ---------------------------

        int __cdecl CloakLabelCompareHook(const char* registeredLabel, const char* odfLabel)
        {
            t_CloakBuildPending = false;
            const int stockResult = g_Stricmp(registeredLabel, odfLabel);
            if (stockResult == 0 || !Policy::IsCloakAlias(registeredLabel, odfLabel))
                return stockResult;
            t_CloakBuildPending = true;
            return 0;
        }

        // Stands in for `mov eax,[edx+4]; call eax` at 0x0061202B: ecx is the
        // matched class prototype, edx its vtable, and the two stack arguments
        // are the packed ODF name. Same stack effect as the stock slot (ret 8).
        void* __fastcall CloakBuildDispatchHook(void* prototype, void** prototypeVtable, uint32_t odfNameLo,
                                                uint32_t odfNameHi)
        {
            const bool pending = t_CloakBuildPending;
            t_CloakBuildPending = false;
            void* const weaponClass =
                reinterpret_cast<FnBuildClass>(prototypeVtable[1])(prototype, odfNameLo, odfNameHi);
            if (!pending || !weaponClass)
                return weaponClass;

            const bool stamped = StampCloakClass(weaponClass);
            if (BudgetLeft(g_ClassLogBudget))
            {
                char name[9];
                FormatOdfName(odfNameLo, odfNameHi, name);
                if (stamped)
                {
                    LogShimA(LogLevel::Info, kComponent, "weapon ODF \"%s\" built as classLabel=cloak, class=%p", name,
                             weaponClass);
                }
                else
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "weapon ODF \"%s\" matched cloak but class=%p is not a stock ImageRefractClass; it stays "
                             "a Phantom VIR",
                             name, weaponClass);
                }
            }
            return weaponClass;
        }

        // ---- install --------------------------------------------------------

        void GiveUp(const char* what)
        {
            g_GaveUp = true;
            LogShimA(LogLevel::Warn, kComponent, "classLabel=cloak not installed: %s", what);
        }

        // Reads the stock vtable and checks its shape: `slots` entries of game
        // code, then a word that is not game code.
        bool ReadStockVtable(uintptr_t stockVtable, size_t slots, void** out)
        {
            if (!HookEngine::ReadMemory(static_cast<uint32_t>(stockVtable - sizeof(void*)), out,
                                        (slots + 2) * sizeof(void*)))
                return false;
            for (size_t i = 0; i < slots; ++i)
            {
                if (!IsExecutableAddress(reinterpret_cast<uintptr_t>(out[1 + i])))
                    return false;
            }
            return !IsMainImageCode(reinterpret_cast<uintptr_t>(out[1 + slots]));
        }

        bool BuildVtableCopies()
        {
            void* stockClass[Policy::kClassVtableSlots + 2] = {};
            void* stockWeapon[Policy::kWeaponVtableSlots + 2] = {};
            if (!ReadStockVtable(g_StockClassVtable, Policy::kClassVtableSlots, stockClass) ||
                !ReadStockVtable(g_StockWeaponVtable, Policy::kWeaponVtableSlots, stockWeapon))
                return false;

            constexpr size_t kThunkCount = Policy::kClassVtableSlots + Policy::kWeaponVtableSlots;
            if (!g_Thunks)
            {
                g_Thunks = static_cast<uint8_t*>(
                    VirtualAlloc(nullptr, kThunkCount * kThunkStride, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
                if (!g_Thunks)
                    return false;
                for (size_t i = 0; i < kThunkCount; ++i)
                {
                    // jmp dword ptr [stock slot]; int3; int3
                    const bool isClass = i < Policy::kClassVtableSlots;
                    const uintptr_t table = isClass ? g_StockClassVtable : g_StockWeaponVtable;
                    const size_t slot = isClass ? i : i - Policy::kClassVtableSlots;
                    const uint32_t slotAddress = static_cast<uint32_t>(table + slot * sizeof(void*));
                    uint8_t* const thunk = g_Thunks + i * kThunkStride;
                    thunk[0] = 0xFF;
                    thunk[1] = 0x25;
                    std::memcpy(thunk + 2, &slotAddress, sizeof(slotAddress));
                    thunk[6] = 0xCC;
                    thunk[7] = 0xCC;
                }
                DWORD oldProtect = 0;
                if (!VirtualProtect(g_Thunks, kThunkCount * kThunkStride, PAGE_EXECUTE_READ, &oldProtect))
                {
                    VirtualFree(g_Thunks, 0, MEM_RELEASE);
                    g_Thunks = nullptr;
                    return false;
                }
                FlushInstructionCache(GetCurrentProcess(), g_Thunks, kThunkCount * kThunkStride);
            }

            g_ClassVtable[0] = stockClass[0];
            for (size_t i = 0; i < Policy::kClassVtableSlots; ++i)
                g_ClassVtable[1 + i] = g_Thunks + i * kThunkStride;
            g_ClassVtable[1 + Policy::kClassBuildWeaponSlot] = reinterpret_cast<void*>(&CloakBuildWeaponHook);

            g_WeaponVtable[0] = stockWeapon[0];
            for (size_t i = 0; i < Policy::kWeaponVtableSlots; ++i)
                g_WeaponVtable[1 + i] = g_Thunks + (Policy::kClassVtableSlots + i) * kThunkStride;
            g_WeaponVtable[1 + Policy::kWeaponDestructorSlot] = reinterpret_cast<void*>(&CloakDestructorHook);
            g_WeaponVtable[1 + Policy::kWeaponActivateSlot] = reinterpret_cast<void*>(&CloakActivateHook);
            g_WeaponVtable[1 + Policy::kWeaponDeactivateSlot] = reinterpret_cast<void*>(&CloakDeactivateHook);
            return true;
        }
    }

    void InstallCloakClassIfPossible()
    {
        if (g_Installed || g_GaveUp)
            return;
        if (EnvFlagEnabled(kKillSwitch))
        {
            if (!g_KillSwitchLogged)
            {
                g_KillSwitchLogged = true;
                LogShimA(LogLevel::Info, kComponent, "classLabel=cloak off (%s set)", kKillSwitch);
            }
            return;
        }

        const uintptr_t compareSite = HookEngine::ResolveNamedAddress("WeaponClass::Find class-label comparison");
        const uintptr_t dispatchSite = HookEngine::ResolveNamedAddress("WeaponClass::Find class build dispatch");
        if (!compareSite || !dispatchSite)
        {
            if (!g_UnresolvedLogged)
            {
                g_UnresolvedLogged = true;
                LogShimA(LogLevel::Info, kComponent,
                         "classLabel=cloak waiting: the WeaponClass::Find sites are not resolved yet");
            }
            return;
        }
        if (dispatchSite != compareSite + kDispatchAfterCompare)
        {
            GiveUp("the two WeaponClass::Find sites are not the expected 0x1A bytes apart");
            return;
        }

        uint32_t classVtable = 0;
        uint32_t weaponVtable = 0;
        const HookEngine::EngineRow rows[] = {
            { "ImageRefractClassVtable", &classVtable },
            { "ImageRefractVtable", &weaponVtable },
        };
        if (!HookEngine::BindEngineRows("Cloak class", rows))
        {
            GiveUp("ImageRefractClassVtable or ImageRefractVtable did not bind");
            return;
        }
        if (!Hooks::VtableTypeNameMatches(classVtable, ".?AVImageRefractClass@@") ||
            !Hooks::VtableTypeNameMatches(weaponVtable, ".?AVImageRefract@@"))
        {
            GiveUp("the vtable rows are not .?AVImageRefractClass@@ and .?AVImageRefract@@");
            return;
        }
        g_StockClassVtable = classVtable;
        g_StockWeaponVtable = weaponVtable;
        if (!BuildVtableCopies())
        {
            GiveUp("the ImageRefractClass or ImageRefract vtable is not the expected 3- or 17-slot table");
            return;
        }

        // Both sites are read and checked before either is written.
        uint8_t compareBytes[Policy::kLabelCompareSiteLength] = {};
        uint8_t dispatchBytes[Policy::kBuildDispatchSiteLength] = {};
        if (!HookEngine::ReadMemory(static_cast<uint32_t>(compareSite), compareBytes, sizeof(compareBytes)) ||
            !HookEngine::ReadMemory(static_cast<uint32_t>(dispatchSite), dispatchBytes, sizeof(dispatchBytes)) ||
            !Policy::IsStockLabelCompareSite(compareBytes) || !Policy::IsStockBuildDispatchSite(dispatchBytes))
        {
            // Not latched: on Steam a page SteamStub has not finished with
            // reads as a mismatch at the first pass, and the retry is cheap.
            if (!g_MismatchLogged)
            {
                g_MismatchLogged = true;
                LogShimA(LogLevel::Warn, kComponent,
                         "classLabel=cloak waiting: a WeaponClass::Find site does not hold the stock bytes yet");
            }
            return;
        }
        uint32_t iatSlot = 0;
        std::memcpy(&iatSlot, compareBytes + 2, sizeof(iatSlot));
        void* importedStricmp = nullptr;
        if (!HookEngine::ReadMemory(iatSlot, &importedStricmp, sizeof(importedStricmp)) || !importedStricmp)
        {
            GiveUp("the label compare's import slot is not readable");
            return;
        }
        g_Stricmp = reinterpret_cast<FnStricmp>(importedStricmp);

        // The dispatch goes in first: alone it is a pass-through. The compare
        // alone would build a cloak ODF as a plain Phantom VIR.
        uint8_t patch[Policy::kBuildDispatchSiteLength] = {};
        Policy::EncodeBuildDispatchSite(static_cast<uint32_t>(dispatchSite),
                                        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&CloakBuildDispatchHook)),
                                        patch);
        if (!HookEngine::WriteMemory(static_cast<uint32_t>(dispatchSite), patch, sizeof(patch)))
        {
            GiveUp("the class build dispatch could not be written");
            return;
        }
        uint8_t comparePatch[Policy::kLabelCompareSiteLength] = {};
        Policy::EncodeLabelCompareSite(static_cast<uint32_t>(compareSite),
                                       static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&CloakLabelCompareHook)),
                                       comparePatch);
        if (!HookEngine::WriteMemory(static_cast<uint32_t>(compareSite), comparePatch, sizeof(comparePatch)))
        {
            GiveUp("the label compare could not be written (the build dispatch stays as a pass-through)");
            return;
        }

        g_Installed = true;
        LogShimA(LogLevel::Info, kComponent,
                 "installed classLabel=cloak (ImageRefractClass alias; Phantom VIR plus RED Field; weapon vtable "
                 "copy slots %u destructor, %u Activate, %u Deactivate; single player, or a network game with the "
                 "mission opt-in or the lifted gates; kill switch %s)",
                 static_cast<unsigned>(Policy::kWeaponDestructorSlot),
                 static_cast<unsigned>(Policy::kWeaponActivateSlot),
                 static_cast<unsigned>(Policy::kWeaponDeactivateSlot), kKillSwitch);
    }

    bool IsCloakClassInstalled()
    {
        return g_Installed;
    }

    bool SetCloakClassNetworkEnabled(bool enabled)
    {
        g_MissionAllowsNetwork.store(enabled, std::memory_order_release);
        LogShimA(LogLevel::Info, kComponent, "network-game opt-in %s by the mission%s", enabled ? "set" : "cleared",
                 enabled && !g_Installed ? " (classLabel=cloak is not installed)" : "");
        return !enabled || g_Installed;
    }

    void ResetCloakClassNetwork()
    {
        if (g_MissionAllowsNetwork.exchange(false, std::memory_order_acq_rel))
            LogShimA(LogLevel::Info, kComponent, "network-game opt-in cleared (mission reset)");
    }
}
