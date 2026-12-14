// engine_flames.cpp
// BZR Open Shim - engine flames: runtime target resolution, the per-colour
// flame manager variants, faction jet flames and the three engine hook
// entry points (hovercraft emit, control, submit), split out of
// bzr_hooks.cpp.
#include "bzr_hooks.h"
#include "bzr_object_layout.h"
#include "bzr_hooks_internal.h"
#include "engine_globals.h"
#include "game_state.h"
#include "openshim_ini.h"
#include "openshim_preset_migration.h"
#include "openshim_assets.h"
#include "terrain_proxy.h"
#include "terrain_tile_blend.h"
#include "bzr_options_ui.h"
#include "remembered_mesh_bounds_table.h"
#include "patches.h"
#include "patcher.h"
#include "fog_wake_feature.h"
#include "mp_vehicle_preview_fix.h"
#include "shim_log.h"
#include "x86_length.h"
#include "ogre_shader_cache.h"
#include "ogre_enhanced_light_selection.h"
#include "render_effect_intent.h"
#include "render_profile_runtime.h"
#include "native_ui.h"
#include "../engine/native_ui_validation.h"
#include "ogre_animation_profiler.h"
#include "ogre_profiler_algorithms.h"
#include "weapon_convergence.h"
#include "headlight_falloff.h"
#include "shadow_far_distance.h"
#include "sun_flash.h"
#include "chunk_batch_invalidation.h"
#include "ai_range_policy.h"
#include "lcbench_safety_policy.h"
#include "hook_engine.h"
#include "ui_performance.h"
#include "openshim_events.h"
#include "player_kill_trace.h"
#include "net_optimizer.h"
#include "pond_class_label.h"
#include "engine_flame_color.h"
#include "odf_item_hooks.h"
#include "scene_mutation_drain.h"
#include <Windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <array>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <intrin.h>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <climits>
#include <exception>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <unordered_set>
#include <unordered_map>
#include <vector>
#include <memory>

namespace BZROpenShim
{
    static FnExuGetTeamEngineFlameColor g_ExuFn_GetTeamEngineFlameColor = nullptr;

    static HMODULE g_ExuTeamEngineFlameColorModule = nullptr;

    namespace Hooks
    {
        bool g_LoggedEngineFlameTargetFailure = false;
        bool g_LoggedEngineFlameVtableHook = false;
        bool g_EngineFlameVariantsInitialized = false;
        bool g_EngineFlameVariantsInitAttempted = false;
        // The secondary manager is only seen once a craft emits through the
        // second HoverCraft::UpdateGimbals AddFlame site, which needs a ray hit, so
        // some maps never reach it. Its clones are made when it shows up.
        bool g_EngineFlameSecondaryVariantsCloned = false;
        bool g_EngineFlameVtableHooksInstalled = false;
        int g_EngineFlamePrimaryRedTexture = 0;
        int g_EngineFlamePrimaryBlueTexture = 0;
        int g_EngineFlamePrimaryGreenTexture = 0;
        int g_EngineFlamePrimaryOrangeTexture = 0;
        int g_EngineFlamePrimaryBlackDogTexture = 0;
        // Validate-on-use (see ValidateEngineFlameTexture): the candidate each
        // colour's handle (1..5) was resolved from, and the flame frame it was
        // last checked in. Names point into CandidateNames' static tables.
        static const char* g_EngineFlameTextureNames[6] = {};
        static uint32_t g_EngineFlameTextureCheckedFrame[6] = {};
        static uint32_t g_EngineFlameFrameSerial = 1;
        static bool g_LoggedEngineFlameTableUnreadable = false;
        void* g_EngineFlamePrimaryManager = nullptr;
        void* g_EngineFlameSecondaryManager = nullptr;
        bool g_JetFlamesConfigInitialized = false;

        constexpr size_t kEngineFlameFlamePtrOffset = 0x1228;

        constexpr size_t kEngineFlameFlameTextureOffset = 0x123C;

        constexpr size_t kEngineFlameControlVtableOffset = 0x18;

        constexpr size_t kEngineFlameSubmitVtableOffset = 0x20;

        constexpr size_t kCraftHandleLoOffset = 0x15C;

        constexpr size_t kCraftHandleHiOffset = 0x160;

        constexpr int kEngineFlameColorDefault = 0;

        constexpr int kEngineFlameColorBlue = 1;

        constexpr int kEngineFlameColorRed = 2;

        constexpr int kEngineFlameColorGreen = 3;

        // Local ODF/faction colors. EXU's public per-team color ABI intentionally
        // remains the stock 0..3 range above; these values are selected only by
        // an ODF override or the faction fallback when JetFlames is enabled.
        constexpr int kEngineFlameColorOrange = 4;

        constexpr int kEngineFlameColorBlackDog = 5;

        constexpr size_t kGameObjectClassOdfNameOffset = 0x30;
        constexpr size_t kGameObjectClassLabelOffset = 0x18;

        static bool g_LoggedExuEngineFlameBridge = false;

        static bool g_LoggedExuEngineFlameBridgeMissing = false;

        alignas(16) static unsigned char g_EngineFlamePrimaryRed[kEngineFlameObjectSize] = {};

        alignas(16) static unsigned char g_EngineFlamePrimaryBlue[kEngineFlameObjectSize] = {};

        alignas(16) static unsigned char g_EngineFlamePrimaryGreen[kEngineFlameObjectSize] = {};

        alignas(16) static unsigned char g_EngineFlamePrimaryOrange[kEngineFlameObjectSize] = {};

        alignas(16) static unsigned char g_EngineFlamePrimaryBlackDog[kEngineFlameObjectSize] = {};

        alignas(16) static unsigned char g_EngineFlameSecondaryRed[kEngineFlameObjectSize] = {};

        alignas(16) static unsigned char g_EngineFlameSecondaryBlue[kEngineFlameObjectSize] = {};

        alignas(16) static unsigned char g_EngineFlameSecondaryGreen[kEngineFlameObjectSize] = {};

        alignas(16) static unsigned char g_EngineFlameSecondaryOrange[kEngineFlameObjectSize] = {};

        alignas(16) static unsigned char g_EngineFlameSecondaryBlackDog[kEngineFlameObjectSize] = {};

        static bool g_JetFlamesEnabled = kJetFlamesEnabledDefault;

        static void* GetEngineFlamePrimary()
        {
            return g_EngineFlamePrimaryManager;
        }

        static void* GetEngineFlameSecondary()
        {
            return g_EngineFlameSecondaryManager;
        }

        static void CloneSecondaryEngineFlameVariants();
        static void ValidateEngineFlameTexture(int color);


        static void LogEngineFlameTargetFailure(const wchar_t* name)
        {
            if (!name || !name[0])
                return;

            if (!g_LoggedEngineFlameTargetFailure)
            {
                Log(L"[FLAME] Failed to resolve Steam runtime target: %ls\n", name);
                g_LoggedEngineFlameTargetFailure = true;
            }
        }

