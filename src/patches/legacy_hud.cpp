// legacy_hud.cpp
// BZR Open Shim - Legacy 1.5 HUD (Display tier): with [Display] LegacyHud on,
// the hull/ammo/weapon status display and the cockpit radar backdrop are drawn
// with BZ 1.5's art and layout in place of Redux's. Text stays in the Redux
// HUD font, in 1.5's colours, like the legacy scrap/pilot gauge.
//
// Reverse-engineering notes: Docs/LEGACY_15_HUD_RE.md. Art: the osh_l15_*.png
// files from resources/ui/custom_widgets/mklegacy15hud.py, deployed to
// openshim\ui and drawn through sprite id 0 (full texture) with one cloned
// Ogre material each.
//
// Status display: StatusDisplay Render (vtable slot LegacyHudStatusRenderSlot)
// is replaced while the option is on. Its draw CALL sites belong to the HUD
// fade/palette patches, so this owns the slot instead and re-implements the
// only non-drawing side effects Render has: the two voice warning edges.
// Simulate still owns the smoothed hull/ammo ratios this reads.
//
// Radar: only the backdrop call inside the radar render is redirected; the
// grid, view cone, compass and contacts stay stock.

#include "bzr_hooks.h"
#include "contextual_hud.h"
#include "hud_palette.h"
#include "bzr_hooks_internal.h"
#include "hook_engine.h"
#include "intro_cockpit.h"
#include "legacy_hud_radar_retry.h"
#include "ogre_runtime.h"
#include "patcher.h"
#include "shell_screens.h"
#include "shim_log.h"

