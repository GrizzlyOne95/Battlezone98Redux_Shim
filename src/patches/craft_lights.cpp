// craft_lights.cpp
// BZR Open Shim - [Graphics] CraftLights (issue #1592).
//
// A craft with nobody in it shows its running lights off; a piloted one
// keeps its own material. Display only: nothing in the simulation is read
// back or changed. Off by default, DX11 Enhanced only (the owner runs only
// there), single player only (include/craft_lights_policy.h says why).
//
// Every kScanIntervalFrames frames the GameObject arena is walked. For each
// live GameObject the fields stock Tug::GetCommand decides "empty craft" by
// are read (GOG 2.2.301 0x005ED0B0-0x005ED1DE, as tug_piloted_pickup.cpp):
//   object +0xF8          GameObjectClass (kGameObjectClassOffset; stock
//                         reaches the same class through a virtual getter,
//                         which is not called here);
//   class +0x14 / +0x1C   signature / category;
//   object +0xFC          AI process (0 = nobody in the craft).
// A craft seen empty on two walks in a row has its lights turned off through
// the craft material owner; one that is piloted again, or gone, gets them
// back at the next walk. The player's own craft gets them back the frame the
// player is in it.
//
// Nothing is called through an arena entry, only read, under SEH, and only
// for an entry IsLikelyGameObjectEntry identifies as a GameObject. Repeated
// read faults or a C++ exception turn the feature off for the session and
// give the lights back.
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
        constexpr size_t kClassSigOffset = 0x14;
        constexpr size_t kObjAiProcessOffset = 0xFC;

        // A read that faults this often turns the feature off.
        constexpr unsigned kMaxReadFaults = 32;

        bool g_optionOn = false;
        bool g_failed = false;
        bool g_loggedOn = false;
        uint32_t g_frame = 0;
        unsigned g_readFaults = 0;
        // Handles whose lights the owner has off, and those seen empty at the
        // last walk.
        std::unordered_set<uint32_t> g_dark;
        std::unordered_set<uint32_t> g_seenEmpty;
        std::unordered_set<uint32_t> g_emptyNow;  // walk scratch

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

        // Fills the class and AI process fields of q. Nothing is called
        // through the object: an arena entry can carry an abstract vtable
        // whose slots end in _purecall, which no handler contains
        // (bzr_hooks_internal.h, IsLikelyGameObjectEntry). False for an entry
        // that is not a GameObject and on a fault, so the craft keeps its
        // lights; `faulted` tells the two apart.
        bool ReadObject(void* object, Policy::Query& q, bool& faulted)
        {
            faulted = false;
            if (!Hooks::IsLikelyGameObjectEntry(object))
                return false;
            __try
            {
                const auto* const o = static_cast<const uint8_t*>(object);
                const auto* const cls = *reinterpret_cast<const uint8_t* const*>(o + Hooks::kGameObjectClassOffset);
                if (!cls)
                    return false;
                std::memcpy(&q.classSig, cls + kClassSigOffset, sizeof(q.classSig));
                std::memcpy(&q.classCategory, cls + Hooks::kObjectClassTypeOffset, sizeof(q.classCategory));
                q.hasAiProcess = *reinterpret_cast<void* const*>(o + kObjAiProcessOffset) != nullptr;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                faulted = true;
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
                bool faulted = false;
                q.readOk = ReadObject(s_objects[i], q, faulted);
                if (faulted && ++g_readFaults >= kMaxReadFaults)
                {
                    g_failed = true;
                    LogShimA(LogLevel::Error, kComponent,
                        "[LIGHTS] disabled for this session: %u faults reading game objects", g_readFaults);
                    AllLightsBack();
                    return;
                }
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

    bool Active()
    {
        return g_optionOn && !g_failed;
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
            // A network game shows nothing.
            if (!Hooks::IsSinglePlayerSession())
            {
                AllLightsBack();
                return;
            }
            // Without the player's object the player's own craft cannot be
            // told apart: no walk, and what is dark stays as it is.
            if (!playerHandle)
                return;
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