        void ResolveEngineFlameRuntimeTargets()
        {
            if (g_BzrFn_EngineFlameAddFlame &&
                g_BzrFn_EngineFlameResolveTexture &&
                g_BzrFn_GetTeamNum)
            {
                return;
            }

            // Signatures, anchors and known-good constants for these three
            // live in the "resolves" array of scripts/patches.json. Each
            // resolution logs its match count and whether the scanned address
            // agrees with the constant, so an ambiguous or drifted signature
            // shows up in the log before it shows up as a missing effect.
            if (!g_BzrFn_EngineFlameAddFlame)
            {
                if (const uint32_t addFlame =
                        HookEngine::ResolveNamedAddress("EngineFlame::AddFlame"))
                {
                    g_BzrFn_EngineFlameAddFlame =
                        reinterpret_cast<FnEngineFlameAddFlame>(addFlame);
                }
                else
                {
                    LogEngineFlameTargetFailure(L"EngineFlame::AddFlame");
                }
            }

            if (!g_BzrFn_GetTeamNum)
            {
                if (const uint32_t getTeamNum =
                        HookEngine::ResolveNamedAddress("GetTeamNum"))
                {
                    g_BzrFn_GetTeamNum = reinterpret_cast<FnGetTeamNum>(getTeamNum);
                }
                else
                {
                    LogEngineFlameTargetFailure(L"GetTeamNum");
                }
            }

            if (!g_BzrFn_EngineFlameResolveTexture)
            {
                // One function in two roles: the engine flame texture lookup
                // and the HUD sprite lookup are the same code.
                if (const uint32_t resolveTexture =
                        HookEngine::ResolveNamedAddress("EngineFlame::ResolveTexture"))
                {
                    g_BzrFn_EngineFlameResolveTexture =
                        reinterpret_cast<FnEngineFlameResolveTexture>(resolveTexture);
                    g_BzrFn_HudSpriteLookup =
                        reinterpret_cast<FnHudSpriteLookup>(resolveTexture);
                }
                else
                {
                    LogEngineFlameTargetFailure(L"ResolveTexture");
                }
            }
        }

        static void ObserveEngineFlameManager(void* manager)
        {
            if (!manager)
                return;

            if (!g_EngineFlamePrimaryManager)
            {
                g_EngineFlamePrimaryManager = manager;
                Log(L"[FLAME] Observed primary engine flame manager=0x%p\n", manager);
                return;
            }

            if (manager != g_EngineFlamePrimaryManager && !g_EngineFlameSecondaryManager)
            {
                g_EngineFlameSecondaryManager = manager;
                Log(L"[FLAME] Observed secondary engine flame manager=0x%p\n", manager);
                if (g_EngineFlameVariantsInitialized)
                    CloneSecondaryEngineFlameVariants();
            }
        }

        static void EnsureEngineFlameVtableHooksInstalled(void* manager)
        {
            if (!g_IsSteamExe || g_EngineFlameVtableHooksInstalled || !manager)
                return;

            auto** vtable = *reinterpret_cast<void***>(manager);
            if (!vtable)
                return;

            const uintptr_t controlSlot =
                reinterpret_cast<uintptr_t>(vtable) + kEngineFlameControlVtableOffset;
            const uintptr_t submitSlot =
                reinterpret_cast<uintptr_t>(vtable) + kEngineFlameSubmitVtableOffset;
            const size_t controlIndex = kEngineFlameControlVtableOffset / sizeof(void*);
            const size_t submitIndex = kEngineFlameSubmitVtableOffset / sizeof(void*);

            // The originals come from the verified engine address table. When
            // either failed its guard, the hooks stay out: copying the vtable
            // slot instead would bind an unverified value, and once the DWORD
            // vtable patch has run that slot holds our own hook, which would
            // then call itself.
            if (!g_BzrFn_EngineFlameControl || !g_BzrFn_EngineFlameSubmit)
                return;

            using EngineFlameControlHookFn = void (__fastcall*)(void*, void*);
            using EngineFlameSubmitHookFn = void (__fastcall*)(void*, void*, void*);
            auto* controlHook =
                reinterpret_cast<void*>(static_cast<EngineFlameControlHookFn>(EngineFlameControlHook));
            auto* submitHook =
                reinterpret_cast<void*>(static_cast<EngineFlameSubmitHookFn>(EngineFlameSubmitHook));
            const bool controlPatched =
                (vtable[controlIndex] == controlHook) ||
                WritePointerValue(controlSlot, controlHook);
            const bool submitPatched =
                (vtable[submitIndex] == submitHook) ||
                WritePointerValue(submitSlot, submitHook);

            g_EngineFlameVtableHooksInstalled = controlPatched && submitPatched;
            if (g_EngineFlameVtableHooksInstalled && !g_LoggedEngineFlameVtableHook)
            {
                Log(L"[FLAME] Patched Steam engine flame vtable control=0x%08X submit=0x%08X\n",
                    static_cast<uint32_t>(controlSlot),
                    static_cast<uint32_t>(submitSlot));
                g_LoggedEngineFlameVtableHook = true;
            }
        }

        static uint32_t ResolveCraftHandle(void* craftPtr)
        {
            if (!craftPtr)
                return 0;

            auto* bytes = reinterpret_cast<uint8_t*>(craftPtr);
            const uint32_t low = *reinterpret_cast<uint32_t*>(bytes + kCraftHandleLoOffset);
            if (low == 0)
                return 0;

            const uint32_t high = *reinterpret_cast<uint32_t*>(bytes + kCraftHandleHiOffset);
            return ((high & 0x0FFFu) << 20) | (low & 0x000FFFFFu);
        }

        static void ResetEngineFlameQueue(void* manager)
        {
            if (!manager)
                return;

            auto* bytes = reinterpret_cast<uint8_t*>(manager);
            *reinterpret_cast<uintptr_t*>(bytes + kEngineFlameFlamePtrOffset) =
                reinterpret_cast<uintptr_t>(bytes + 0x28);
        }

        static void SetEngineFlameTexture(void* manager, int textureHandle)
        {
            if (!manager)
                return;

            auto* bytes = reinterpret_cast<uint8_t*>(manager);
            *reinterpret_cast<int*>(bytes + kEngineFlameFlameTextureOffset) = textureHandle;
        }

        static FnExuGetTeamEngineFlameColor ResolveExuTeamEngineFlameColor()
        {
            // Asked once per craft per frame (SelectEngineFlameManager). The
            // module set only changes at load time, so re-probe once a second
            // and answer from the cache in between (null means not loaded).
            static ULONGLONG s_nextProbeTick = 0;
            const ULONGLONG now = GetTickCount64();
            if (now < s_nextProbeTick)
                return g_ExuFn_GetTeamEngineFlameColor;
            s_nextProbeTick = now + 1000;
            HMODULE exuModule = GetModuleHandleA("exu.dll");
            if (!exuModule)
                exuModule = GetModuleHandleA("ExtraUtilities.dll");

            if (!exuModule)
            {
                g_ExuFn_GetTeamEngineFlameColor = nullptr;
                g_ExuTeamEngineFlameColorModule = nullptr;
                if (!g_LoggedExuEngineFlameBridgeMissing)
                {
                    Log(L"[FLAME] EXU module not loaded; team engine flame colors default to stock blue\n");
                    g_LoggedExuEngineFlameBridgeMissing = true;
                }
                return nullptr;
            }

            if (g_ExuFn_GetTeamEngineFlameColor && g_ExuTeamEngineFlameColorModule == exuModule)
                return g_ExuFn_GetTeamEngineFlameColor;

            auto* proc = reinterpret_cast<FnExuGetTeamEngineFlameColor>(
                GetProcAddress(exuModule, "EXU_GetTeamEngineFlameColor"));
            if (!proc)
            {
                g_ExuFn_GetTeamEngineFlameColor = nullptr;
                g_ExuTeamEngineFlameColorModule = nullptr;
                if (!g_LoggedExuEngineFlameBridgeMissing)
                {
                    Log(L"[FLAME] EXU_GetTeamEngineFlameColor export missing; team engine flame colors disabled\n");
                    g_LoggedExuEngineFlameBridgeMissing = true;
                }
                return nullptr;
            }

            g_ExuFn_GetTeamEngineFlameColor = proc;
            g_ExuTeamEngineFlameColorModule = exuModule;
            g_LoggedExuEngineFlameBridgeMissing = false;
            if (!g_LoggedExuEngineFlameBridge)
            {
                Log(L"[FLAME] Connected EXU engine flame color bridge from module=0x%p\n", exuModule);
                g_LoggedExuEngineFlameBridge = true;
            }
            return g_ExuFn_GetTeamEngineFlameColor;
        }