#include <Windows.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace BZROpenShim
{
    namespace Hooks
    {
        bool g_LegacyHudEnabled = false;

        namespace
        {
            // ---- Engine addresses (scripts/patches.json) ----
            struct Addresses
            {
                uint32_t statusSlot = 0, statusRender = 0;
                uint32_t getPlayer = 0, getCarrier = 0, getSelected = 0, getEnabled = 0;
                uint32_t getHardpoint = 0, getWeapon = 0, getAmmo = 0, getMaxAmmo = 0;
                uint32_t hullColor = 0, ammoWarning = 0, hullWarning = 0, betty = 0;
                uint32_t setColor = 0, spriteSubmit = 0, spriteZ = 0, pane = 0;
                uint32_t font = 0, fontDraw = 0, textMeasure = 0, uiScale = 0, fill = 0;
                uint32_t white = 0, green = 0, blue = 0, yellow = 0, grey = 0;
                uint32_t viewW = 0, viewH = 0, localize = 0;
                uint32_t radarCall = 0, radarBackdrop = 0, radarRadius = 0, radarCx = 0, radarCy = 0;
                uint32_t targetUnderlayCall = 0, targetRect = 0, targetCam = 0, altLayout = 0;
                uint32_t menuFrameCall = 0, menuHighlightCall = 0, menuBounds = 0, keySprite = 0;
                uint32_t keySites[11] = {};
                uint32_t numKeys = 0, spaceKey = 0, altKey = 0, tabKey = 0;
            } a;

            using FnCurrent = void*(__cdecl*)();
            using FnPointer = void*(__thiscall*)(void*);
            using FnValue = uint32_t(__thiscall*)(void*);
            using FnSlot = void*(__thiscall*)(void*, int);
            using FnRatio = float(__thiscall*)(void*);
            using FnColorOf = uint32_t(__cdecl*)(float);
            using FnBetty = void(__thiscall*)(void*, void*);
            using FnSetColor = void(__cdecl*)(uint32_t);
            using FnSubmit = void(__cdecl*)(void*, const char*, int, int, int, int, int, uint32_t, int);
            using FnFont = void(__cdecl*)(void*, void*, int, int, const char*);
            using FnMeasure = void(__cdecl*)(void*, const char*, float*, float*);
            using FnScale = uint64_t(__cdecl*)();
            using FnFill = void(__cdecl*)(void*, int, int, int, int, uint32_t, uint32_t);
            using FnLocalize = const char*(__cdecl*)(const char*, const char*);
            using FnRender = void(__thiscall*)(void*);
            using FnKeySprite = void(__cdecl*)(void*, int, int, int, uint32_t, float);

            // HudSpriteSubmit flags (Docs/LEGACY_15_HUD_RE.md section 3).
            constexpr uint32_t kTint = 5;              // colour from SetColor, own alpha
            constexpr uint32_t kRightAlign = 0x20000;
            constexpr uint32_t kCentreY = 0x40000;
            constexpr uint32_t kMirrorU = 0x100000;
            constexpr uint32_t kPaneClip = 0x200000;  // x/y pane-relative, clipped to the pane

            constexpr uint32_t kOpaqueWhite = 0xFFFFFFFFu;
            constexpr uint32_t kRowBacking = 0xFF000000u;
            constexpr float kPlateDepthStep = 0.001f;  // 1.5: plates one step behind
            constexpr float kRadarBackdropDepth = 0.04f;  // Redux's own backdrop step
            constexpr float kLowHull = 0.25f;

            std::atomic<int> g_bound{0};      // 0 untried, 1 ok, -1 failed
            bool g_slotInstalled = false;
            bool g_slotFailed = false;
            LegacyHudRadarBinder g_radarBinder;
            std::atomic<bool> g_statusFaultLogged{false}, g_radarFaultLogged{false};
            bool g_artReady = false;
            bool g_artBuiltOnce = false;
            bool g_artUnavailable = false;  // permanent (missing PNGs, API, or texture unit)
            bool g_bzfontMissingLogged = false;
            DWORD g_lastAliveCheckTick = 0;

            // ---- Art: one cloned material per shipped PNG ----
            enum Art { kStatusLeft, kStatusRight, kHullBar, kAmmoBar, kRadarLeft,
                       kWeaponAny, kWeaponC, kWeaponR, kWeaponM, kWeaponS,
                       kKeyAlt, kKeySpc, kKeyTab, kKey0, kArtCount = kKey0 + 10 };
            constexpr const char* kArtFiles[kArtCount] = {
                "osh_l15_status_left.png", "osh_l15_status_right.png", "osh_l15_hull_bar.png",
                "osh_l15_ammo_bar.png", "osh_l15_radar_left.png", "osh_l15_weapon_any.png",
                "osh_l15_weapon_c.png", "osh_l15_weapon_r.png", "osh_l15_weapon_m.png",
                "osh_l15_weapon_s.png", "osh_l15_key_alt.png", "osh_l15_key_spc.png", "osh_l15_key_tab.png",
                "osh_l15_key_0.png", "osh_l15_key_1.png", "osh_l15_key_2.png", "osh_l15_key_3.png",
                "osh_l15_key_4.png", "osh_l15_key_5.png", "osh_l15_key_6.png", "osh_l15_key_7.png",
                "osh_l15_key_8.png", "osh_l15_key_9.png",
            };
            // 1.5 pixel size of each sprite; the PNGs are supersampled.
            constexpr int kArtSize[kArtCount][2] = {
                {63, 84}, {53, 24}, {30, 57}, {13, 57}, {111, 112},
                {7, 7}, {7, 7}, {7, 7}, {7, 7}, {7, 7},
                {15, 9}, {23, 9}, {15, 9},
                {9, 9}, {9, 9}, {9, 9}, {9, 9}, {9, 9}, {9, 9}, {9, 9}, {9, 9}, {9, 9}, {9, 9},
            };
            std::string g_materials[kArtCount];

            struct Shared { void* rep = nullptr; void* info = nullptr; };
            static_assert(sizeof(Shared) == 8, "released Ogre SharedPtr ABI");
            using GetManager = void*(__cdecl*)();
            using ResourceExists = bool(__thiscall*)(void*, const std::string&);
            using GetMaterial = Shared*(__thiscall*)(void*, Shared*, const std::string&, const std::string&);
            using CloneMaterial = Shared*(__thiscall*)(const void*, Shared*, const std::string&, bool, const std::string&);
            using GetIndexed = void*(__thiscall*)(void*, unsigned short);
            using SetFrameTexture = void(__thiscall*)(void*, const std::string&, unsigned int);

            struct OgreMaterialApi
            {
                bool resolved = false;
                bool ok = false;
                GetManager manager = nullptr;
                ResourceExists resourceExists = nullptr;
                GetMaterial getByName = nullptr;
                CloneMaterial clone = nullptr;
                GetIndexed technique = nullptr;
                GetIndexed pass = nullptr;
                GetIndexed unit = nullptr;
                SetFrameTexture setFrame = nullptr;
                const std::string* autodetect = nullptr;
            } g_ogreApi;

            template <class T> T Export(const char* name)
            {
                return reinterpret_cast<T>(OgreRuntime::ResolveExport(name));
            }

            bool ResolveOgreMaterialApi()
            {
                if (g_ogreApi.resolved)
                    return g_ogreApi.ok;
                if (!OgreRuntime::IsLoaded())
                    return false;
                g_ogreApi.resolved = true;
                g_ogreApi.manager = Export<GetManager>("?getSingletonPtr@MaterialManager@Ogre@@SAPAV12@XZ");
                g_ogreApi.resourceExists = Export<ResourceExists>(
                    "?resourceExists@ResourceManager@Ogre@@UAE_NABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z");
                g_ogreApi.getByName = Export<GetMaterial>(
                    "?getByName@MaterialManager@Ogre@@QAE?AV?$SharedPtr@VMaterial@Ogre@@@2@ABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@0@Z");
                g_ogreApi.clone = Export<CloneMaterial>(
                    "?clone@Material@Ogre@@QBE?AV?$SharedPtr@VMaterial@Ogre@@@2@ABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@_N0@Z");
                g_ogreApi.technique = Export<GetIndexed>("?getTechnique@Material@Ogre@@QAEPAVTechnique@2@G@Z");
                g_ogreApi.pass = Export<GetIndexed>("?getPass@Technique@Ogre@@QAEPAVPass@2@G@Z");
                g_ogreApi.unit = Export<GetIndexed>("?getTextureUnitState@Pass@Ogre@@QAEPAVTextureUnitState@2@G@Z");
                g_ogreApi.setFrame = Export<SetFrameTexture>(
                    "?setFrameTextureName@TextureUnitState@Ogre@@QAEXABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@I@Z");
                g_ogreApi.autodetect = Export<const std::string*>(
                    "?AUTODETECT_RESOURCE_GROUP_NAME@ResourceGroupManager@Ogre@@2V?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@A");
                g_ogreApi.ok = g_ogreApi.manager && g_ogreApi.getByName && g_ogreApi.clone &&
                               g_ogreApi.technique && g_ogreApi.pass && g_ogreApi.unit &&
                               g_ogreApi.setFrame && g_ogreApi.autodetect;
                if (!g_ogreApi.ok)
                    Log(L"[LEGACYHUD] Ogre material API unavailable; legacy HUD art off\n");
                else if (!g_ogreApi.resourceExists)
                    Log(L"[LEGACYHUD] ResourceManager::resourceExists unavailable; Modable-reload recovery off\n");
                return g_ogreApi.ok;
            }

            // Clones the stock bzfont material (BZSprite/AlphaHUD: alpha blend,
            // bilinear) once per PNG in bzfont's own resource group (Modable),
            // so the clones inherit the active mission's UI shaders (stock or
            // mod). Because clearResourceGroup("Modable") destroys them on
            // campaign/mod transitions, ArtReady() checks resourceExists and
            // rebuilds them whenever Modable has been cleared.
            bool CreateArtMaterials(bool rebuild)
            {
                if (!OgreRuntime::IsLoaded())
                    return false;
                if (!rebuild)
                {
                    for (const char* file : kArtFiles)
                        if (!ShellScreens::IsTextureDeployed(file))
                        {
                            Log(L"[LEGACYHUD] %hs is not deployed; legacy HUD art unavailable\n", file);
                            g_artUnavailable = true;
                            return false;
                        }
                }
                if (!ResolveOgreMaterialApi())
                {
                    if (g_ogreApi.resolved)
                        g_artUnavailable = true;
                    return false;
                }
                try
                {
                    void* const materials = g_ogreApi.manager();
                    if (!materials)
                        return false;
                    Shared base;
                    g_ogreApi.getByName(materials, &base, std::string("bzfont"), *g_ogreApi.autodetect);
                    if (!base.rep)
                    {
                        if (!g_bzfontMissingLogged)
                        {
                            g_bzfontMissingLogged = true;
                            Log(L"[LEGACYHUD] base material bzfont missing; waiting for Modable\n");
                        }
                        return false;
                    }
                    for (int i = 0; i < kArtCount; ++i)
                    {
                        const std::string name = std::string("OpenShim/Legacy15/") + kArtFiles[i];
                        Shared material;
                        g_ogreApi.getByName(materials, &material, name, *g_ogreApi.autodetect);
                        if (!material.rep)
                        {
                            g_ogreApi.clone(base.rep, &material, name, false, std::string());
                            void* t = material.rep ? g_ogreApi.technique(material.rep, 0) : nullptr;
                            void* p = t ? g_ogreApi.pass(t, 0) : nullptr;
                            void* u = p ? g_ogreApi.unit(p, 0) : nullptr;
                            if (!u)
                            {
                                Log(L"[LEGACYHUD] material %hs has no texture unit; legacy HUD art off\n", name.c_str());
                                g_artUnavailable = true;
                                return false;
                            }
                            g_ogreApi.setFrame(u, std::string(kArtFiles[i]), 0);
                        }
                        g_materials[i] = name;
                    }
                }
                catch (...)
                {
                    Log(L"[LEGACYHUD] Ogre threw while building legacy HUD materials; art off\n");
                    g_artUnavailable = true;
                    return false;
                }
                g_artBuiltOnce = true;
                g_bzfontMissingLogged = false;
                g_lastAliveCheckTick = GetTickCount();
                Log(L"[LEGACYHUD] %d legacy 1.5 HUD materials %hs\n",
                    static_cast<int>(kArtCount), rebuild ? "rebuilt after Modable reload" : "ready");
                return true;
            }

            bool ArtMaterialsAlive()
            {
                if (!g_artReady || g_materials[0].empty() || !OgreRuntime::IsLoaded())
                    return false;
                if (!g_ogreApi.ok || !g_ogreApi.resourceExists)
                    return true;
                const DWORD now = GetTickCount();
                if (now == g_lastAliveCheckTick)
                    return true;
                g_lastAliveCheckTick = now;
                try
                {
                    void* const materials = g_ogreApi.manager();
                    return materials && g_ogreApi.resourceExists(materials, g_materials[0]);
                }
                catch (...)
                {
                    return false;
                }
            }

            bool ArtReady()
            {
                if (g_artUnavailable)
                    return false;
                if (g_artReady)
                {
                    if (ArtMaterialsAlive())
                        return true;
                    // clearResourceGroup("Modable") destroyed our clones; rebuild
                    // them against the newly parsed bzfont before the next draw.
                    g_artReady = CreateArtMaterials(true);
                    return g_artReady;
                }
                g_artReady = CreateArtMaterials(g_artBuiltOnce);
                return g_artReady;
            }

            bool Bind()
            {
                int state = g_bound.load(std::memory_order_acquire);
                if (state != 0)
                    return state > 0;
                const HookEngine::EngineRow rows[] = {
                    {"LegacyHudStatusRenderSlot", &a.statusSlot}, {"HudFadeMeterRender", &a.statusRender},
                    {"HudFadeGetPlayer", &a.getPlayer}, {"HudFadeGetCarrier", &a.getCarrier},
                    {"HudFadeGetSelected", &a.getSelected}, {"HudFadeGetLinkable", &a.getEnabled},
                    {"HudFadeGetWeapon", &a.getHardpoint}, {"HudFadeEquippedWeapon", &a.getWeapon},
                    {"HudFadeGetAmmo", &a.getAmmo}, {"HudFadeMaxAmmo", &a.getMaxAmmo},
                    {"HudPaletteHullColor", &a.hullColor}, {"LegacyHudAmmoWarning", &a.ammoWarning},
                    {"LegacyHudHullWarning", &a.hullWarning}, {"LegacyHudBettyVoice", &a.betty},
                    {"HudSetColor", &a.setColor}, {"HudSpriteSubmit", &a.spriteSubmit},
                    {"HudSpriteZ", &a.spriteZ}, {"HudPaneBuffer", &a.pane},
                    {"UiFontContext", &a.font}, {"HudFadeFont", &a.fontDraw},
                    {"CommandMenuTextMeasure", &a.textMeasure}, {"HudFeedbackScale", &a.uiScale},
                    {"HudFadeMeterFillRect", &a.fill},
                    {"HudColorWhite", &a.white}, {"HudColorGreen", &a.green}, {"HudColorBlue", &a.blue},
                    {"HudColorYellow", &a.yellow}, {"HudColorGrey", &a.grey},
                    {"HudViewportWidth", &a.viewW}, {"HudViewportHeight", &a.viewH},
                    {"UiLocalize", &a.localize},
                    {"LegacyHudTargetUnderlayCall", &a.targetUnderlayCall}, {"LegacyHudTargetViewRect", &a.targetRect},
                    {"LegacyHudTargetCam", &a.targetCam}, {"CommandMenuAltLayoutFlag", &a.altLayout},
                    {"LegacyHudMenuFrameCall", &a.menuFrameCall}, {"LegacyHudMenuHighlightCall", &a.menuHighlightCall},
                    {"CommandUiBoundsLeft", &a.menuBounds}, {"HudFeedbackSprite", &a.keySprite},
                    {"LegacyHudKeyCapCall0", &a.keySites[0]}, {"LegacyHudKeyCapCall1", &a.keySites[1]},
                    {"LegacyHudKeyCapCall2", &a.keySites[2]}, {"LegacyHudKeyCapCall3", &a.keySites[3]},
                    {"LegacyHudKeyCapCall4", &a.keySites[4]}, {"LegacyHudKeyCapCall5", &a.keySites[5]},
                    {"LegacyHudKeyCapCall6", &a.keySites[6]}, {"LegacyHudKeyCapCall7", &a.keySites[7]},
                    {"LegacyHudKeyCapCall8", &a.keySites[8]}, {"LegacyHudKeyCapCall9", &a.keySites[9]},
                    {"LegacyHudKeyCapCall10", &a.keySites[10]},
                    {"LegacyHudNumberKeys", &a.numKeys}, {"LegacyHudSpaceKey", &a.spaceKey},
                    {"LegacyHudAltKey", &a.altKey}, {"LegacyHudTabKey", &a.tabKey},
                };
                state = HookEngine::BindEngineRows("Legacy 1.5 HUD", rows) ? 1 : -1;
                g_bound.store(state, std::memory_order_release);
                return state > 0;
            }

            bool Active()
            {
                return g_LegacyHudEnabled && ArtReady();
            }

            // ---- Drawing helpers, all in screen pixels ----
            struct Frame
            {
                void* buffer = nullptr;
                void* font = nullptr;
                int w = 0, h = 0;
                float sx = 1.0f, sy = 1.0f;
                int X(double designFromRight) const { return w - static_cast<int>(std::lround(designFromRight * sx)); }
                int Y(double designFromBottom) const { return h - static_cast<int>(std::lround(designFromBottom * sy)); }
                int Sx(double design) const { return static_cast<int>(std::lround(design * sx)); }
                int Sy(double design) const { return static_cast<int>(std::lround(design * sy)); }
            };

            bool ReadFrame(Frame& f)
            {
                f.buffer = *reinterpret_cast<void**>(a.pane);
                f.font = *reinterpret_cast<void**>(a.font);
                f.w = *reinterpret_cast<const int*>(a.viewW);
                f.h = *reinterpret_cast<const int*>(a.viewH);
                const uint64_t scale = reinterpret_cast<FnScale>(a.uiScale)();
                const uint32_t xBits = static_cast<uint32_t>(scale), yBits = static_cast<uint32_t>(scale >> 32);
                std::memcpy(&f.sx, &xBits, sizeof(f.sx));
                std::memcpy(&f.sy, &yBits, sizeof(f.sy));
                return f.buffer && f.font && f.w > 0 && f.h > 0 && f.w <= 16384 && f.h <= 16384 &&
                       std::isfinite(f.sx) && std::isfinite(f.sy) && f.sx > 0.05f && f.sy > 0.05f &&
                       f.sx < 64.0f && f.sy < 64.0f;
            }

            void DrawArt(const Frame& f, Art art, int x, int y, int w, int h, uint32_t color, uint32_t flags)
            {
                reinterpret_cast<FnSetColor>(a.setColor)(color);
                reinterpret_cast<FnSubmit>(a.spriteSubmit)(f.buffer, g_materials[art].c_str(), 0, x, y, w, h,
                                                           flags | kTint, 0);
            }

            void DrawText(const Frame& f, int x, int y, uint32_t color, const char* text, bool rightAlign = false)
            {
                if (rightAlign)
                {
                    float tw = 0.0f, th = 0.0f;
                    reinterpret_cast<FnMeasure>(a.textMeasure)(f.font, text, &tw, &th);
                    x -= static_cast<int>(std::lround(tw));
                }
                *reinterpret_cast<uint32_t*>(f.font) = color;
                reinterpret_cast<FnFont>(a.fontDraw)(f.font, f.buffer, x, y, text);
            }

            const char* Localized(const char* key, const char* fallback)
            {
                const char* text = reinterpret_cast<FnLocalize>(a.localize)("names", key);
                return text && *text ? text : fallback;
            }

            // A bar 1.5-style: the pane is the bar box with its top lowered by
            // the empty share, and the full bar image is drawn pane-relative
            // shifted up by the same amount, so it fills bottom-up.
            void DrawBar(const Frame& f, Art art, int left, int top, int right, int bottom, float ratio,
                         uint32_t color)
            {
                if (!(ratio > 0.0f))
                    return;
                ratio = ratio > 1.0f ? 1.0f : ratio;
                int* pane = reinterpret_cast<int*>(static_cast<uint8_t*>(f.buffer) + 8);
                const int saved[4] = { pane[0], pane[1], pane[2], pane[3] };
                const int crop = static_cast<int>(std::lround((1.0f - ratio) * (bottom - top + 1)));
                pane[0] = left; pane[1] = top + crop; pane[2] = right; pane[3] = bottom;
                DrawArt(f, art, 0, -crop, right - left + 1, bottom - top + 1, color, kPaneClip);
                pane[0] = saved[0]; pane[1] = saved[1]; pane[2] = saved[2]; pane[3] = saved[3];
            }

            // ---- Status display ----
            struct StatusState
            {
                void* player = nullptr;
                uint32_t ammo = 0, maxAmmo = 0, selected = 0, enabled = 0, insufficient = 0;
                int selectedCost = 0;
                int cost[5] = {};
                int iconClass[5] = {};
                const char* name[5] = {};
            };

            // Everything Render reads, and the two warning edges it raises
            // (Docs/LEGACY_15_HUD_RE.md 5.1-5.3), exactly as stock.
            bool SampleStatus(uint8_t* self, StatusState& s)
            {
                s.player = reinterpret_cast<FnCurrent>(a.getPlayer)();
                if (!s.player)
                    return false;
                void* carrier = reinterpret_cast<FnPointer>(a.getCarrier)(s.player);
                s.ammo = reinterpret_cast<FnValue>(a.getAmmo)(s.player);
                s.maxAmmo = reinterpret_cast<FnValue>(a.getMaxAmmo)(s.player);
                if (carrier)
                {
                    s.selected = reinterpret_cast<FnValue>(a.getSelected)(carrier);
                    s.enabled = reinterpret_cast<FnValue>(a.getEnabled)(carrier);
                    for (int slot = 0; slot < 5; ++slot)
                    {
                        void* weapon = reinterpret_cast<FnSlot>(a.getWeapon)(carrier, slot);
                        void* hardpoint = reinterpret_cast<FnSlot>(a.getHardpoint)(carrier, slot);
                        if (weapon)
                        {
                            s.cost[slot] = *reinterpret_cast<const int*>(static_cast<uint8_t*>(weapon) + 0xB0);
                            const auto* weaponClass = *reinterpret_cast<const uint8_t* const*>(
                                static_cast<uint8_t*>(weapon) + 8);
                            if (weaponClass)
                                s.name[slot] = reinterpret_cast<FnLocalize>(a.localize)(
                                    "names", reinterpret_cast<const char*>(weaponClass + 0x38));
                        }
                        if (hardpoint)
                            s.iconClass[slot] = *reinterpret_cast<const int*>(
                                static_cast<uint8_t*>(hardpoint) + 0x84) - 0x46;
                        if (static_cast<int>(s.ammo) < s.cost[slot])
                            s.insufficient |= 1u << slot;
                        if (s.selected & (1u << slot))
                            s.selectedCost += s.cost[slot];
                    }
                }

                const bool depleted = s.insufficient != 0 && s.insufficient == s.enabled;
                void* const betty = reinterpret_cast<void*>(a.betty);
                if (!self[0x29] && depleted)
                    reinterpret_cast<FnBetty>(a.ammoWarning)(betty, s.player);
                self[0x29] = depleted ? 1 : 0;

                void* health = static_cast<uint8_t*>(s.player) + 0x18;
                const auto ratioSlot = (*reinterpret_cast<FnRatio* const*>(health))[0x1C / sizeof(void*)];
                const float ratio = ratioSlot(health);
                const bool low = kLowHull > ratio;
                if (!self[0x28] && low)
                    reinterpret_cast<FnBetty>(a.hullWarning)(betty, s.player);
                self[0x28] = low ? 1 : 0;
                return true;
            }

            // HUD fade and EXU ownership, as the stock per-site adapters apply
            // them: a claimed group is not drawn, the rest draw inside the
            // group's fade scope (the native sprite, fill and glyph colour
            // helpers apply its opacity). A fault skips the destructor, so
            // StatusRenderHook puts the opacity back itself.
            struct GroupScope
            {
                explicit GroupScope(ContextualHud::Group g) : previous(ContextualHud::BeginDraw(g)) {}
                ~GroupScope() { ContextualHud::EndDraw(previous); }
                float previous;
            };
            using ContextualHud::Group;
            bool Owned(Group g) { return ContextualHud::ExternallyOwned(g); }

            // BZ 1.5 StatusDisplay::Render layout, 1.5 pixels from the
            // bottom-right corner scaled by the Redux UI scale.
            void DrawStatus(uint8_t* self, const Frame& f, const StatusState& s)
            {
                const float hull = *reinterpret_cast<const float*>(self + 0x18);
                const float ammoRatio = *reinterpret_cast<const float*>(self + 0x24);
                const uint32_t white = *reinterpret_cast<const uint32_t*>(a.white);
                const uint32_t blue = *reinterpret_cast<const uint32_t*>(a.blue);
                float* const spriteZ = reinterpret_cast<float*>(a.spriteZ);
                const float savedZ = *spriteZ;

                const bool weapons = !Owned(Group::Weapons), hullOn = !Owned(Group::Hull), ammoOn = !Owned(Group::Ammo);
                if (weapons)
                    ContextualHud::NoteWeaponListRect(f.X(181 - 63), f.Y(93), f.Sx(53), f.Sy(84));
                if (!weapons && !hullOn && !ammoOn)
                    return;

                // Plates one step behind everything else; they follow the
                // weapon list's fade. They would cover the film dash's ball.
                if (!IntroCockpit::Showing())
                {
                    GroupScope scope(Group::Weapons);
                    *spriteZ = savedZ + kPlateDepthStep;
                    DrawArt(f, kStatusLeft, f.X(181), f.Y(93), f.Sx(63), f.Sy(84), kOpaqueWhite, 0);
                    DrawArt(f, kStatusRight, f.X(181 - 63), f.Y(93), f.Sx(53), f.Sy(24), kOpaqueWhite, 0);
                    if (weapons)
                        for (int i = 0; i < 5; ++i)
                            reinterpret_cast<FnFill>(a.fill)(f.buffer, f.X(117), f.Y(93 - 12 * i - 25),
                                                             f.X(16), f.Y(93 - 12 * i - 35), kRowBacking, 0);
                    *spriteZ = savedZ;
                }

                // Weapon rows: 1.5's yellow/white/green/grey by selected and
                // enabled-and-affordable.
                {
                GroupScope weaponScope(Group::Weapons);
                IntroCockpit::BeginWeaponList();
                for (int i = 0; weapons && i < 5; ++i)
                {
                    if (!s.name[i] && s.cost[i] == 0 && !(s.enabled & (1u << i)))
                        continue;
                    const bool selected = (s.selected & (1u << i)) != 0;
                    const bool ready = (s.enabled & (1u << i)) && !(s.insufficient & (1u << i));
                    const uint32_t color = *reinterpret_cast<const uint32_t*>(
                        selected ? (ready ? a.yellow : a.white) : (ready ? a.green : a.grey));
                    const int rowY = 93 - 12 * i;
                    const int icon = s.iconClass[i];
                    if (icon >= 0 && icon < 5)
                    {
                        int x = f.X(115), y = f.Y(rowY - 27);
                        IntroCockpit::PlaceWeaponRow(x, y);
                        DrawArt(f, static_cast<Art>(kWeaponAny + icon), x, y, f.Sx(7), f.Sy(7), color, 0);
                    }
                    if (s.name[i])
                    {
                        int x = f.X(104), y = f.Y(rowY - 26);
                        IntroCockpit::PlaceWeaponRow(x, y);
                        DrawText(f, x, y, color, s.name[i]);
                    }
                }

                // Hull: title right-aligned at X0+35 and the bar, both in the
                // hull colour.
                }
                if (hullOn)
                {
                    GroupScope scope(Group::Hull);
                    const uint32_t hullColor = HudPalette::HullColor(hull, reinterpret_cast<FnColorOf>(a.hullColor)(hull));
                    DrawText(f, f.X(181 - 35), f.Y(86), hullColor, Localized("Hull", "Hull"), true);
                    DrawBar(f, kHullBar, f.X(181 - 5), f.Y(76), f.X(181 - 35) - 1, f.Y(19) - 1, hull, hullColor);
                }
                if (!ammoOn)
                    return;

                // Ammo: blue title, untinted bar.
                GroupScope ammoScope(Group::Ammo);
                DrawText(f, f.X(181 - 42), f.Y(86), blue, Localized("Ammo", "Ammo"));
                DrawBar(f, kAmmoBar, f.X(181 - 42), f.Y(76), f.X(181 - 55) - 1, f.Y(19) - 1, ammoRatio,
                        kOpaqueWhite);

                if (s.selectedCost > 0)
                {
                    char count[16];
                    std::snprintf(count, sizeof(count), "%4ld", static_cast<long>(s.ammo) / s.selectedCost);
                    DrawText(f, f.X(116), f.Y(86), white, count);
                }

                // Cost marker: the share of the bar the selected shot uses.
                if (s.maxAmmo > 0)
                {
                    const float d = ammoRatio - static_cast<float>(s.selectedCost) / s.maxAmmo;
                    if (d > 0.0f)
                    {
                        const double y = 19.0 + d * 56.0;
                        const auto fill = reinterpret_cast<FnFill>(a.fill);
                        for (int k = 0; k < 3; ++k)
                            fill(f.buffer, f.X(181 - 50 - 2 * k), f.Y(y - k), f.X(181 - 55),
                                 f.Y(y - k - 1) - 1, white, 0);
                    }
                }
            }

            bool DrawStatusGuarded(void* self)
            {
                __try
                {
                    StatusState s;
                    Frame f;
                    if (SampleStatus(static_cast<uint8_t*>(self), s) && ReadFrame(f))
                        DrawStatus(static_cast<uint8_t*>(self), f, s);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
            }

            void __fastcall StatusRenderHook(void* self, void*)
            {
                if (!Active())
                {
                    reinterpret_cast<FnRender>(a.statusRender)(self);
                    return;
                }
                float* const spriteZ = reinterpret_cast<float*>(a.spriteZ);
                const float savedZ = *spriteZ;
                uint8_t* const buffer = *reinterpret_cast<uint8_t**>(a.pane);
                if (!buffer)
                {
                    StatusState s;
                    __try { SampleStatus(static_cast<uint8_t*>(self), s); }
                    __except (EXCEPTION_EXECUTE_HANDLER) {}
                    return;
                }
                int* const pane = reinterpret_cast<int*>(buffer + 8);
                int savedPane[4] = {};
                std::memcpy(savedPane, pane, sizeof(savedPane));
                const float savedOpacity = ContextualHud::CurrentDrawOpacity();
                if (!DrawStatusGuarded(self))
                {
                    ContextualHud::EndDraw(savedOpacity);
                    if (!g_statusFaultLogged.exchange(true))
                        Log(L"[LEGACYHUD] status display draw faulted; frames fall back to nothing drawn\n");
                    *spriteZ = savedZ;
                    std::memcpy(pane, savedPane, sizeof(savedPane));
                }
            }

            // ---- Radar backdrop ----
            // 1.5's hardware backdrop: radar_left ends at the centre, its
            // mirror starts one pixel left of it, both centred 10 px below the
            // centre. 1.5's radius was 110 px, so the art follows the live
            // Redux radius (which tracks UI scale and the Radar Size option).
            void DrawRadarBackdropGuarded(float* spriteZ, float savedZ);

            void __fastcall RadarBackdropHook(void* self, void*)
            {
                if (!Active())
                {
                    reinterpret_cast<FnRender>(a.radarBackdrop)(self);
                    return;
                }
                if (IntroCockpit::Showing())
                    return; // the film dash has its own dish
                float* const spriteZ = reinterpret_cast<float*>(a.spriteZ);
                const float savedZ = *spriteZ;
                DrawRadarBackdropGuarded(spriteZ, savedZ);
                *spriteZ = savedZ;
            }

            void DrawRadarBackdrop(float* spriteZ, float savedZ)
            {
                {
                    Frame f;
                    const int radius = *reinterpret_cast<const int*>(a.radarRadius);
                    if (!ReadFrame(f) || radius <= 0 || radius > 16384)
                        return;
                    const double k = radius / 110.0;
                    const int cx = *reinterpret_cast<const int*>(a.radarCx);
                    const int cy = *reinterpret_cast<const int*>(a.radarCy) + static_cast<int>(std::lround(10 * k));
                    const int w = static_cast<int>(std::lround(kArtSize[kRadarLeft][0] * k));
                    const int h = static_cast<int>(std::lround(kArtSize[kRadarLeft][1] * k));
                    *spriteZ = savedZ + kRadarBackdropDepth;
                    DrawArt(f, kRadarLeft, cx, cy, w, h, kOpaqueWhite, kRightAlign | kCentreY);
                    DrawArt(f, kRadarLeft, cx - 1, cy, static_cast<int>(std::lround(112 * k)), h, kOpaqueWhite,
                            kCentreY | kMirrorU);
                }
            }

            void DrawRadarBackdropGuarded(float* spriteZ, float savedZ)
            {
                __try { DrawRadarBackdrop(spriteZ, savedZ); }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    if (!g_radarFaultLogged.exchange(true))
                        Log(L"[LEGACYHUD] radar backdrop draw faulted\n");
                }
            }

            // ---- Target cam ----
            // 1.5 drew no art here: a 2 px black border round the view, which
            // sat 10 px in from the top-right (Docs/LEGACY_15_HUD_RE.md 6).
            constexpr uint8_t kTargetRectStock[4] = {0x2C, 0x14, 0x14, 0x0A};
            constexpr uint8_t kTargetRect15[4] = {0x0A, 0x0A, 0x0A, 0x0B};
            constexpr uint32_t kTargetRectOffsets[4] = {2, 9, 0x14, 0x28};
            bool g_targetRectPatched = false, g_targetRectFailed = false;
            using FnSubmitCall = void(__cdecl*)(void*, const char*, int, int, int, int, int, uint32_t, int);

            bool SetTargetRect(bool legacy)
            {
                HookEngine::CodePatchLock lock;
                const uint8_t* values = legacy ? kTargetRect15 : kTargetRectStock;
                bool ok = true;
                for (int i = 0; i < 4; ++i)
                    ok = WritePatchBytes(a.targetRect + kTargetRectOffsets[i], &values[i], 1) && ok;
                return ok;
            }

            void DrawTargetBorder(void* buffer)
            {
                const float* r = reinterpret_cast<const float*>(a.targetCam + 0x2C);
                const int x0 = static_cast<int>(r[0]), y0 = static_cast<int>(r[1]);
                const int x1 = static_cast<int>(r[2]), y1 = static_cast<int>(r[3]);
                if (x1 <= x0 || y1 <= y0)
                    return;
                const auto fill = reinterpret_cast<FnFill>(a.fill);
                fill(buffer, x0 - 2, y0 - 2, x1 + 1, y0 - 1, kRowBacking, 0);
                fill(buffer, x0 - 2, y0, x0 - 1, y1 - 1, kRowBacking, 0);
                fill(buffer, x1, y0, x1 + 1, y1 - 1, kRowBacking, 0);
                fill(buffer, x0 - 2, y1, x1 + 1, y1 + 1, kRowBacking, 0);
            }

            void __cdecl TargetUnderlayHook(void* buffer, const char* material, int id, int x, int y, int w, int h,
                                            uint32_t flags, int z)
            {
                if (Active() && !*reinterpret_cast<const uint8_t*>(a.altLayout))
                {
                    __try { DrawTargetBorder(buffer); return; }
                    __except (EXCEPTION_EXECUTE_HANDLER) {}
                }
                reinterpret_cast<FnSubmitCall>(a.spriteSubmit)(buffer, material, id, x, y, w, h, flags, z);
            }

            // ---- Command panel ----
            // 1.5: a one-third translucent black box round the rows, a solid
            // dark-grey bar on the selected row, white key caps (section 7).
            constexpr uint32_t kMenuBackdrop = 0x55000000u;
            constexpr uint32_t kMenuHighlight = 0xFF404040u;

            void __cdecl MenuFrameHook(void* buffer, const char* material, int id, int x, int y, int w, int h,
                                       uint32_t flags, int z)
            {
                if (Active())
                {
                    __try
                    {
                        const int* b = reinterpret_cast<const int*>(a.menuBounds);
                        Frame f;
                        if (ReadFrame(f) && b[2] > b[0] && b[3] > b[1])
                        {
                            reinterpret_cast<FnFill>(a.fill)(buffer, b[0] - f.Sx(2), b[1] - f.Sy(2), b[2] + f.Sx(2),
                                                             b[3] + f.Sy(2), kMenuBackdrop, 0);
                            return;
                        }
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER) {}
                }
                reinterpret_cast<FnSubmitCall>(a.spriteSubmit)(buffer, material, id, x, y, w, h, flags, z);
            }

            void __cdecl MenuHighlightHook(void* buffer, int x1, int y1, int x2, int y2, uint32_t color, uint32_t mode)
            {
                if (Active())
                {
                    color = kMenuHighlight;
                    mode = 0;
                }
                reinterpret_cast<FnFill>(a.fill)(buffer, x1, y1, x2, y2, color, mode);
            }

            // The key sprite ids are looked up at Init into {name, id} pairs;
            // match the drawn id back to its name.
            int KeyArt(int id)
            {
                if (id == 0)
                    return -1;
                auto match = [id](uint32_t pair) -> const char* {
                    const uint32_t* p = reinterpret_cast<const uint32_t*>(pair);
                    return static_cast<int>(p[1]) == id ? reinterpret_cast<const char*>(p[0]) : nullptr;
                };
                const char* name = nullptr;
                for (int i = 0; i < 10 && !name; ++i)
                    name = match(a.numKeys + 8 * i);
                if (!name) name = match(a.spaceKey);
                if (!name) name = match(a.altKey);
                if (!name) name = match(a.tabKey);
                if (!name || std::strncmp(name, "key_", 4) != 0)
                    return -1;
                const char* k = name + 4;
                if (k[0] >= '0' && k[0] <= '9' && !k[1]) return kKey0 + (k[0] - '0');
                if (!std::strcmp(k, "ALT")) return kKeyAlt;
                if (!std::strcmp(k, "SPC")) return kKeySpc;
                if (!std::strcmp(k, "TAB")) return kKeyTab;
                return -1;
            }

            bool DrawKeyCap(void* buffer, int id, int x, int y, uint32_t flags, float scale)
            {
                const int art = KeyArt(id);
                Frame f;
                if (art < 0 || !ReadFrame(f))
                    return false;
                const float k = scale > 0.0f ? scale : 1.0f;
                uint32_t* const tint = *reinterpret_cast<uint32_t* const*>(a.setColor + 7);
                const uint32_t saved = *tint;
                reinterpret_cast<FnSetColor>(a.setColor)(kOpaqueWhite);
                reinterpret_cast<FnSubmit>(a.spriteSubmit)(buffer, g_materials[art].c_str(), 0, x, y,
                                                           f.Sx(kArtSize[art][0] * k), f.Sy(kArtSize[art][1] * k),
                                                           (flags & ~7u) | kTint, 0);
                *tint = saved;
                return true;
            }

            void __cdecl KeyCapHook(void* buffer, int id, int x, int y, uint32_t flags, float scale)
            {
                if (Active())
                {
                    __try
                    {
                        if (DrawKeyCap(buffer, id, x, y, flags, scale))
                            return;
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER) {}
                }
                reinterpret_cast<FnKeySprite>(a.keySprite)(buffer, id, x, y, flags, scale);
            }

            bool g_panelInstalled = false, g_panelFailed = false;

            bool InstallPanelHooks()
            {
                bool ok = RedirectCallTarget(a.targetUnderlayCall, a.spriteSubmit,
                                             reinterpret_cast<uintptr_t>(TargetUnderlayHook));
                ok = RedirectCallTarget(a.menuFrameCall, a.spriteSubmit, reinterpret_cast<uintptr_t>(MenuFrameHook)) && ok;
                ok = RedirectCallTarget(a.menuHighlightCall, a.fill, reinterpret_cast<uintptr_t>(MenuHighlightHook)) && ok;
                for (uint32_t site : a.keySites)
                    ok = RedirectCallTarget(site, a.keySprite, reinterpret_cast<uintptr_t>(KeyCapHook)) && ok;
                return ok;
            }

            bool InstallStatusSlot()
            {
                HookEngine::CodePatchLock lock;
                uint32_t target = 0;
                SIZE_T read = 0;
                if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(a.statusSlot), &target, 4, &read) ||
                    read != 4 || target != a.statusRender)
                {
                    Log(L"[LEGACYHUD] status render slot is not stock (0x%08X); legacy status display stands down\n",
                        target);
                    return false;
                }
                const uint32_t hook = reinterpret_cast<uint32_t>(StatusRenderHook);
                return WritePatchBytes(a.statusSlot, reinterpret_cast<const uint8_t*>(&hook), 4);
            }
        }

        // Called from the scrap/pilot HUD refresh. Hooks go in the first time
        // the option is on and stay; each one forwards to stock while it is off.
        bool LegacyHudActive()
        {
            return g_LegacyHudEnabled && g_artReady;
        }

        void RefreshLegacyHud()
        {
            // The view rect is code bytes, not a forwarding hook: put stock back.
            if (g_targetRectPatched && !g_LegacyHudEnabled)
            {
                SetTargetRect(false);
                g_targetRectPatched = false;
            }
            if (!g_LegacyHudEnabled || !Bind() || !ArtReady())
                return;
            if (!g_targetRectPatched && !g_targetRectFailed)
            {
                g_targetRectPatched = SetTargetRect(true);
                g_targetRectFailed = !g_targetRectPatched;
                if (g_targetRectFailed)
                    SetTargetRect(false);  // undo any byte that did go in
                if (g_targetRectFailed)
                    Log(L"[LEGACYHUD] target cam view left at the Redux spot\n");
            }
            if (!g_panelInstalled && !g_panelFailed)
            {
                g_panelInstalled = InstallPanelHooks();
                g_panelFailed = !g_panelInstalled;
                Log(L"[LEGACYHUD] target cam and command panel art %hs\n",
                    g_panelInstalled ? "replaced" : "partly left stock");
            }
            if (!g_slotInstalled && !g_slotFailed)
            {
                g_slotInstalled = InstallStatusSlot();
                g_slotFailed = !g_slotInstalled;
                Log(L"[LEGACYHUD] status display %hs\n", g_slotInstalled ? "replaced" : "left stock");
            }
            static std::atomic<bool> g_radarBindDone{false};
            if (!g_radarBindDone.load(std::memory_order_acquire))
            {
                LegacyHudRadarStepResult step = LegacyHudRadarStepResult::NoOp;
                const char* failedRow = nullptr;
                {
                    static std::mutex g_radarBindMutex;
                    std::lock_guard<std::mutex> lock(g_radarBindMutex);
                    if (!g_radarBinder.Installed() && !g_radarBinder.PermanentlyFailed())
                    {
                        step = g_radarBinder.TryBindAndInstall(
                            GetTickCount(),
                            [](const char* name, uint32_t& outAddr) {
                                switch (HookEngine::ResolveEngineAddress(name, outAddr))
                                {
                                case HookEngine::EngineAddressStatus::Bound:
                                case HookEngine::EngineAddressStatus::BoundData:
                                    return LegacyHudRadarRowStatus::Bound;
                                case HookEngine::EngineAddressStatus::Mismatch:
                                    return LegacyHudRadarRowStatus::Mismatch;
                                case HookEngine::EngineAddressStatus::Missing:
                                case HookEngine::EngineAddressStatus::Unreadable:
                                default:
                                    return LegacyHudRadarRowStatus::PermanentFailure;
                                }
                            },
                            [](const LegacyHudRadarAddresses& addrs) {
                                a.radarCall = addrs.radarCall;
                                a.radarBackdrop = addrs.radarBackdrop;
                                a.radarRadius = addrs.radarRadius;
                                a.radarCx = addrs.radarCx;
                                a.radarCy = addrs.radarCy;
                                if (RedirectCallTarget(a.radarCall, a.radarBackdrop,
                                                       reinterpret_cast<uintptr_t>(RadarBackdropHook)))
                                    return true;
                                a.radarCall = a.radarBackdrop = a.radarRadius = a.radarCx = a.radarCy = 0;
                                return false;
                            },
                            &failedRow);
                        if (g_radarBinder.Installed() || g_radarBinder.PermanentlyFailed())
                            g_radarBindDone.store(true, std::memory_order_release);
                    }
                }
                switch (step)
                {
                case LegacyHudRadarStepResult::Installed:
                    Log(L"[LEGACYHUD] radar backdrop replaced\n");
                    break;
                case LegacyHudRadarStepResult::DeferredFirstTime:
                    Log(L"[LEGACYHUD] radar backdrop deferred (%hs not stock); will retry\n",
                        failedRow ? failedRow : "unknown");
                    break;
                case LegacyHudRadarStepResult::PermanentFailure:
                    Log(L"[LEGACYHUD] radar backdrop left stock (%hs unavailable)\n",
                        failedRow ? failedRow : "unknown");
                    break;
                case LegacyHudRadarStepResult::NoOp:
                case LegacyHudRadarStepResult::DeferredAgain:
                default:
                    break;
                }
            }
        }
    }
}
