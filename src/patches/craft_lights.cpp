// craft_lights.cpp
// BZR Open Shim - [Graphics] CraftLights (issue #1592).
//
// A craft with nobody in it shows its running lights off; a piloted one
// keeps its own material. Display only: nothing in the simulation is read
// back or changed. Off by default, DX11 Enhanced only (the owner runs only
// there), single player only (include/craft_lights_policy.h says why).
//
// Every kScanIntervalFrames frames the GameObject arena is walked. For each
// live object the class and the AI process are read the way stock
// Tug::GetCommand reads them (GOG 2.2.301 0x005ED0B0-0x005ED1DE, the same
// fields as tug_piloted_pickup.cpp):
//   object +0x18          secondary vtable; slot 0, thiscall with
//                         ecx = object+0x18, returns the GameObjectClass;
//   class +0x14 / +0x1C   signature / category;
//   object +0xFC          AI process (0 = nobody in the craft).
// A craft seen empty on two walks in a row has its lights turned off through
// the craft material owner; one that is piloted again, or gone, gets them
// back at the next walk. The player's own craft gets them back the frame the
// player is in it.
//
// The class getter is called only when the vtable and the function lie
// inside the game image; every read runs under SEH. A fault or a C++
// exception turns the feature off for the session and gives the lights back.
#include "craft_lights.h"
#include "craft_lights_policy.h"
#include "craft_material_owner.h"

#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "engine_globals.h"
#include "shim_log.h"

#include <Windows.h>

#include <cstdint>
#include <cstring>
#include <unordered_set>

namespace BZROpenShim::CraftLights
{
    namespace
    {
        namespace Policy = CraftLightsPolicy;

        constexpr const char* kComponent = "craft-lights";
        constexpr size_t kObjClassInterfaceOffset = 0x18;
        constexpr size_t kClassSigOffset = 0x14;
        constexpr size_t kClassCategoryOffset = 0x1C;
        constexpr size_t kObjAiProcessOffset = 0xFC;

        using FnGetClass = void* (__thiscall*)(void* classInterface);

        bool g_optionOn = false;
        bool g_failed = false;
        bool g_loggedOn = false;
        uint32_t g_frame = 0;
        // Handles whose lights the owner has off, and those seen empty at the
        // last walk.
        std::unordered_set<uint32_t> g_dark;
        std::unordered_set<uint32_t> g_seenEmpty;
        std::unordered_set<uint32_t> g_emptyNow;  // walk scratch

        uintptr_t g_imageLow = 0;
        uintptr_t g_imageHigh = 0;

        void ResolveImage()
        {
            if (g_imageHigh)
                return;
            const auto* const base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
            if (!base)
                return;
            const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
            if (dos->e_magic != IMAGE_DOS_SIGNATURE)
                return;
            const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
            if (nt->Signature != IMAGE_NT_SIGNATURE)
                return;
            g_imageLow = reinterpret_cast<uintptr_t>(base);
            g_imageHigh = g_imageLow + nt->OptionalHeader.SizeOfImage;
        }

        bool InImage(uintptr_t address)
        {
            return address >= g_imageLow && address < g_imageHigh;
        }