        static int ResolveTeamEngineFlameColor(int team)
        {
            if (team <= 0)
                return kEngineFlameColorDefault;

            auto* exuGetColor = ResolveExuTeamEngineFlameColor();
            if (!exuGetColor)
                return kEngineFlameColorDefault;

            int color = kEngineFlameColorDefault;
            __try
            {
                color = exuGetColor(team);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                g_ExuFn_GetTeamEngineFlameColor = nullptr;
                g_ExuTeamEngineFlameColorModule = nullptr;
                if (!g_LoggedExuEngineFlameBridgeMissing)
                {
                    Log(L"[FLAME] EXU engine flame color bridge call faulted; disabling cached bridge and falling back to stock blue\n");
                    g_LoggedExuEngineFlameBridgeMissing = true;
                }
                return kEngineFlameColorDefault;
            }
            if (color < kEngineFlameColorDefault || color > kEngineFlameColorGreen)
                return kEngineFlameColorDefault;
            return color;
        }

        static int ResolveEngineFlameTextureHandle(const char* const* candidates, size_t count, const wchar_t* colorName,
            const char** outName)
        {
            *outName = nullptr;
            if (!g_BzrFn_EngineFlameResolveTexture || !candidates || count == 0)
                return 0;

            for (size_t i = 0; i < count; ++i)
            {
                const char* candidate = candidates[i];
                if (!candidate || !candidate[0])
                    continue;

                BzrString textureName = {};
                BzrStringInitEmpty(&textureName);
                BzrStringAssign(&textureName, candidate, std::strlen(candidate));
                const int textureHandle = g_BzrFn_EngineFlameResolveTexture(&textureName);
                BzrStringFree(&textureName);

                if (textureHandle != 0)
                {
                    Log(L"[FLAME] Resolved %ls engine flame texture '%hs' => 0x%08X\n",
                        colorName ? colorName : L"unknown",
                        candidate,
                        textureHandle);
                    *outName = candidate;
                    return textureHandle;
                }
            }

            Log(L"[FLAME] Failed to resolve any %ls engine flame texture candidate\n",
                colorName ? colorName : L"unknown");
            return 0;
        }

        static void CloneEngineFlameManager(void* destination, const void* source, int textureHandle)
        {
            if (!destination || !source || textureHandle == 0)
                return;

            std::memcpy(destination, source, kEngineFlameObjectSize);
            ResetEngineFlameQueue(destination);
            SetEngineFlameTexture(destination, textureHandle);
        }

        static void EnsureEngineFlameVariantsInitialized()
        {
            if (g_EngineFlameVariantsInitialized)
                return;

            if (g_IsSteamExe)
                ResolveEngineFlameRuntimeTargets();

            // Only the primary is required: the secondary may never be seen on
            // a map (see g_EngineFlameSecondaryVariantsCloned).
            if (!GetEngineFlamePrimary() || !g_BzrFn_EngineFlameResolveTexture)
                return;

            if (g_EngineFlameVariantsInitAttempted)
                return;

            g_EngineFlameVariantsInitAttempted = true;

            // Blue is a real stock asset: bzone.zfs carries "exhaust_b",
            // WITHOUT the ".0" suffix that "exhaust_r.0" has. Blue used to be
            // aliased to "leave the stock manager alone", which is why NSDF
            // craft kept the orange stock flame instead of a faction colour.
            // The candidate lists live in engine_flame_color.h, shared with
            // the [FLAME-CHECK] assertion.
            const auto resolveColor = [](int color, const wchar_t* name)
            {
                size_t count = 0;
                const char* const* candidates = EngineFlameColor::CandidateNames(color, count);
                return ResolveEngineFlameTextureHandle(candidates, count, name, &g_EngineFlameTextureNames[color]);
            };
            g_EngineFlamePrimaryBlueTexture = resolveColor(kEngineFlameColorBlue, L"blue");
            g_EngineFlamePrimaryRedTexture = resolveColor(kEngineFlameColorRed, L"red");
            g_EngineFlamePrimaryGreenTexture = resolveColor(kEngineFlameColorGreen, L"green");
            // Orange (CCA) and Black Dog blood red are always drawn as an RGB tint
            // over the stock red/green/blue sprites (SubmitRgbFlames), never from
            // a mod's dedicated rows. Those rows (exhaust_o / exhaust_bd, appended
            // to spritea.st by Campaign Reimagined) exist only while that mod's
            // sprite table is loaded, so the same option drew a different flame in
            // CR missions than in stock, Instant Action and multiplayer. Leaving
            // the handles at 0 turns off every dedicated-sprite path below.
            g_EngineFlamePrimaryOrangeTexture = 0;
            g_EngineFlamePrimaryBlackDogTexture = 0;

            void* primary = GetEngineFlamePrimary();
            if (g_EngineFlamePrimaryRedTexture != 0)
            {
                CloneEngineFlameManager(g_EngineFlamePrimaryRed, primary, g_EngineFlamePrimaryRedTexture);
            }

            if (g_EngineFlamePrimaryBlueTexture != 0)
            {
                CloneEngineFlameManager(g_EngineFlamePrimaryBlue, primary, g_EngineFlamePrimaryBlueTexture);
            }

            if (g_EngineFlamePrimaryGreenTexture != 0)
            {
                CloneEngineFlameManager(g_EngineFlamePrimaryGreen, primary, g_EngineFlamePrimaryGreenTexture);
            }

            if (g_EngineFlamePrimaryOrangeTexture != 0)
            {
                CloneEngineFlameManager(g_EngineFlamePrimaryOrange, primary, g_EngineFlamePrimaryOrangeTexture);
            }

            if (g_EngineFlamePrimaryBlackDogTexture != 0)
            {
                CloneEngineFlameManager(g_EngineFlamePrimaryBlackDog, primary, g_EngineFlamePrimaryBlackDogTexture);
            }

            g_EngineFlameVariantsInitialized = true;
            if (GetEngineFlameSecondary())
                CloneSecondaryEngineFlameVariants();
            Log(L"[FLAME] Engine flame variants initialized blue=%hs red=%hs green=%hs orange=%hs blackdog=%hs\n",
                g_EngineFlamePrimaryBlueTexture != 0 ? "yes" : "no",
                g_EngineFlamePrimaryRedTexture != 0 ? "yes" : "no",
                g_EngineFlamePrimaryGreenTexture != 0 ? "yes" : "no",
                "tint", "tint");
        }

        // Walks GameObject -> GameObjectClass -> ODF name. Mirrors the engine's
        // GetOdf chain; SEH-guarded so a malformed object can never fault
        // the render path. Build-independent (no hardcoded addresses), so it also
        // works on the Steam executable.
        bool TryGetCraftOdfName(void* craftPtr, char* out, size_t outSize)
        {
            if (out && outSize)
                out[0] = '\0';
            if (!craftPtr || !out || outSize == 0)
                return false;

            __try
            {
                auto* obj = reinterpret_cast<uint8_t*>(craftPtr);
                void* classSub = obj + kGameObjectClassSubObjOffset;
                auto** vtbl = *reinterpret_cast<void***>(classSub);
                if (!vtbl)
                    return false;

                using ClassGetter = void*(__thiscall*)(void*);
                auto getClass = reinterpret_cast<ClassGetter>(vtbl[0]);
                void* klass = getClass(classSub);
                if (!klass)
                    return false;

                // The ODF name is an inline char[8] at class+0x30 (read by
                // address, matching GetOdf); may be exactly 8 chars (unterminated).
                const char* name = reinterpret_cast<const char*>(
                    reinterpret_cast<uint8_t*>(klass) + kGameObjectClassOdfNameOffset);
                const size_t maxCopy =
                    (outSize - 1 < kGameObjectClassOdfNameMax) ? (outSize - 1)
                                                              : kGameObjectClassOdfNameMax;
                size_t i = 0;
                for (; i < maxCopy && name[i]; ++i)
                    out[i] = name[i];
                out[i] = '\0';
                return out[0] != '\0';
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                if (out && outSize)
                    out[0] = '\0';
                return false;
            }
        }

