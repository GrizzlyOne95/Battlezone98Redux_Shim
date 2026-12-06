#include "convoy_class.h"

#include "convoy_class_policy.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <Windows.h>
#include <cstddef>
#include <cstdint>
#include <cstring>

// classLabel = "convoy" (pure utility transport / convoy unit).
//
// Aliases HoverCraftClass (keeping 4CC 'HOVR' and normal hover physics — no
// tug physics or pickup/drop logic), stamps classLabel = "convoy", assigns the
// Utility team-slot range (25..34), and swaps built objects onto an OpenShim
// copy of HoverCraftVtable whose UpdateModeList (slot 23) runs the stock fill
// and then strips every menu entry except Follow Me (slot 0), Go To Nav
// (slot 1), and Pick Me Up (slot 4).

namespace BZROpenShim
{
    namespace
    {
        namespace Policy = ConvoyClassPolicy;

        constexpr char kComponent[] = "CONVOY";
        constexpr char kConvoyClassLabel[] = "convoy";
        constexpr char kHoverClassLabel[] = "hover";
        constexpr char kKillSwitch[] = "OPENSHIM_DISABLE_CONVOY_CLASS";

        constexpr size_t kClassLabelOffset = 0x18;
        constexpr size_t kClassMinSlotOffset = 0x13C;
        constexpr size_t kClassMaxSlotOffset = 0x140;

        constexpr size_t kObjModeListOffset = 0x1A4;
        constexpr size_t kModeListEnabledOffset = 0x2C;

        constexpr size_t kHoverVtableSlots = 42;
        constexpr size_t kUpdateModeListSlot = 23;
        constexpr size_t kThunkStride = 8;

        using FnThisVoid = void (__thiscall*)(void*);

        bool g_Installed = false;
        bool g_InstallAttempted = false;
        uintptr_t g_HoverVtable = 0;
        uint8_t* g_Thunks = nullptr;
        void* g_ConvoyVtable[kHoverVtableSlots + 1] = {};

        thread_local bool g_ConvoyBuildPending = false;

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

        bool IsConvoyClass(const void* objectClass)
        {
            if (!objectClass)
                return false;
            __try
            {
                const char* label = *reinterpret_cast<const char* const*>(
                    static_cast<const uint8_t*>(objectClass) + kClassLabelOffset);
                return label == kConvoyClassLabel;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void __fastcall ConvoyUpdateModeListHook(void* self, void* /*edx*/)
        {
            reinterpret_cast<FnThisVoid>(g_Thunks + kUpdateModeListSlot * kThunkStride)(self);

            __try
            {
                auto* list = static_cast<uint8_t*>(self) + kObjModeListOffset;
                int32_t modes[Policy::kModeSlots] = {};
                uint32_t enabled = 0;
                std::memcpy(modes, list, sizeof(modes));
                std::memcpy(&enabled, list + kModeListEnabledOffset, sizeof(enabled));

                Policy::FilterConvoyModeList(modes, enabled);

                std::memcpy(list, modes, sizeof(modes));
                std::memcpy(list + kModeListEnabledOffset, &enabled, sizeof(enabled));
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        bool BuildConvoyVtable(uintptr_t stockVtable, uintptr_t stockUpdateModeList)
        {
            void* stock[kHoverVtableSlots + 2] = {};
            if (!HookEngine::ReadMemory(static_cast<uint32_t>(stockVtable - sizeof(void*)), stock, sizeof(stock)))
                return false;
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

            g_ConvoyVtable[0] = stock[0]; // RTTI CompleteObjectLocator
            for (size_t i = 0; i < kHoverVtableSlots; ++i)
                g_ConvoyVtable[1 + i] = g_Thunks + i * kThunkStride;
            g_ConvoyVtable[1 + kUpdateModeListSlot] = reinterpret_cast<void*>(&ConvoyUpdateModeListHook);
            return true;
        }
    }

    bool MatchConvoyClassLabel(const char* registeredLabel,
                               const char* odfLabel,
                               ConvoyStricmpFn stricmpFn)
    {
        if (!g_Installed || !registeredLabel || !odfLabel || !stricmpFn)
            return false;
        if (stricmpFn(registeredLabel, kHoverClassLabel) != 0 ||
            stricmpFn(odfLabel, kConvoyClassLabel) != 0)
        {
            return false;
        }
        g_ConvoyBuildPending = true;
        return true;
    }

    bool TakeConvoyBuildPending()
    {
        const bool pending = g_ConvoyBuildPending;
        g_ConvoyBuildPending = false;
        return pending;
    }

    void ConfigureConvoyClass(void* objectClass, uint32_t odfNameLo, uint32_t odfNameHi)
    {
        if (!g_Installed || !objectClass)
            return;

        __try
        {
            auto* bytes = static_cast<uint8_t*>(objectClass);
            *reinterpret_cast<const char**>(bytes + kClassLabelOffset) = kConvoyClassLabel;
            *reinterpret_cast<int32_t*>(bytes + kClassMinSlotOffset) = Policy::kUtilityMinSlot;
            *reinterpret_cast<int32_t*>(bytes + kClassMaxSlotOffset) = Policy::kUtilityMaxSlot;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return;
        }

        char odfName[9] = {};
        std::memcpy(odfName, &odfNameLo, sizeof(odfNameLo));
        std::memcpy(odfName + sizeof(odfNameLo), &odfNameHi, sizeof(odfNameHi));
        odfName[8] = '\0';
        LogShimA(LogLevel::Info, kComponent,
            "built ODF %.8s as convoy class=%p slots=%d..%d",
            odfName, objectClass, Policy::kUtilityMinSlot, Policy::kUtilityMaxSlot);
    }

    void OnConvoyObjectBuilt(void* objectClass, void* object)
    {
        if (!g_Installed || !object || !IsConvoyClass(objectClass))
            return;

        __try
        {
            auto* vptr = reinterpret_cast<uintptr_t*>(object);
            if (*vptr == g_HoverVtable)
                *vptr = reinterpret_cast<uintptr_t>(&g_ConvoyVtable[1]);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
        }
    }

    void InstallConvoyClassIfPossible()
    {
        if (g_Installed || g_InstallAttempted)
            return;
        if (IsKillSwitchSet())
        {
            g_InstallAttempted = true;
            LogShimA(LogLevel::Info, kComponent, "disabled by %s", kKillSwitch);
            return;
        }

        uint32_t hoverVtable = 0;
        uint32_t updateModeList = 0;
        const HookEngine::EngineRow rows[] = {
            { "HoverCraftVtable", &hoverVtable },
            { "HoverCraftUpdateModeList", &updateModeList },
        };
        if (!HookEngine::BindEngineRows(kComponent, rows))
            return;

        g_InstallAttempted = true;
        if (!BuildConvoyVtable(hoverVtable, updateModeList))
        {
            LogShimA(LogLevel::Warn, kComponent,
                "HoverCraftVtable is not the expected 42-slot table with UpdateModeList in slot 23");
            return;
        }

        g_HoverVtable = hoverVtable;
        g_Installed = true;
        LogShimA(LogLevel::Info, kComponent,
            "installed convoy classLabel (Utility slots %d..%d, menu: Follow Me / Go To Nav / Pick Me Up)",
            Policy::kUtilityMinSlot, Policy::kUtilityMaxSlot);
    }
}
