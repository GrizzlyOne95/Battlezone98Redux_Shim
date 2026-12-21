// sky_cloud_order.cpp
// BZR Open Shim - TRN cloud layer draws in front of the TRN planets (#1709).
//
// Stock (GOG 2.2.301): the per-view sky pass sets the immediate render-queue
// group to 5 (RENDER_QUEUE_SKIES_EARLY) and draws, in order, the sun sprite,
// the sky events, the [Stars] sprites and the [Clouds] tiles. Redux bakes the
// [Stars] sprites into one entity whose sub-entities sit in group 5 at
// priority 0xFFFF - index, while the cloud tiles are immediate batches added
// at Ogre's default priority 100. Ogre draws a group's priorities in
// ascending order, so every planet (uranus.map over Achilles, saturn.map over
// Titan) is painted over the clouds that hang in front of it.
//
// Hook: the sky pass's call to the cloud-layer draw (REL32 patch
// "Sky Cloud Layer Draw") goes through DrawCloudsAfterPlanets, which draws the
// clouds into group 6 and then puts group 5 back. Group 6 renders after all of
// group 5 (the background dome is group 0, skyboxes and sky planes are group
// 5) and before the world (10+), so the clouds now cover the planets, the sun
// sprite and any skybox, as the 1.5 immediate order did. Rendering only, same
// in every session type. Kill switch: OPENSHIM_DISABLE_SKY_CLOUD_ORDER=1.

#include "sky_cloud_order.h"

#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "patcher.h"

#include <windows.h>
#include <cstdint>

namespace BZROpenShim
{
    namespace
    {
        using FnDrawClouds = void(__cdecl*)(void* view);
        using FnSetQueue = void(__cdecl*)(uint8_t group);

        constexpr uint8_t kSkyGroup = 5;    // RENDER_QUEUE_SKIES_EARLY: the sky pass's group
        constexpr uint8_t kCloudGroup = 6;  // after every sky renderable, before the world

        FnDrawClouds g_DrawClouds = nullptr;
        FnSetQueue g_SetQueue = nullptr;

        void __cdecl DrawCloudsAfterPlanets(void* view)
        {
            g_SetQueue(kCloudGroup);
            g_DrawClouds(view);
            g_SetQueue(kSkyGroup);
        }
    }

    void* PrepareSkyCloudOrderHook(uint32_t callAddress)
    {
        if (EnvFlagEnabled("OPENSHIM_DISABLE_SKY_CLOUD_ORDER"))
        {
            Log(L"[SKY-CLOUDS] OPENSHIM_DISABLE_SKY_CLOUD_ORDER set; clouds stay behind the planets (stock)\n");
            return nullptr;
        }
        void* original = HookEngine::ResolveRelCallTarget(callAddress);
        const uint32_t expected = HookEngine::ResolveNamedAddress("SkyClouds::Draw");
        const uint32_t setQueue = HookEngine::ResolveNamedAddress("RenderQueue::SetImmediateGroup");
        if (!original || expected == 0 || setQueue == 0 || reinterpret_cast<uintptr_t>(original) != expected)
        {
            Log(L"[SKY-CLOUDS] site 0x%08X calls %p, not SkyClouds::Draw 0x%08X (queue setter 0x%08X); "
                L"leaving stock call\n",
                callAddress, original, expected, setQueue);
            return nullptr;
        }
        g_DrawClouds = reinterpret_cast<FnDrawClouds>(original);
        g_SetQueue = reinterpret_cast<FnSetQueue>(static_cast<uintptr_t>(setQueue));
        Log(L"[SKY-CLOUDS] TRN cloud layer drawn in queue group %u, after the sky planets\n",
            static_cast<unsigned>(kCloudGroup));
        return reinterpret_cast<void*>(&DrawCloudsAfterPlanets);
    }
}