        // Same chain as TryGetCraftOdfName, then the char* at class+0x18: the
        // gameplay category ("wingman", "person", "i76building", ...). Copies
        // into `out` (truncating) under __try; false when unreadable or empty.
        bool TryGetCraftClassLabel(void* craftPtr, char* out, size_t outSize)
        {
            if (out && outSize)
                out[0] = '\0';
            if (!craftPtr || !out || outSize == 0)
                return false;

            __try
            {
                void* classSub = reinterpret_cast<uint8_t*>(craftPtr) + kGameObjectClassSubObjOffset;
                auto** vtbl = *reinterpret_cast<void***>(classSub);
                if (!vtbl)
                    return false;

                using ClassGetter = void*(__thiscall*)(void*);
                void* klass = reinterpret_cast<ClassGetter>(vtbl[0])(classSub);
                if (!klass)
                    return false;

                const char* label = *reinterpret_cast<const char* const*>(
                    reinterpret_cast<uint8_t*>(klass) + kGameObjectClassLabelOffset);
                if (!label)
                    return false;
                size_t i = 0;
                for (; i + 1 < outSize && label[i]; ++i)
                    out[i] = label[i];
                out[i] = '\0';
                return out[0] != '\0';
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                out[0] = '\0';
                return false;
            }
        }

        static std::unordered_map<std::string, int> g_EngineFlameOdfColors;

        struct alignas(16) RgbFlameManager
        {
            unsigned char bytes[kEngineFlameObjectSize] = {};
        };

        struct RgbFlameVariants
        {
            RgbFlameManager primary[3];
            RgbFlameManager secondary[3];
        };

        // Stock red/green/blue textures share the exhaust silhouette. Rendering
        // their isolated channels additively supplies arbitrary RGB without a
        // new asset or tinting another craft's queued flames.
        static std::unordered_map<int, std::unique_ptr<RgbFlameVariants>> g_RgbFlameVariants;

        // Fills the secondary clones once both the variant textures and the
        // secondary manager are known, whichever arrives last. The Control and
        // Submit hooks only touch secondary clones after this has run, because
        // they key on thisPtr == the (by then observed) secondary manager.
        static void CloneSecondaryEngineFlameVariants()
        {
            void* secondary = GetEngineFlameSecondary();
            if (g_EngineFlameSecondaryVariantsCloned || !secondary || !g_EngineFlameVariantsInitialized)
                return;
            g_EngineFlameSecondaryVariantsCloned = true;
            if (g_EngineFlamePrimaryRedTexture != 0)
                CloneEngineFlameManager(g_EngineFlameSecondaryRed, secondary, g_EngineFlamePrimaryRedTexture);
            if (g_EngineFlamePrimaryBlueTexture != 0)
                CloneEngineFlameManager(g_EngineFlameSecondaryBlue, secondary, g_EngineFlamePrimaryBlueTexture);
            if (g_EngineFlamePrimaryGreenTexture != 0)
                CloneEngineFlameManager(g_EngineFlameSecondaryGreen, secondary, g_EngineFlamePrimaryGreenTexture);
            if (g_EngineFlamePrimaryOrangeTexture != 0)
                CloneEngineFlameManager(g_EngineFlameSecondaryOrange, secondary, g_EngineFlamePrimaryOrangeTexture);
            if (g_EngineFlamePrimaryBlackDogTexture != 0)
                CloneEngineFlameManager(g_EngineFlameSecondaryBlackDog, secondary, g_EngineFlamePrimaryBlackDogTexture);
            const int rgbTextures[] = {g_EngineFlamePrimaryRedTexture,
                g_EngineFlamePrimaryGreenTexture, g_EngineFlamePrimaryBlueTexture};
            for (const auto& entry : g_RgbFlameVariants)
                for (int i = 0; i < 3; ++i)
                    CloneEngineFlameManager(entry.second->secondary[i].bytes, secondary, rgbTextures[i]);
            Log(L"[FLAME] Secondary engine flame variants cloned (rgbQueues=%u)\n",
                static_cast<unsigned>(g_RgbFlameVariants.size()));
        }
        static thread_local uint32_t g_FlameSubmitRgb = 0xFFFFFFFFu;
        static InlineDetour32 g_FlameSpriteColourDetour;
        using FnSpriteColour = uint32_t(__cdecl*)(uint32_t, uint32_t);
        static FnSpriteColour g_OriginalFlameSpriteColour = nullptr;

        static uint32_t __cdecl FlameSpriteColourHook(uint32_t mode, uint32_t palette)
        {
            const uint32_t stock = g_OriginalFlameSpriteColour(mode, palette);
            return g_FlameSubmitRgb == 0xFFFFFFFFu ? stock
                : EngineFlameColor::TintVertex(stock, g_FlameSubmitRgb);
        }

        static bool EnsureFlameRgbHook()
        {
            HookEngine::FrameThreadSitesScope frameSites;
            if (g_OriginalFlameSpriteColour)
                return true;
            static bool attempted = false;
            if (attempted)
                return false;
            attempted = true;
            const uintptr_t address = HookEngine::ResolveNamedAddress("EngineFlame::SpriteColour");
            constexpr uint8_t prologue[] = {0x55, 0x8B, 0xEC, 0x51, 0x8B, 0x45, 0x08};
            if (!address || !InstallInlineDetour32(g_FlameSpriteColourDetour, address,
                    reinterpret_cast<void*>(FlameSpriteColourHook), sizeof(prologue), prologue, sizeof(prologue), BZROpenShim::PublishTrampolineSlot(g_OriginalFlameSpriteColour)))
            {
                Log(L"[FLAME] RGB sprite color hook unavailable; keeping stock flames\n");
                return false;
            }
            g_OriginalFlameSpriteColour = reinterpret_cast<FnSpriteColour>(g_FlameSpriteColourDetour.trampoline);
            Log(L"[FLAME] RGB sprite color hook installed at 0x%08X\n", static_cast<uint32_t>(address));
            return true;
        }

        static RgbFlameVariants* GetRgbFlameVariants(int color)
        {
            const auto cached = g_RgbFlameVariants.find(color);
            if (cached != g_RgbFlameVariants.end())
                return cached->second.get();
            EnsureEngineFlameVariantsInitialized();
            if (!g_EngineFlameVariantsInitialized || !g_EngineFlamePrimaryRedTexture ||
                !g_EngineFlamePrimaryGreenTexture || !g_EngineFlamePrimaryBlueTexture || !EnsureFlameRgbHook())
                return nullptr;
            // Bound allocation for unusually large mod sets; failure stays stock.
            if (g_RgbFlameVariants.size() >= 64)
                return nullptr;
            auto variants = std::make_unique<RgbFlameVariants>();
            const int textures[] = {g_EngineFlamePrimaryRedTexture,
                g_EngineFlamePrimaryGreenTexture, g_EngineFlamePrimaryBlueTexture};
            for (int i = 0; i < 3; ++i)
            {
                CloneEngineFlameManager(variants->primary[i].bytes, GetEngineFlamePrimary(), textures[i]);
                CloneEngineFlameManager(variants->secondary[i].bytes, GetEngineFlameSecondary(), textures[i]);
            }
            auto* result = variants.get();
            g_RgbFlameVariants.emplace(color, std::move(variants));
            Log(L"[FLAME] RGB flame queues initialized rgb=0x%06X\n", color & 0xFFFFFF);
            return result;
        }

