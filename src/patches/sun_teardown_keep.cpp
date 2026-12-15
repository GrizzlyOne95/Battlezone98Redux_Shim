// sun_teardown_keep.cpp -- [Fixes] KeepSunOnObjectTeardown (#1391).
//
// FUN_0067E550 (cdecl, one SceneNode*) tears down one object's scene node:
// FUN_0067D090(node) destroys what is attached to it and the node itself.
// Then, whatever node it was given, it destroys the global sun:
//
//     0x0067E566  cmp dword ptr [TerrainMasterLight],0 ; je 0x0067E591
//                 SceneManager::destroyLight(TerrainMasterLight)   ; vtbl +0x138
//     0x0067E591  mov dword ptr [TerrainMasterLight],0
//     0x0067E59B  mov esp,ebp ; pop ebp ; ret
//
// Its only callers are GameObject removal (0x004DAE70, twice) and ordnance
// render teardown (0x00680620), so every round and every object that leaves
// the world deletes the sun, and the next frame render (0x00682540) builds a
// new one through 0x0067DF70: about 1,600 rebuilds a mission, 2-3 a second in
// combat. The sun is never attached to a node (0x0067DF70 only creates it),
// so no caller needs it gone; mission load (0x0067E0E0), the named teardown
// (0x0067E130) and the scene teardown (0x0067D0C0) destroy it on their own.
// The churn left Ogre's per-frame light lists naming a freed light, flashed
// one stock-lit frame per rebuild, wiped EXU sun overrides, and is the lead
// suspect for the mid-match sun loss in #1391.
//
// Fix: write "jmp 0x0067E59B" (EB 33) over the cmp, so the helper still
// destroys the node and returns without touching the sun. Nothing branches
// into the skipped bytes: the only jump inside them is the je, which is
// itself skipped. The engine_addresses row pins the whole tail, epilogue
// included, and the cmp's operand is checked against the TerrainMasterLight
// row. Render state only, no simulation or wire effect, so it is not gated
// on single player. SUNWATCH stays as the fallback and should go quiet.
// Applied once at startup; the stock bytes come back only by restarting with
// the key off.
//
// Scene teardown (FUN_0067D0C0: mission end via 0x00618370, save load,
// replay, the MP picker dtor 0x007AA360) runs destroyAllLights, which frees
// the sun, but never nulls the slot. Stock got away with it because object
// teardown had usually nulled the slot already; with the sun kept, the slot
// would name a freed light until the next mission load, and a teardown in a
// running world would leave no sun at all (the frame render rebuilds only a
// null slot). So the teardown is detoured to null the slot after it runs,
// which is the stock state after the light is gone. The detour goes in first:
// without it the sun skip is not written.

#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <Windows.h>

#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            constexpr const char* kComponent = "SUNKEEP";
            // cmp dword ptr [imm32],imm8 opcode bytes; the operand follows.
            constexpr uint8_t kStockOpcode[2] = { 0x83, 0x3D };
            constexpr size_t kSunOperandOffset = 2;
            // From the cmp to the epilogue: the pinned row's +0x35.
            constexpr uint8_t kEpilogueOffset = 0x35;
            constexpr uint8_t kSkipBytes[2] = { 0xEB, static_cast<uint8_t>(kEpilogueOffset - 2) };
            static_assert(kSkipBytes[1] == 0x33, "short jmp displacement counts from the next instruction");

            bool g_ConfigRead = false;
            uint32_t g_SunSlot = 0;
            using FnSceneTeardown = void(__cdecl*)();
            InlineDetour32 g_TeardownDetour = {};
            FnSceneTeardown g_TeardownOriginal = nullptr;

            // cdecl, no arguments, no return value (FUN_0067D0C0).
            void __cdecl SceneTeardownHook()
            {
                g_TeardownOriginal();
                // destroyAllLights inside freed whatever the slot named.
                *reinterpret_cast<void* volatile*>(static_cast<uintptr_t>(g_SunSlot)) = nullptr;
            }

            void Install()
            {
                uint32_t site = 0;
                uint32_t sunSlot = 0;
                uint32_t teardown = 0;
                const HookEngine::EngineRow rows[] = {
                    { "SunTeardownLightDestroy", &site },
                    { "TerrainMasterLight", &sunSlot },
                    { "RenderSceneTeardown", &teardown },
                };
                if (!HookEngine::BindEngineRows("Keep sun on object teardown", rows))
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "not installed: the sun teardown site did not match this build; stock rebuilds kept");
                    return;
                }

                uint8_t current[2 + sizeof(uint32_t)] = {};
                if (!HookEngine::ReadMemory(site, current, sizeof(current)))
                {
                    LogShimA(LogLevel::Warn, kComponent, "not installed: site 0x%08X unreadable", site);
                    return;
                }
                uint32_t operand = 0;
                std::memcpy(&operand, current + kSunOperandOffset, sizeof(operand));
                if (std::memcmp(current, kStockOpcode, sizeof(kStockOpcode)) != 0 || operand != sunSlot)
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "not installed: site 0x%08X does not test the sun slot 0x%08X (operand 0x%08X)",
                             site, sunSlot, operand);
                    return;
                }
                // push ebp; mov ebp,esp; mov eax,[RenderGlobals]: 8 bytes,
                // already checked by the RenderSceneTeardown row. Nothing may
                // read operands inside them after this (vehicle_preview.cpp
                // checks the RenderGlobals operand at +0x0D, not +0x04).
                g_SunSlot = sunSlot;
                if (!InstallInlineDetour32(g_TeardownDetour, teardown,
                                           reinterpret_cast<void*>(&SceneTeardownHook), 8, nullptr, 0,
                                           PublishTrampolineSlot(g_TeardownOriginal)))
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "not installed: scene teardown 0x%08X could not be detoured; stock rebuilds kept",
                             teardown);
                    return;
                }
                if (!HookEngine::WriteMemory(site, kSkipBytes, sizeof(kSkipBytes)))
                {
                    // The detour stays: nulling a slot whose light was just
                    // freed is right with or without the skip.
                    LogShimA(LogLevel::Warn, kComponent,
                             "sun skip not installed: write to 0x%08X failed; stock rebuilds kept "
                             "(scene teardown 0x%08X still nulls the slot)",
                             site, teardown);
                    return;
                }
                LogShimA(LogLevel::Info, kComponent,
                         "installed at 0x%08X: object and ordnance teardown no longer destroy the sun; "
                         "scene teardown 0x%08X nulls the slot after freeing it",
                         site, teardown);
            }
        }

        void InitializeSunTeardownKeepConfig()
        {
            if (g_ConfigRead)
                return;
            g_ConfigRead = true;
            bool enabled = true;
            TryGetUserConfigBool(kUserConfigFixesSection, "KeepSunOnObjectTeardown", enabled);
            if (EnvFlagEnabled("OPENSHIM_DISABLE_KEEP_SUN_ON_TEARDOWN"))
                enabled = false;
            if (!enabled)
            {
                LogShimA(LogLevel::Info, kComponent,
                         "off ([Fixes] KeepSunOnObjectTeardown=0 or OPENSHIM_DISABLE_KEEP_SUN_ON_TEARDOWN); stock rebuilds kept");
                return;
            }
            Install();
        }
    }
}