        // The local player's GameObject, or null.
        void* ReadUserObject()
        {
            const uintptr_t slot = EngineGlobals::UserObjectSlot();
            if (!slot)
                return nullptr;
            __try
            {
                return *reinterpret_cast<void* const*>(slot);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        // Fills the class and AI process fields of q. False on a fault or a
        // pointer outside the game image, so the craft keeps its lights.
        bool ReadObject(void* object, Policy::Query& q)
        {
            __try
            {
                const auto* const o = static_cast<const uint8_t*>(object);
                void* const classInterface = const_cast<uint8_t*>(o + kObjClassInterfaceOffset);
                const auto* const vtable = *reinterpret_cast<const FnGetClass* const*>(classInterface);
                if (!InImage(reinterpret_cast<uintptr_t>(vtable)))
                    return false;
                const FnGetClass getClass = vtable[0];
                if (!InImage(reinterpret_cast<uintptr_t>(getClass)))
                    return false;
                const auto* const cls = static_cast<const uint8_t*>(getClass(classInterface));
                if (!cls)
                    return false;
                std::memcpy(&q.classSig, cls + kClassSigOffset, sizeof(q.classSig));
                std::memcpy(&q.classCategory, cls + kClassCategoryOffset, sizeof(q.classCategory));
                q.hasAiProcess = *reinterpret_cast<void* const*>(o + kObjAiProcessOffset) != nullptr;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void AllLightsBack()
        {
            for (const uint32_t handle : g_dark)
                CraftMaterials::SetLightsOff(handle, false);
            g_dark.clear();
            g_seenEmpty.clear();
        }

        void Walk(uint32_t playerHandle)
        {
            static void* s_objects[Hooks::kGameObjectArenaSlotCapacity];
            const size_t total =
                Hooks::CollectLiveGameObjectsFromArena(s_objects, Hooks::kGameObjectArenaSlotCapacity);
            void* const user = ReadUserObject();
            g_emptyNow.clear();
            for (size_t i = 0; i < total; ++i)
            {
                Policy::Query q;
                q.optionOn = true;
                q.singlePlayer = true;
                q.isUser = s_objects[i] == user;
                q.readOk = ReadObject(s_objects[i], q);
                if (!Policy::ShowsEmpty(q))
                    continue;
                int handle = 0;
                if (!Hooks::TryGetGameObjectHandleValue(s_objects[i], handle) || !handle)
                    continue;
                if (static_cast<uint32_t>(handle) != playerHandle)
                    g_emptyNow.insert(static_cast<uint32_t>(handle));
            }
            // Piloted again, or gone: lights back.
            for (auto it = g_dark.begin(); it != g_dark.end();)
            {
                if (g_emptyNow.count(*it))
                {
                    ++it;
                    continue;
                }
                CraftMaterials::SetLightsOff(*it, false);
                it = g_dark.erase(it);
            }
            // Empty on two walks in a row: dark.
            for (const uint32_t handle : g_emptyNow)
            {
                if (g_seenEmpty.count(handle) && g_dark.insert(handle).second)
                    CraftMaterials::SetLightsOff(handle, true);
            }
            g_seenEmpty.swap(g_emptyNow);
        }
    }

    void OnMissionStart()
    {
        bool value = false;
        g_optionOn = TryGetUserConfigBool("Graphics", "CraftLights", value) && value;
        g_frame = 0;
        g_dark.clear();
        g_seenEmpty.clear();
        if (g_optionOn && !g_loggedOn && !g_failed)
        {
            g_loggedOn = true;
            LogShimA(LogLevel::Info, kComponent,
                "[LIGHTS] [Graphics] CraftLights on: empty craft show their lights off (single player)");
        }
    }

    void Frame(uint32_t playerHandle)
    {
        if (!g_optionOn || g_failed)
            return;
        try
        {
            // The player is in a craft that was dark: lights back at once.
            if (playerHandle)
            {
                g_seenEmpty.erase(playerHandle);
                if (g_dark.erase(playerHandle))
                    CraftMaterials::SetLightsOff(playerHandle, false);
            }
            if ((++g_frame % Policy::kScanIntervalFrames) != 0)
                return;
            ResolveImage();
            // Without the player's object or the game image nothing is told
            // apart safely; a network game shows nothing.
            if (!g_imageHigh || !playerHandle || !Hooks::IsSinglePlayerSession())
            {
                AllLightsBack();
                return;
            }
            Walk(playerHandle);
        }
        catch (...)
        {
            g_failed = true;
            LogShimA(LogLevel::Error, kComponent, "[LIGHTS] disabled for this session: C++ exception in the walk");
            for (const uint32_t handle : g_dark)
                CraftMaterials::SetLightsOff(handle, false);
            g_dark.clear();
            g_seenEmpty.clear();
        }
    }

    void Forget()
    {
        g_frame = 0;
        g_dark.clear();
        g_seenEmpty.clear();
    }
}