        static void ControlRgbFlames(bool primary)
        {
            for (const auto& entry : g_RgbFlameVariants)
                for (auto& manager : primary ? entry.second->primary : entry.second->secondary)
                    g_BzrFn_EngineFlameControl(manager.bytes);
        }

        static void SubmitRgbFlames(bool primary, void* camera)
        {
            for (const auto& entry : g_RgbFlameVariants)
            {
                auto* managers = primary ? entry.second->primary : entry.second->secondary;
                for (int i = 0; i < 3; ++i)
                {
                    const int shift = 16 - 8 * i;
                    const uint32_t channel = static_cast<uint32_t>(entry.first) & (0xFFu << shift);
                    struct TintScope
                    {
                        uint32_t previous = g_FlameSubmitRgb;
                        ~TintScope() { g_FlameSubmitRgb = previous; }
                    } scope;
                    g_FlameSubmitRgb = channel;
                    g_BzrFn_EngineFlameSubmit(managers[i].bytes, camera);
                }
            }
        }

        void ResetEngineFlameOdfColors()
        {
            g_EngineFlameOdfColors.clear();
            g_RgbFlameVariants.clear();
        }

        // The flame "texture handles" are sprite-table indices: the engine
        // numbers bzfont.st's 256 rows first, then spritea.st's rows. The table
        // is rebuilt from the active sheets at mission load, so a handle
        // resolved in an earlier mission can name a different sprite once a mod
        // sheet changes the row layout. Campaign Reimagined inserts 16
        // cr_fx_splash rows before exhaust_r.0, which moved NSDF's cached blue
        // handle (0x332) onto its exhaust_r.0 - orange flames on every NSDF
        // craft. Drop the handles at the mission seam; the first flame of the
        // new mission resolves them against that mission's sheets.
        void ResetEngineFlameTextureVariants()
        {
            g_EngineFlamePrimaryBlueTexture = 0;
            g_EngineFlamePrimaryRedTexture = 0;
            g_EngineFlamePrimaryGreenTexture = 0;
            g_EngineFlamePrimaryOrangeTexture = 0;
            g_EngineFlamePrimaryBlackDogTexture = 0;
            for (const char*& name : g_EngineFlameTextureNames)
                name = nullptr;
            g_EngineFlameVariantsInitialized = false;
            g_EngineFlameVariantsInitAttempted = false;
            g_EngineFlameSecondaryVariantsCloned = false;
            ResetEngineFlameOdfColors();
        }

        static int ResolveOdfEngineFlameColor(const char* odf)
        {
            if (!odf || !*odf)
                return EngineFlameColor::Unspecified;
            const auto cached = g_EngineFlameOdfColors.find(odf);
            if (cached != g_EngineFlameOdfColors.end())
                return cached->second;
            std::string text;
            const std::string filename = std::string(odf) + ".odf";
            int color = EngineFlameColor::Unspecified;
            if (OdfReadItemText(filename.c_str(), text))
            {
                color = EngineFlameColor::ReadOdf(text);
                if (color != EngineFlameColor::Unspecified)
                    Log(L"[FLAME] ODF '%hs' [HoverCraftClass] flameColor=%d\n", odf, color);
            }
            g_EngineFlameOdfColors.emplace(odf, color);
            return color;
        }

        void InitializeJetFlamesConfig()
        {
            if (g_JetFlamesConfigInitialized)
                return;
            g_JetFlamesConfigInitialized = true;

            bool enabled = ReadFactionVfxEnabled();

            if (EnvFlagEnabled("OPENSHIM_FACTION_JET_FLAMES") ||
                EnvFlagEnabled("BZR_FACTION_JET_FLAMES"))
                enabled = true;
            else if (EnvFlagEnabled("OPENSHIM_DISABLE_FACTION_JET_FLAMES") ||
                     EnvFlagEnabled("BZR_DISABLE_FACTION_JET_FLAMES"))
                enabled = false;

            g_JetFlamesEnabled = enabled;
            Log(L"[FLAME] Faction jet flames %hs (a=blue s=orange c=green b=blood-red; EXU > HoverCraft flameColor > faction)\n",
                enabled ? "enabled" : "disabled");
        }

        static bool ShouldTraceJetFlames()
        {
            static int s_cached = -1;
            if (s_cached < 0)
            {
                s_cached =
                    (EnvFlagEnabled("OPENSHIM_TRACE_JET_FLAMES") ||
                     EnvFlagEnabled("BZR_TRACE_JET_FLAMES")) ? 1 : 0;
            }
            return s_cached != 0;
        }

        // Every early return below leaves the craft on the stock manager, which
        // is indistinguishable from a working feature that picked the default
        // color. Name the reason so a "still blue" report costs one log line
        // instead of a round of guessing.
        static void TraceJetFlameBail(const wchar_t* reason, void* craftPtr)
        {
            if (!ShouldTraceJetFlames())
                return;
            static int s_bailBudget = 12;
            if (s_bailBudget <= 0)
                return;
            --s_bailBudget;
            char odf[16] = {};
            TryGetCraftOdfName(craftPtr, odf, sizeof(odf));
            Log(L"[FLAME] route bail reason=%ls craft=0x%p odf='%hs' getTeamNumFn=0x%p\n",
                reason, craftPtr, odf[0] ? odf : "<none>",
                reinterpret_cast<void*>(g_BzrFn_GetTeamNum));
        }

        // What SelectEngineFlameManager decided, for the [FLAME-CHECK]
        // assertion; `valid` stays false on every early bail.
        struct EngineFlameRoute
        {
            bool valid = false;
            int exuColor = 0;
            int odfColor = EngineFlameColor::Unspecified;
            int color = 0;
            char faction = 0;
            char odf[16] = {};
        };

        static void* SelectEngineFlameManager(void* originalManager, void* craftPtr, void* (&extra)[2],
            EngineFlameRoute& route)
        {
            if (!originalManager || !craftPtr)
            {
                TraceJetFlameBail(L"null-manager-or-craft", craftPtr);
                return originalManager;
            }

            if (originalManager != GetEngineFlamePrimary() && originalManager != GetEngineFlameSecondary())
            {
                TraceJetFlameBail(L"manager-not-primary-or-secondary", craftPtr);
                return originalManager;
            }

            if (g_IsSteamExe)
                ResolveEngineFlameRuntimeTargets();

            if (!g_BzrFn_GetTeamNum)
            {
                TraceJetFlameBail(L"getteamnum-unresolved", craftPtr);
                return originalManager;
            }

            const uint32_t handle = ResolveCraftHandle(craftPtr);
            if (handle == 0)
            {
                TraceJetFlameBail(L"craft-handle-zero", craftPtr);
                return originalManager;
            }

            const int team = g_BzrFn_GetTeamNum(static_cast<int>(handle));
            // EXU per-team color wins, then the explicit ODF choice (even stock
            // default), then the optional faction preference.
            const int exuColor = ResolveTeamEngineFlameColor(team);
            char odf[16] = {};
            const bool haveFaction = TryGetCraftOdfName(craftPtr, odf, sizeof(odf));
            for (char& c : odf)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            const char faction = odf[0];
            const int odfColor = exuColor == kEngineFlameColorDefault
                ? ResolveOdfEngineFlameColor(odf) : EngineFlameColor::Unspecified;
            int color = EngineFlameColor::Select(exuColor, odfColor, g_JetFlamesEnabled, faction);
            route.valid = true;
            route.exuColor = exuColor;
            route.odfColor = odfColor;
            route.color = color;
            route.faction = haveFaction ? faction : 0;
            strncpy_s(route.odf, odf, _TRUNCATE);

            // Diagnostics (opt-in via OPENSHIM_TRACE_JET_FLAMES): log the first
            // several routing decisions so a stock mission shows how the unit's
            // ODF name -> faction -> color -> texture resolved.
            if (ShouldTraceJetFlames())
            {
                // Diagnostics only, so none of this runs in normal play. Pull
                // the variants up first: the texture handles are the whole
                // point of the line below, and reading them before they are
                // initialised printed five zeroes that read as a texture bug.
                EnsureEngineFlameVariantsInitialized();

                // One line per distinct craft type. Budgeting by call count
                // instead spent all 24 entries on a single craft inside one
                // frame, and said nothing about the units under test.
                static char s_seenOdf[24][16] = {};
                static int s_seenCount = 0;
                bool alreadySeen = false;
                for (int i = 0; i < s_seenCount; ++i)
                {
                    if (strcmp(s_seenOdf[i], odf) == 0)
                    {
                        alreadySeen = true;
                        break;
                    }
                }

                if (!alreadySeen && s_seenCount < 24)
                {
                    strncpy_s(s_seenOdf[s_seenCount], odf, _TRUNCATE);
                    ++s_seenCount;
                    Log(L"[FLAME] route craft=0x%p handle=0x%08X team=%d odf='%hs' faction='%c' exuColor=%d odfColor=%d final=%d tex(b=0x%08X r=0x%08X g=0x%08X o=0x%08X bd=0x%08X)\n",
                        craftPtr, handle, team,
                        odf[0] ? odf : "<none>",
                        haveFaction && faction ? faction : '?',
                        exuColor, odfColor, color,
                        static_cast<uint32_t>(g_EngineFlamePrimaryBlueTexture),
                        static_cast<uint32_t>(g_EngineFlamePrimaryRedTexture),
                        static_cast<uint32_t>(g_EngineFlamePrimaryGreenTexture),
                        static_cast<uint32_t>(g_EngineFlamePrimaryOrangeTexture),
                        static_cast<uint32_t>(g_EngineFlamePrimaryBlackDogTexture));
                }
            }

            if (color == kEngineFlameColorDefault)
                return originalManager;

            // No mod-supplied orange/blood-red sprite: draw those factions as an RGB
            // tint over the stock sprites instead of falling back to the stock blue.
            if (color == kEngineFlameColorOrange || color == kEngineFlameColorBlackDog)
            {
                EnsureEngineFlameVariantsInitialized();
                ValidateEngineFlameTexture(color);
                const int dedicated = color == kEngineFlameColorOrange
                    ? g_EngineFlamePrimaryOrangeTexture : g_EngineFlamePrimaryBlackDogTexture;
                if (dedicated == 0)
                {
                    color = EngineFlameColor::FallbackRgb(color);
                    route.color = color;
                }
            }

            if (EngineFlameColor::IsRgb(color))
            {
                if (auto* variants = GetRgbFlameVariants(color))
                {
                    // The channel queues draw with the red/green/blue handles.
                    for (int channel : {kEngineFlameColorRed, kEngineFlameColorGreen, kEngineFlameColorBlue})
                        ValidateEngineFlameTexture(channel);
                    if (!g_EngineFlamePrimaryRedTexture || !g_EngineFlamePrimaryGreenTexture ||
                        !g_EngineFlamePrimaryBlueTexture)
                        return originalManager;
                    auto* managers = originalManager == GetEngineFlamePrimary()
                        ? variants->primary : variants->secondary;
                    extra[0] = managers[1].bytes;
                    extra[1] = managers[2].bytes;
                    return managers[0].bytes;
                }
                return originalManager;
            }

            EnsureEngineFlameVariantsInitialized();
            ValidateEngineFlameTexture(color);

            if (color == kEngineFlameColorBlue && g_EngineFlamePrimaryBlueTexture != 0)
            {
                return (originalManager == GetEngineFlamePrimary())
                    ? static_cast<void*>(g_EngineFlamePrimaryBlue)
                    : static_cast<void*>(g_EngineFlameSecondaryBlue);
            }

            if (color == kEngineFlameColorRed && g_EngineFlamePrimaryRedTexture != 0)
            {
                return (originalManager == GetEngineFlamePrimary())
                    ? static_cast<void*>(g_EngineFlamePrimaryRed)
                    : static_cast<void*>(g_EngineFlameSecondaryRed);
            }

            if (color == kEngineFlameColorGreen && g_EngineFlamePrimaryGreenTexture != 0)
            {
                return (originalManager == GetEngineFlamePrimary())
                    ? static_cast<void*>(g_EngineFlamePrimaryGreen)
                    : static_cast<void*>(g_EngineFlameSecondaryGreen);
            }

            if (color == kEngineFlameColorOrange && g_EngineFlamePrimaryOrangeTexture != 0)
            {
                return (originalManager == GetEngineFlamePrimary())
                    ? static_cast<void*>(g_EngineFlamePrimaryOrange)
                    : static_cast<void*>(g_EngineFlameSecondaryOrange);
            }

            if (color == kEngineFlameColorBlackDog && g_EngineFlamePrimaryBlackDogTexture != 0)
            {
                return (originalManager == GetEngineFlamePrimary())
                    ? static_cast<void*>(g_EngineFlamePrimaryBlackDog)
                    : static_cast<void*>(g_EngineFlameSecondaryBlackDog);
            }

            return originalManager;
        }

        // ---- [FLAME-CHECK] assertion (mode stress / OPENSHIM_ASSERT_JET_FLAMES) ----
        // Once per ODF per mission, compare the sprite the routed manager
        // actually draws (its texture handle read back from the manager, named
        // from the engine's live sprite table) with the first flame candidate
        // present in that table now. A colour-id check alone passed #1124,
        // where a stale handle named exhaust_r.0. Off: nothing below runs.
        static bool ShouldAssertJetFlames()
        {
            static int s_cached = -1;
            if (s_cached < 0)
            {
                char plan[8] = {};
                const DWORD planLength =
                    GetEnvironmentVariableA("OPENSHIM_MODE_STRESS_PLAN", plan, sizeof(plan));
                s_cached = (planLength > 0 || EnvFlagEnabled("OPENSHIM_ASSERT_JET_FLAMES")) ? 1 : 0;
            }
            return s_cached != 0;
        }

        constexpr int kFlameCheckMaxPerMission = 24;
        static char s_FlameCheckSeenOdf[kFlameCheckMaxPerMission][16] = {};
        static int s_FlameCheckSeenCount = 0;

        void ResetEngineFlameRouteChecks()
        {
            s_FlameCheckSeenCount = 0;
        }

        static bool TryReadManagerTextureHandle(const void* manager, int& out)
        {
            out = 0;
            if (!manager)
                return false;
            __try
            {
                out = *reinterpret_cast<const int*>(
                    reinterpret_cast<const uint8_t*>(manager) + kEngineFlameFlameTextureOffset);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Live name of sprite `handle`: HudSpriteNameTable + handle*0x20,
        // bounded by HudSpriteNameCount. These are the table and count
        // EngineFlame::ResolveTexture (0x0068BED0) walks: its body reads the
        // count from 0x00920F00 and indexes 0x00920F08 + index*0x20.
        static bool TryReadLiveSpriteName(int handle, char (&out)[33], bool& outInRange)
        {
            out[0] = '\0';
            outInRange = false;
            const uint32_t countAddress = HookEngine::EngineAddress("HudSpriteNameCount");
            const uint32_t tableAddress = HookEngine::EngineAddress("HudSpriteNameTable");
            if (!countAddress || !tableAddress)
                return false;
            __try
            {
                const uint32_t count = *reinterpret_cast<const uint32_t*>(countAddress);
                if (count == 0 || count > 4096)
                    return false;
                if (handle <= 0 || static_cast<uint32_t>(handle) >= count)
                    return true;
                std::memcpy(out, reinterpret_cast<const char*>(tableAddress) + handle * 0x20, 0x20);
                out[32] = '\0';
                outInRange = true;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                out[0] = '\0';
                return false;
            }
        }

        static int QuietResolveSpriteHandle(const char* name)
        {
            BzrString textureName = {};
            BzrStringInitEmpty(&textureName);
            BzrStringAssign(&textureName, name, std::strlen(name));
            const int handle = g_BzrFn_EngineFlameResolveTexture(&textureName);
            BzrStringFree(&textureName);
            return handle;
        }

        static int* GetEngineFlameTextureSlot(int color, unsigned char*& primary, unsigned char*& secondary,
            const wchar_t*& name)
        {
            switch (color)
            {
            case kEngineFlameColorBlue:
                primary = g_EngineFlamePrimaryBlue; secondary = g_EngineFlameSecondaryBlue; name = L"blue";
                return &g_EngineFlamePrimaryBlueTexture;
            case kEngineFlameColorRed:
                primary = g_EngineFlamePrimaryRed; secondary = g_EngineFlameSecondaryRed; name = L"red";
                return &g_EngineFlamePrimaryRedTexture;
            case kEngineFlameColorGreen:
                primary = g_EngineFlamePrimaryGreen; secondary = g_EngineFlameSecondaryGreen; name = L"green";
                return &g_EngineFlamePrimaryGreenTexture;
            case kEngineFlameColorOrange:
                primary = g_EngineFlamePrimaryOrange; secondary = g_EngineFlameSecondaryOrange; name = L"orange";
                return &g_EngineFlamePrimaryOrangeTexture;
            case kEngineFlameColorBlackDog:
                primary = g_EngineFlamePrimaryBlackDog; secondary = g_EngineFlameSecondaryBlackDog;
                name = L"Black Dog blood-red";
                return &g_EngineFlamePrimaryBlackDogTexture;
            }
            return nullptr;
        }

        // Validate-on-use behind the mission-seam reset (#1124): at most once
        // per flame frame per colour, check the cached handle still names the
        // sprite it was resolved from. A stale handle is re-resolved; with no
        // candidate (or one the table still names differently) the colour goes
        // to the stock manager until the next ResetEngineFlameTextureVariants.
        static void ValidateEngineFlameTexture(int color)
        {
            unsigned char* primary = nullptr;
            unsigned char* secondary = nullptr;
            const wchar_t* colorName = nullptr;
            int* texture = GetEngineFlameTextureSlot(color, primary, secondary, colorName);
            if (!texture || *texture == 0 || !g_EngineFlameTextureNames[color] ||
                g_EngineFlameTextureCheckedFrame[color] == g_EngineFlameFrameSerial ||
                !g_BzrFn_EngineFlameResolveTexture)
                return;
            g_EngineFlameTextureCheckedFrame[color] = g_EngineFlameFrameSerial;

            char live[33] = {};
            bool inRange = false;
            if (!TryReadLiveSpriteName(*texture, live, inRange))
            {
                if (!g_LoggedEngineFlameTableUnreadable)
                {
                    Log(L"[FLAME] Sprite table unreadable; keeping cached engine flame handles unvalidated\n");
                    g_LoggedEngineFlameTableUnreadable = true;
                }
                return;
            }
            const char* recorded = g_EngineFlameTextureNames[color];
            if (!EngineFlameColor::FlameHandleStale(true, inRange ? live : nullptr, recorded))
                return;

            size_t count = 0;
            const char* const* candidates = EngineFlameColor::CandidateNames(color, count);
            int handle = 0;
            const char* name = nullptr;
            for (size_t i = 0; i < count && handle == 0; ++i)
            {
                handle = QuietResolveSpriteHandle(candidates[i]);
                name = candidates[i];
            }
            // A fresh handle the table still names differently would flap
            // every frame; treat it like no candidate.
            char resolved[33] = {};
            bool resolvedInRange = false;
            if (handle != 0 && EngineFlameColor::FlameHandleStale(
                    TryReadLiveSpriteName(handle, resolved, resolvedInRange),
                    resolvedInRange ? resolved : nullptr, name))
                handle = 0;

            if (handle != 0)
                Log(L"[FLAME] Stale %ls handle 0x%08X named '%hs' expected '%hs' -> re-resolved 0x%08X\n",
                    colorName, static_cast<uint32_t>(*texture), inRange ? live : "<out-of-range>", recorded,
                    static_cast<uint32_t>(handle));
            else
                Log(L"[FLAME] Stale %ls handle 0x%08X named '%hs' expected '%hs' -> stock\n",
                    colorName, static_cast<uint32_t>(*texture), inRange ? live : "<out-of-range>", recorded);

            *texture = handle;
            g_EngineFlameTextureNames[color] = handle != 0 ? name : nullptr;
            if (handle == 0)
                return;
            SetEngineFlameTexture(primary, handle);
            SetEngineFlameTexture(secondary, handle);
            const int channel = color == kEngineFlameColorRed ? 0
                : color == kEngineFlameColorGreen ? 1
                : color == kEngineFlameColorBlue ? 2 : -1;
            if (channel >= 0)
                for (const auto& entry : g_RgbFlameVariants)
                {
                    SetEngineFlameTexture(entry.second->primary[channel].bytes, handle);
                    SetEngineFlameTexture(entry.second->secondary[channel].bytes, handle);
                }
        }

        static void CheckEngineFlameRoute(const EngineFlameRoute& route, void* originalManager,
            void* selectedManager)
        {
            if (!route.valid || !ShouldAssertJetFlames())
                return;
            for (int i = 0; i < s_FlameCheckSeenCount; ++i)
                if (strcmp(s_FlameCheckSeenOdf[i], route.odf) == 0)
                    return;
            if (s_FlameCheckSeenCount >= kFlameCheckMaxPerMission)
                return;
            strncpy_s(s_FlameCheckSeenOdf[s_FlameCheckSeenCount], route.odf, _TRUNCATE);
            ++s_FlameCheckSeenCount;

            const char* odfText = route.odf[0] ? route.odf : "<none>";
            const char factionText = route.faction ? route.faction : '?';
            int handle = 0;
            char sprite[33] = {};
            bool inRange = false;
            const char* unavailable = nullptr;
            if (!g_BzrFn_EngineFlameResolveTexture)
                unavailable = "resolve-texture-unbound";
            else if (!TryReadManagerTextureHandle(selectedManager, handle))
                unavailable = "manager-unreadable";
            else if (!TryReadLiveSpriteName(handle, sprite, inRange))
                unavailable = "sprite-table-unbound-or-unreadable";
            if (unavailable)
            {
                Log(L"[FLAME-CHECK] unavailable odf=%hs faction=%c final=%d reason=%hs result=FAIL\n",
                    odfText, factionText, route.color, unavailable);
                return;
            }

            EngineFlameColor::FlameCheck check;
            check.finalColor = route.color;
            check.exuColor = route.exuColor;
            check.odfColor = route.odfColor;
            check.factionEnabled = g_JetFlamesEnabled;
            check.faction = route.faction;
            check.usedStockManager = selectedManager == originalManager;
            check.sprite = inRange ? sprite : nullptr;
            if (route.color != kEngineFlameColorDefault)
            {
                size_t count = 0;
                const char* const* candidates = EngineFlameColor::CandidateNames(route.color, count);
                for (size_t i = 0; i < count && !check.expected; ++i)
                    if (QuietResolveSpriteHandle(candidates[i]) != 0)
                        check.expected = candidates[i];
            }
            const bool ok = EngineFlameColor::FlameCheckPasses(check);
            Log(L"[FLAME-CHECK] odf=%hs faction=%c final=%d handle=0x%08X sprite=%hs expected=%hs result=%hs\n",
                odfText, factionText, route.color, static_cast<uint32_t>(handle),
                inRange ? sprite : "<out-of-range>",
                check.expected ? check.expected : "stock",
                ok ? "ok" : "FAIL");
        }
    }

    using namespace Hooks;

    void __cdecl EngineFlameHoverCraftEmitHook(
        void* managerPtr,
        const void* transform,
        uint32_t scaleBits,
        void* craftPtr)
    {
        if (ShouldTraceJetFlames())
        {
            static bool s_loggedEmit = false;
            if (!s_loggedEmit)
            {
                s_loggedEmit = true;
                Log(L"[FLAME] Emit hook invoked manager=0x%p transform=0x%p craft=0x%p addFlameFn=0x%p\n",
                    managerPtr, transform, craftPtr,
                    reinterpret_cast<void*>(g_BzrFn_EngineFlameAddFlame));
            }
        }

        if (g_IsSteamExe)
            ResolveEngineFlameRuntimeTargets();

        if (!g_BzrFn_EngineFlameAddFlame || !managerPtr || !transform)
            return;

        // Interactive fog wakes: a hovercraft under power is exactly the emitter
        // that should carve ground fog. This only records a position -- the
        // simulation is advanced on its own cadence -- so it is safe here even
        // though this hook can run more than once per simulation step.
        if (craftPtr && FogWakeFeatureEnabled())
        {
            float craftPosition[3] = { 0.0f, 0.0f, 0.0f };
            if (TryGetGameObjectWorldPosition(craftPtr, craftPosition))
                FogWakeObserveEmitter(craftPtr, craftPosition[0], craftPosition[2]);
        }

        ObserveEngineFlameManager(managerPtr);
        EnsureEngineFlameVtableHooksInstalled(managerPtr);

        const float scale = *reinterpret_cast<const float*>(&scaleBits);
        void* extra[2] = {};
        EngineFlameRoute route;
        void* selectedManager = SelectEngineFlameManager(managerPtr, craftPtr, extra, route);
        CheckEngineFlameRoute(route, managerPtr, selectedManager);
        g_BzrFn_EngineFlameAddFlame(selectedManager, transform, scale);
        for (void* manager : extra)
            if (manager)
                g_BzrFn_EngineFlameAddFlame(manager, transform, scale);
    }

    void __fastcall EngineFlameControlHook(void* thisPtr, void* /*edx*/)
    {
        if (!g_BzrFn_EngineFlameControl || !thisPtr)
            return;

        EnsureEngineFlameVariantsInitialized();
        g_BzrFn_EngineFlameControl(thisPtr);
        // Control rewinds the primary's flame queue once per frame, so this
        // serial is the frame gate for ValidateEngineFlameTexture.
        if (thisPtr == GetEngineFlamePrimary())
            ++g_EngineFlameFrameSerial;

        if (thisPtr == GetEngineFlamePrimary())
        {
            ControlRgbFlames(true);
            if (g_EngineFlamePrimaryBlueTexture != 0)
                g_BzrFn_EngineFlameControl(g_EngineFlamePrimaryBlue);
            if (g_EngineFlamePrimaryRedTexture != 0)
                g_BzrFn_EngineFlameControl(g_EngineFlamePrimaryRed);
            if (g_EngineFlamePrimaryGreenTexture != 0)
                g_BzrFn_EngineFlameControl(g_EngineFlamePrimaryGreen);
            if (g_EngineFlamePrimaryOrangeTexture != 0)
                g_BzrFn_EngineFlameControl(g_EngineFlamePrimaryOrange);
            if (g_EngineFlamePrimaryBlackDogTexture != 0)
                g_BzrFn_EngineFlameControl(g_EngineFlamePrimaryBlackDog);
            return;
        }

        if (thisPtr == GetEngineFlameSecondary() && g_EngineFlameSecondaryVariantsCloned)
        {
            ControlRgbFlames(false);
            if (g_EngineFlamePrimaryBlueTexture != 0)
                g_BzrFn_EngineFlameControl(g_EngineFlameSecondaryBlue);
            if (g_EngineFlamePrimaryRedTexture != 0)
                g_BzrFn_EngineFlameControl(g_EngineFlameSecondaryRed);
            if (g_EngineFlamePrimaryGreenTexture != 0)
                g_BzrFn_EngineFlameControl(g_EngineFlameSecondaryGreen);
            if (g_EngineFlamePrimaryOrangeTexture != 0)
                g_BzrFn_EngineFlameControl(g_EngineFlameSecondaryOrange);
            if (g_EngineFlamePrimaryBlackDogTexture != 0)
                g_BzrFn_EngineFlameControl(g_EngineFlameSecondaryBlackDog);
        }
    }

    void __fastcall EngineFlameSubmitHook(void* thisPtr, void* /*edx*/, void* camera)
    {
        if (!g_BzrFn_EngineFlameSubmit || !thisPtr)
            return;
        // A render-queue callback: chunk mesh proxies driven from here only
        // request their scene objects once the drain is installed.
        const RenderQueueHookScope renderQueueScope;

        EnsureEngineFlameVariantsInitialized();
        g_BzrFn_EngineFlameSubmit(thisPtr, camera);
        if (!ChunkWorldQueueDriverIsActive())
            TickChunkProxyDebug(camera, true);

        if (thisPtr == GetEngineFlamePrimary())
        {
            SubmitRgbFlames(true, camera);
            if (g_EngineFlamePrimaryBlueTexture != 0)
                g_BzrFn_EngineFlameSubmit(g_EngineFlamePrimaryBlue, camera);
            if (g_EngineFlamePrimaryRedTexture != 0)
                g_BzrFn_EngineFlameSubmit(g_EngineFlamePrimaryRed, camera);
            if (g_EngineFlamePrimaryGreenTexture != 0)
                g_BzrFn_EngineFlameSubmit(g_EngineFlamePrimaryGreen, camera);
            if (g_EngineFlamePrimaryOrangeTexture != 0)
                g_BzrFn_EngineFlameSubmit(g_EngineFlamePrimaryOrange, camera);
            if (g_EngineFlamePrimaryBlackDogTexture != 0)
                g_BzrFn_EngineFlameSubmit(g_EngineFlamePrimaryBlackDog, camera);
            return;
        }

        if (thisPtr == GetEngineFlameSecondary() && g_EngineFlameSecondaryVariantsCloned)
        {
            SubmitRgbFlames(false, camera);
            if (g_EngineFlamePrimaryBlueTexture != 0)
                g_BzrFn_EngineFlameSubmit(g_EngineFlameSecondaryBlue, camera);
            if (g_EngineFlamePrimaryRedTexture != 0)
                g_BzrFn_EngineFlameSubmit(g_EngineFlameSecondaryRed, camera);
            if (g_EngineFlamePrimaryGreenTexture != 0)
                g_BzrFn_EngineFlameSubmit(g_EngineFlameSecondaryGreen, camera);
            if (g_EngineFlamePrimaryOrangeTexture != 0)
                g_BzrFn_EngineFlameSubmit(g_EngineFlameSecondaryOrange, camera);
            if (g_EngineFlamePrimaryBlackDogTexture != 0)
                g_BzrFn_EngineFlameSubmit(g_EngineFlameSecondaryBlackDog, camera);
        }
    }
}
