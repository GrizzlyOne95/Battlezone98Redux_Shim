#include "contextual_hud.h"
#include "hud_ownership_policy.h"
#include "hud_palette.h"
#include "intro_cockpit.h"
#include "native_hud_runtime.h"
#include "sprite_color_hook.h"
#include "BZROpenShim.h"
#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "game_state.h"
#include "patcher.h"
#include "shim_log.h"
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

namespace BZROpenShim::ContextualHud
{
    namespace
    {
        using namespace Hooks;
        using Color = uint32_t(__cdecl*)(uint32_t, uint32_t);
        using Text = void(__cdecl*)(void*, int, int, float*, float*, const char*, void*, uint32_t, int, int, int, int);
        using Font = void(__cdecl*)(void*, void*, int, int, const char*);
        using Sprite = void(__cdecl*)(void*, int, int, int, uint32_t, float);
        using SizedSprite = void(__cdecl*)(void*, void*, int, int, int, int, int, uint32_t, float);
        using Current = void*(__cdecl*)();
        using Value = uint32_t(__thiscall*)(void*);
        using Pointer = void*(__thiscall*)(void*);
        using Weapon = void*(__thiscall*)(void*, int);
        using Handle = int(__thiscall*)(void*);
        using CommandRender = void(__thiscall*)(void*);
        using Health = float(__thiscall*)(void*);
        using Fill = void(__cdecl*)(void*, int, int, int, int, uint32_t, uint32_t);
        using TeamRelation = bool(__thiscall*)(void*, int);
        constexpr size_t kSafeFrameGroups = static_cast<size_t>(Group::Commands);
        constexpr size_t kCommands = static_cast<size_t>(Group::Commands);

        SRWLOCK g_lock = SRWLOCK_INIT;
        Settings g_settings;
        State g_state;
        bool g_read = false;
        std::atomic<bool> g_ready{false}, g_resources{false}, g_commandsReady{false}, g_metersReady{false}, g_radarReady{false};
        // The slot wrapper is in (fade, EXU claim or post-draw callback);
        // g_commandsReady additionally means the command fade samples input.
        std::atomic<bool> g_commandSlotReady{false};
        // Same for the radar render slot: in for the fade or a post-draw callback.
        std::atomic<bool> g_radarSlotReady{false};
        std::atomic<RadarPostDraw> g_radarPostDraw{nullptr};
        // Up to kMaxCommandScopes consumers may register post-draw or render scopes.
        constexpr size_t kMaxCommandScopes = 4;
        std::atomic<CommandPanelPostDraw> g_commandPostDraw[kMaxCommandScopes] = {};
        std::atomic<CommandPanelBeforeRender> g_commandBefore[kMaxCommandScopes] = {};
        std::atomic<CommandPanelAfterRender> g_commandAfter[kMaxCommandScopes] = {};
        std::atomic<bool> g_keepCompass{false};
        std::atomic<uint32_t> g_externalOwner{0};
        std::atomic<uint32_t> g_dashOwner{0};
        std::atomic<float> g_opacity[kGroups] = {1,1,1,1,1,1,1};
        thread_local float g_drawOpacity = 1;
        uint64_t g_retry = 0;
        uint32_t g_color[2]{}, g_text = 0, g_font = 0, g_sprite = 0, g_sizedSprite = 0;
        uint32_t g_getTeam = 0, g_getPlayer = 0, g_values[4]{}, g_carrier = 0, g_selected = 0, g_linkable = 0, g_ammo = 0, g_weapon = 0;
        uint32_t g_sites[7]{};
        InlineDetour32 g_fillDetour{};
        Color g_originalFillColor = nullptr;
        uint32_t g_commandRender = 0, g_commandSlot = 0, g_commandBindings = 0;
        uint32_t g_commandInputs = 0, g_commandMouse = 0, g_commandRects = 0, g_commandAlt = 0;
        uintptr_t g_commandInstance = 0; // Identity only; never dereferenced after a draw.
        int g_commandBound = 0;
        uint32_t g_meterRender = 0, g_meterSites[6]{}, g_maxAmmo = 0, g_health = 0, g_maxHealth = 0, g_equipped = 0, g_fill = 0;
        uint32_t g_statusSlot = 0, g_viewW = 0, g_viewH = 0, g_uiScale = 0, g_meterBounds = 0;
        int g_meterBound = 0;
        int g_nativeHudBound = 0;
        std::atomic<bool> g_statusSlotReady{false}, g_nativeHudReady{false};
        std::atomic<StatusRenderOverride> g_statusRenderOverride{nullptr};
        struct NativeHudFrame
        {
            NativeHud::RenderPlan hullPlan;
            NativeHud::RenderPlan ammoPlan;
            bool active = false;
            bool hasHull = false;
            bool hasAmmo = false;
        };
        thread_local NativeHudFrame g_nativeHudFrame;
        constexpr size_t kRadar = static_cast<size_t>(Group::Radar);
        uint32_t g_radarRender = 0, g_radarSlot = 0, g_radarContactCall = 0, g_radarContactTime = 0, g_radarTime = 0;
        uint32_t g_radarRect = 0;
        uint32_t g_radarCompass = 0, g_radarDiamondCall = 0, g_radarDiamond = 0, g_radarTarget = 0, g_radarRange = 0;
        uint32_t g_radarCompact = 0, g_radarMode = 0, g_radarGroup = 0, g_radarUnit = 0, g_radarShow = 0, g_radarAlt = 0;
        uintptr_t g_radarInstance = 0; // Identity token only.
        uint64_t g_radarOwner = 0;
        int g_radarBound = 0;
        RadarContacts g_radarContacts;
        // Optional GameObject::EnemyP (HudPaletteEnemyTeam, scripts/patches.json);
        // without it the enemy-contact pin stands down alone.
        uint32_t g_enemyTeam = 0;
        struct RadarFrame
        {
            RadarContacts contacts;
            uint64_t owner = 0, value = 0;
            uint32_t player = 0, enemyTeams = 0;
            float time = 0;
            bool active = false, alert = false, enemy = false;
        };
        thread_local RadarFrame g_radarFrame;
        thread_local bool g_inRadar = false;
        thread_local float g_beforeRadarOpacity = 1;

        bool ReadRadarFrame(void* self, RadarFrame& frame, bool& interacting) noexcept
        {
            __try
            {
                if (!self || *reinterpret_cast<const uintptr_t*>(self) + 6*sizeof(uintptr_t) != g_radarSlot ||
                    *reinterpret_cast<const uint8_t*>(g_radarAlt) || !*reinterpret_cast<const int*>(g_radarShow)) return false;
                void* player = reinterpret_cast<Current>(g_getPlayer)();
                if (!player) return false;
                frame.player = static_cast<uint32_t>(reinterpret_cast<Handle>(g_GameObjectGetHandleAddr)(player));
                // Native relation per team, once per frame, on the player object.
                if (g_enemyTeam)
                    for (int team = 1; team < 16; ++team)
                        if (reinterpret_cast<TeamRelation>(g_enemyTeam)(player,team)) frame.enemyTeams |= 1u << team;
                void* target = reinterpret_cast<Pointer>(g_radarTarget)(player);
                const uint32_t handle = target ? static_cast<uint32_t>(reinterpret_cast<Handle>(g_GameObjectGetHandleAddr)(target)) : 0;
                const int compact = *reinterpret_cast<const int*>(g_radarCompact);
                const int mode = *reinterpret_cast<const int*>(g_radarMode);
                const int group = *reinterpret_cast<const int*>(g_radarGroup);
                const int unit = *reinterpret_cast<const int*>(g_radarUnit);
                if (compact < 0 || compact > 1 || mode < 2 || mode > 7 || group < -1 || group > 12 || unit < -1 || unit > 12) return false;
                const auto* range = static_cast<const uint8_t*>(reinterpret_cast<Pointer>(g_radarRange)(player));
                if (!range) return false;
                const float radius = *reinterpret_cast<const float*>(range);
                const float pulse = *reinterpret_cast<const float*>(range+4);
                const float ping = *reinterpret_cast<const float*>(static_cast<const uint8_t*>(self)+0x70);
                frame.time = reinterpret_cast<float(__cdecl*)()>(g_radarTime)();
                if (!std::isfinite(radius) || radius <= 0 || radius > 1000000 || !std::isfinite(pulse) ||
                    !std::isfinite(ping) || !std::isfinite(frame.time)) return false;
                uint32_t radiusBits = 0;
                std::memcpy(&radiusBits,&radius,sizeof(radius));
                frame.value = (static_cast<uint64_t>(handle)<<32) | radiusBits;
                for (int value : {compact,mode,group,unit}) frame.value = (frame.value ^ static_cast<uint32_t>(value))*1099511628211ull;
                interacting = mode > 2 || group >= 0 || unit >= 0 || ping > 0 || (range[8] && pulse > 0);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }
        void StartRadarFrame(void* self)
        {
            g_radarFrame = {};
            bool interacting = false;
            const bool readable = ReadRadarFrame(self,g_radarFrame,interacting);
            const uint64_t now = GetTickCount64();
            float opacity = 1;
            AcquireSRWLockExclusive(&g_lock);
            auto& activity = g_state.groups[kRadar];
            if (readable && g_settings.groups[kRadar].enabled && g_state.owner &&
                static_cast<uint32_t>(g_state.owner >> 32) == g_radarFrame.player)
            {
                const uintptr_t instance = reinterpret_cast<uintptr_t>(self);
                if (instance != g_radarInstance || g_radarOwner != g_state.owner)
                { activity = {}; g_radarContacts = {}; g_radarInstance = instance; g_radarOwner = g_state.owner; }
                g_radarFrame.owner = g_state.owner;
                g_radarFrame.active = true;
                g_radarFrame.contacts = g_radarContacts;
                g_radarFrame.contacts.Begin();
                activity.Observe(g_radarFrame.value,now,interacting);
                opacity = activity.Opacity(g_settings.groups[kRadar],now);
            }
            else { activity = {}; g_radarContacts = {}; g_radarInstance = 0; g_radarOwner = 0; }
            g_opacity[kRadar].store(opacity,std::memory_order_relaxed);
            ReleaseSRWLockExclusive(&g_lock);
        }
        void FinishRadarFrame()
        {
            if (!g_radarFrame.active) return;
            AcquireSRWLockExclusive(&g_lock);
            if (g_state.owner == g_radarFrame.owner && g_radarOwner == g_radarFrame.owner)
            {
                // Native visibility/range filtering precedes the observed CALL.
                // Commit after drawing: every layer uses the same opacity this
                // frame; a newly drawn contact reveals the whole next frame.
                auto& activity = g_state.groups[kRadar];
                const auto now = GetTickCount64();
                // A drawn enemy contact pins the radar solid until none remain.
                activity.Observe(g_radarFrame.value,now,g_radarFrame.alert || g_radarFrame.enemy ||
                    g_radarFrame.contacts.added || g_radarFrame.contacts.invalid);
                g_radarFrame.contacts.Commit();
                g_radarContacts = g_radarFrame.contacts;
                g_opacity[kRadar].store(activity.Opacity(g_settings.groups[kRadar],now),std::memory_order_relaxed);
            }
            ReleaseSRWLockExclusive(&g_lock);
        }
        float __fastcall RadarContactTime(void* object, void*)
        {
            const float result = reinterpret_cast<Health>(g_radarContactTime)(object);
            if (g_inRadar && g_radarFrame.active)
            {
                __try
                {
                    g_radarFrame.contacts.Observe(static_cast<uint32_t>(reinterpret_cast<Handle>(g_GameObjectGetHandleAddr)(object)));
                    // Conservatively retain alerts for any native-visible,
                    // recently damaged contact, without reading hidden teams.
                    if (std::isfinite(result) && result > 0 && result <= g_radarFrame.time && result+2 > g_radarFrame.time)
                        g_radarFrame.alert = true;
                    // Perceived team only (GetPerceivedTeam 0x004625B0 reads
                    // complete+0x180, bzr_object_layout.h), so a disguised
                    // contact is classified as the player sees it.
                    if (!g_radarFrame.enemy)
                        g_radarFrame.enemy = EnemyContact(*reinterpret_cast<const int*>(static_cast<const uint8_t*>(object) +
                            ObjectLayout::kGameObjectPerceivedTeam),g_radarFrame.enemyTeams);
                }
                __except (EXCEPTION_EXECUTE_HANDLER) { g_radarFrame.contacts.invalid = true; }
            }
            return result;
        }
        void __cdecl RadarCompass(void* v, int id, int x, int y, uint32_t flags, float scale)
        {
            if (RadarOnDash()) return; // the dash turns its own plates
            const float saved = g_drawOpacity;
            if (g_inRadar && g_keepCompass.load(std::memory_order_relaxed)) g_drawOpacity = g_beforeRadarOpacity;
            __try { reinterpret_cast<Sprite>(g_sprite)(v,id,x,y,flags,scale); }
            __finally { g_drawOpacity = saved; }
        }
        // On the intro film dash vehicles are round dots, as in the film: the
        // stock square with its corners left out. Buildings keep the square.
        void __cdecl RadarVehicle(void* v, int x1, int y1, int x2, int y2, uint32_t color, uint32_t mode)
        {
            using Rect = void(__cdecl*)(void*,int,int,int,int,uint32_t,uint32_t);
            const auto rect = reinterpret_cast<Rect>(g_radarRect);
            const int cut = RadarOnDash() ? DotCorner(x2-x1,y2-y1) : 0;
            if (cut <= 0) { rect(v,x1,y1,x2,y2,color,mode); return; }
            // Both corners belong to the rectangle, so the strips must not share a row.
            rect(v,x1+cut,y1,x2-cut,y1+cut-1,color,mode);
            rect(v,x1,y1+cut,x2,y2-cut,color,mode);
            rect(v,x1+cut,y2-cut+1,x2-cut,y2,color,mode);
        }
        bool InstallRadarDots()
        {
            static int state = 0; // game thread only, like SetDashOwnership
            if (!state)
            {
                uint32_t site = 0;
                const HookEngine::EngineRow rows[] = { {"HudRadarVehicleRect",&g_radarRect}, {"HudRadarVehicleRectCall",&site} };
                state = HookEngine::BindEngineRows("Round radar contacts",rows) &&
                    RedirectCallTarget(site,g_radarRect,reinterpret_cast<uintptr_t>(RadarVehicle)) ? 1 : -1;
            }
            return state > 0;
        }
        void __cdecl RadarDiamond(void* v, int x, int y, int radius, uint32_t color, uint32_t mode)
        {
            using Diamond = void(__cdecl*)(void*,int,int,int,uint32_t,uint32_t);
            reinterpret_cast<Diamond>(g_radarDiamond)(v,x,y,radius,ScaleAlpha(color,RadarDrawOpacity()),mode);
        }
        // A fault in the post-draw consumer must not reach the engine.
        void CallRadarPostDraw(RadarPostDraw post, void* self, float opacity) noexcept
        {
            __try { post(self,opacity); }
            __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        // Only while the radar is actually shown (same gate as ReadRadarFrame).
        bool RadarPostDrawAllowed(const void* self) noexcept
        {
            __try
            {
                // Same identity check as ReadRadarFrame: only the CockpitRadar.
                return self && *reinterpret_cast<const uintptr_t*>(self) + 6*sizeof(uintptr_t) == g_radarSlot &&
                    !ExternallyOwned(Group::Radar) && *reinterpret_cast<const int*>(g_radarShow) != 0 &&
                    *reinterpret_cast<const uint8_t*>(g_radarAlt) == 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }
        void __fastcall RadarDraw(void* self, void*)
        {
            const auto original = reinterpret_cast<CommandRender>(g_radarRender);
            const auto post = g_radarPostDraw.load(std::memory_order_acquire);
            if (!g_radarReady.load(std::memory_order_acquire) || g_inRadar)
            {
                original(self);
                if (post && !g_inRadar && RadarPostDrawAllowed(self)) CallRadarPostDraw(post,self,1.0f);
                return;
            }
            StartRadarFrame(self);
            g_beforeRadarOpacity = g_drawOpacity;
            const float previous = BeginDraw(Group::Radar);
            g_inRadar = true;
            // Native ping, command links, sounds and radar refresh always run.
            __try
            {
                original(self);
                if (post && RadarPostDrawAllowed(self)) CallRadarPostDraw(post,self,RadarDrawOpacity());
            }
            __finally { FinishRadarFrame(); g_inRadar = false; EndDraw(previous); }
        }
        bool BindRadar()
        {
            if (!g_radarBound)
            {
                const HookEngine::EngineRow rows[] = {
                    {"HudFadeRadarRender",&g_radarRender}, {"HudFadeRadarRenderSlot",&g_radarSlot},
                    {"HudFadeRadarContactTimeCall",&g_radarContactCall}, {"HudFadeRadarContactTime",&g_radarContactTime},
                    {"HudFadeRadarTime",&g_radarTime}, {"HudFadeRadarTarget",&g_radarTarget}, {"HudFadeRadarRange",&g_radarRange},
                    {"HudFadeRadarCompass",&g_radarCompass}, {"HudFadeRadarDiamond",&g_radarDiamond},
                    {"HudFadeRadarDiamondCall0",&g_radarDiamondCall}, {"RadarCompactMode",&g_radarCompact},
                    {"HudFadeRadarMode",&g_radarMode}, {"HudFadeRadarGroup",&g_radarGroup}, {"HudFadeRadarUnit",&g_radarUnit},
                    {"HudFadeRadarShow",&g_radarShow}, {"CommandMenuAltLayoutFlag",&g_radarAlt},
                };
                g_radarBound = HookEngine::BindEngineRows("Radar HUD fading",rows) && HudPalette::BindRadarDrawAdapters() ? 1 : -1;
                if (g_radarBound > 0)
                {
                    uint32_t enemy = 0;
                    const HookEngine::EngineRow relation[] = { {"HudPaletteEnemyTeam",&enemy} };
                    if (HookEngine::BindEngineRows("Radar enemy-contact pin",relation)) g_enemyTeam = enemy;
                    else Log(L"[HUDFADE] Radar enemy-contact pin stands down: relation row unavailable\n");
                }
                uint32_t target = 0; SIZE_T read = 0;
                if (g_radarBound > 0 && (!ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<void*>(g_radarSlot),&target,4,&read) || read!=4 || target!=g_radarRender))
                { g_radarBound = -1; Log(L"[HUDFADE] Radar stands down: render slot ownership differs\n"); }
            }
            return g_radarBound > 0;
        }
        // The one writer of the radar render slot. With the fade off the
        // wrapper is stock plus the post-draw callback.
        bool InstallRadarSlot()
        {
            if (g_radarSlotReady.load(std::memory_order_acquire)) return true;
            if (!BindRadar()) return false;
            HookEngine::CodePatchLock lock;
            if (g_radarSlotReady.load(std::memory_order_acquire)) return true;
            uint32_t target = 0; SIZE_T read = 0;
            if (!ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<void*>(g_radarSlot),&target,4,&read) || read!=4 || target!=g_radarRender) return false;
            const uint32_t hook = reinterpret_cast<uint32_t>(RadarDraw);
            if (!WritePatchBytes(g_radarSlot,reinterpret_cast<const uint8_t*>(&hook),4)) return false;
            g_radarSlotReady.store(true,std::memory_order_release);
            return true;
        }
        bool InstallRadar()
        {
            if (g_radarReady.load(std::memory_order_acquire)) return true;
            if (!BindRadar()) return false;
            bool ok = HudPalette::InstallRadarDrawAdapters();
            ok = RedirectCallTarget(g_radarContactCall,g_radarContactTime,reinterpret_cast<uintptr_t>(RadarContactTime)) && ok;
            ok = RedirectCallTarget(g_radarCompass,g_sprite,reinterpret_cast<uintptr_t>(RadarCompass)) && ok;
            ok = RedirectCallTarget(g_radarDiamondCall,g_radarDiamond,reinterpret_cast<uintptr_t>(RadarDiamond)) && ok;
            if (!ok || !InstallRadarSlot()) return false;
            g_radarReady.store(true,std::memory_order_release);
            Log(L"[HUDFADE] Complete cockpit radar and compass scopes installed\n");
            return true;
        }
        // Producer identity for the scrap/pilot build-menu pin and the
        // command producer-damage wake. ControlPanelGlobal: selectNum +0x188,
        // handles +0x1C (ControlPanel::BroadcastCommand 0x004A70C0, see the
        // row in scripts/patches.json). Exact primary vtables per row.
        uint32_t g_controlPanel = 0;
        std::array<uintptr_t,4> g_producerVtables{};
        int g_producerBound = 0;
        std::atomic<bool> g_productionWatch{false}, g_productionDamaged{false};
        bool BindProducers()
        {
            if (!g_producerBound)
            {
                uint32_t panel = 0, vtables[4]{};
                const HookEngine::EngineRow rows[] = {
                    {"ControlPanelGlobal",&panel}, {"RecyclerVtable",&vtables[0]}, {"FactoryVtable",&vtables[1]},
                    {"ArmoryVtable",&vtables[2]}, {"ConstructionRigVtable",&vtables[3]},
                };
                g_producerBound = HookEngine::BindEngineRows("HUD fade producer triggers",rows) ? 1 : -1;
                if (g_producerBound > 0)
                {
                    g_controlPanel = panel;
                    for (size_t i = 0; i < 4; ++i) g_producerVtables[i] = vtables[i];
                }
            }
            return g_producerBound > 0;
        }
        bool IsProducerObject(const void* object) noexcept
        {
            return object && IsProducerVtable(*reinterpret_cast<const uintptr_t*>(object),g_producerVtables);
        }
        // A stock build list is on the command panel: every selected unit is
        // a producer. Unreadable state answers false (normal fading).
        bool ReadProductionMenu() noexcept
        {
            if (g_producerBound <= 0) return false;
            __try
            {
                const auto* panel = reinterpret_cast<const uint8_t*>(g_controlPanel);
                return ProductionMenuOpen(*reinterpret_cast<const int*>(panel + 0x188),[panel](int i) {
                    return IsProducerObject(GameObjectFromHandleGog(*reinterpret_cast<const int*>(panel + 0x1C + i * 4)));
                });
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        struct MeterSample { bool readable = false, hullWarning = false, ammoWarning = false; uint64_t hull = 0, ammo = 0; };

        MeterSample SampleMeters(void* player, void* carrier, uint64_t weaponState, uint32_t ammo) noexcept
        {
            MeterSample sample;
            if (!g_metersReady.load(std::memory_order_acquire)) return sample;
            __try
            {
                const float health = reinterpret_cast<Health>(g_health)(player);
                const float maximum = reinterpret_cast<Health>(g_maxHealth)(player);
                const uint32_t capacity = reinterpret_cast<Value>(g_maxAmmo)(player);
                if (!std::isfinite(health) || !std::isfinite(maximum) || health < 0 || maximum <= 0 ||
                    health > 100000000 || maximum > 100000000 || ammo > 100000000u || capacity > 100000000u)
                    return sample;
                uint32_t healthBits = 0, maximumBits = 0;
                std::memcpy(&healthBits,&health,sizeof(health));
                std::memcpy(&maximumBits,&maximum,sizeof(maximum));
                sample.hull = (static_cast<uint64_t>(healthBits) << 32) | maximumBits;
                sample.hullWarning = HullWarning(health,maximum);
                std::array<uint32_t,5> costs{};
                uint32_t available = 0;
                sample.ammo = (weaponState ^ capacity) * 1099511628211ull;
                if (carrier)
                {
                    available = reinterpret_cast<Value>(g_linkable)(carrier);
                    if (available & ~31u) return {};
                    for (int slot = 0; slot < 5; ++slot)
                    {
                        void* weapon = reinterpret_cast<Weapon>(g_equipped)(carrier,slot);
                        // Same released weapon instance/cost field used by the
                        // guarded status renderer. No pointer survives the sample.
                        if (weapon) costs[slot] = *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(weapon) + 0xB0);
                        if (costs[slot] > 100000000u) return {};
                        sample.ammo = (sample.ammo ^ costs[slot]) * 1099511628211ull;
                    }
                }
                sample.ammoWarning = AmmoWarning(ammo,available,costs);
                sample.readable = true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return {}; }
            return sample;
        }

        bool BindMeters()
        {
            if (!g_meterBound)
            {
                const HookEngine::EngineRow rows[] = {
                    {"HudFadeMeterRender",&g_meterRender},
                    {"HudFadeHullLabel",&g_meterSites[0]}, {"HudFadeHullFill",&g_meterSites[1]},
                    {"HudFadeAmmoText",&g_meterSites[2]}, {"HudFadeAmmoMark0",&g_meterSites[3]},
                    {"HudFadeAmmoMark1",&g_meterSites[4]}, {"HudFadeAmmoMark2",&g_meterSites[5]},
                    {"HudFadeMaxAmmo",&g_maxAmmo}, {"HudFadeHealth",&g_health},
                    {"HudFadeMaxHealth",&g_maxHealth}, {"HudFadeEquippedWeapon",&g_equipped}, {"HudFadeMeterFillRect",&g_fill},
                    {"HudSpriteSubmit",&g_sizedSprite}, {"HudFadeFont",&g_font}, {"HudFadeGetPlayer",&g_getPlayer},
                };
                g_meterBound = HookEngine::BindEngineRows("Hull/ammo HUD fading",rows) && HudPalette::BindAmmoDrawAdapters() ? 1 : -1;
            }
            return g_meterBound > 0;
        }

        bool SameRect(const NativeHud::Rect& a, const NativeHud::Rect& b) noexcept
        {
            return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
        }

        const NativeHud::RenderPlan* ActiveNativePlan(Group group) noexcept
        {
            if (!g_nativeHudFrame.active) return nullptr;
            if (group == Group::Hull && g_nativeHudFrame.hasHull) return &g_nativeHudFrame.hullPlan;
            if (group == Group::Ammo && g_nativeHudFrame.hasAmmo) return &g_nativeHudFrame.ammoPlan;
            return nullptr;
        }

        void BeginNativeHudFrame() noexcept
        {
            g_nativeHudFrame = {};
            if (!g_nativeHudReady.load(std::memory_order_acquire)) return;
            const NativeHud::Frame frame = NativeHud::Runtime::BeginFrame();
            __try
            {
                if (!g_getPlayer || !reinterpret_cast<Current>(g_getPlayer)()) return;
                const int viewW = *reinterpret_cast<const int*>(g_viewW);
                const int viewH = *reinterpret_cast<const int*>(g_viewH);
                if (viewW <= 0 || viewH <= 0) return;
                const uint64_t scaleBits = reinterpret_cast<uint64_t(__cdecl*)()>(g_uiScale)();
                float sx = 1.0f, sy = 1.0f;
                const uint32_t sxBits = static_cast<uint32_t>(scaleBits & 0xFFFFFFFFu);
                const uint32_t syBits = static_cast<uint32_t>(scaleBits >> 32);
                std::memcpy(&sx, &sxBits, sizeof(sx));
                std::memcpy(&sy, &syBits, sizeof(sy));
                if (!std::isfinite(sx) || !std::isfinite(sy) || sx <= 0.0f || sy <= 0.0f) return;
                const auto* bounds = reinterpret_cast<const int*>(g_meterBounds);
                const int anchorX = (viewW * bounds[2]) / 2 + static_cast<int>(static_cast<float>(bounds[0]) * sx);
                const int anchorY = (viewH * bounds[3]) / 2 + static_cast<int>(static_cast<float>(bounds[1]) * sy);
                const int hL = static_cast<int>((static_cast<float>(bounds[6]) * sx) / 2.0f) + anchorX;
                const int hT = static_cast<int>((static_cast<float>(bounds[7]) * sy) / 2.0f) + anchorY;
                const int hR = static_cast<int>((static_cast<float>(bounds[8]) * sx) / 2.0f) + anchorX;
                const int hB = static_cast<int>((static_cast<float>(bounds[9]) * sy) / 2.0f) + anchorY;
                const int aL = static_cast<int>((static_cast<float>(bounds[10]) * sx) / 2.0f) + anchorX;
                const int aT = static_cast<int>((static_cast<float>(bounds[11]) * sy) / 2.0f) + anchorY;
                const int aR = static_cast<int>((static_cast<float>(bounds[12]) * sx) / 2.0f) + anchorX;
                const int aB = static_cast<int>((static_cast<float>(bounds[13]) * sy) / 2.0f) + anchorY;
                g_nativeHudFrame.hasHull = NativeHud::Runtime::Observe(
                    NativeHud::Meter::Hull, frame, {hL, hT, hR - hL + 1, hB - hT + 1}, g_nativeHudFrame.hullPlan);
                g_nativeHudFrame.hasAmmo = NativeHud::Runtime::Observe(
                    NativeHud::Meter::Ammo, frame, {aL, aT, aR - aL + 1, aB - aT + 1}, g_nativeHudFrame.ammoPlan);
                g_nativeHudFrame.active = g_nativeHudFrame.hasHull || g_nativeHudFrame.hasAmmo;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                g_nativeHudFrame = {};
            }
        }

        void __fastcall StatusRenderDraw(void* self, void*)
        {
            BeginNativeHudFrame();
            __try
            {
                if (const auto overrideFn = g_statusRenderOverride.load(std::memory_order_acquire))
                    overrideFn(self, nullptr);
                else
                    reinterpret_cast<CommandRender>(g_meterRender)(self);
            }
            __finally
            {
                g_nativeHudFrame = {};
            }
        }

        bool BindNativeHud()
        {
            if (!g_nativeHudBound)
            {
                const HookEngine::EngineRow rows[] = {
                    {"LegacyHudStatusRenderSlot",&g_statusSlot}, {"HudFadeMeterRender",&g_meterRender},
                    {"HudViewportWidth",&g_viewW}, {"HudViewportHeight",&g_viewH},
                    {"HudFeedbackScale",&g_uiScale}, {"StatusDisplayMeterBounds",&g_meterBounds},
                };
                g_nativeHudBound = HookEngine::BindEngineRows("Native HUD layout", rows) && BindMeters() ? 1 : -1;
            }
            return g_nativeHudBound > 0;
        }

        bool InstallStatusSlot()
        {
            if (g_statusSlotReady.load(std::memory_order_acquire)) return true;
            if (!BindNativeHud()) return false;
            HookEngine::CodePatchLock lock;
            if (g_statusSlotReady.load(std::memory_order_acquire)) return true;
            uint32_t current = 0;
            SIZE_T read = 0;
            const uint32_t hook = reinterpret_cast<uint32_t>(StatusRenderDraw);
            if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(g_statusSlot),
                &current, sizeof(current), &read) || read != sizeof(current))
                return false;
            if (current != g_meterRender && current != hook)
            {
                Log(L"[NATIVEHUD] StatusDisplay render slot is not stock (0x%08X); adapter stands down\n", current);
                return false;
            }
            if (current != hook && !WritePatchBytes(g_statusSlot, reinterpret_cast<const uint8_t*>(&hook), sizeof(hook)))
                return false;
            g_statusSlotReady.store(true, std::memory_order_release);
            return true;
        }

        struct CommandSample { uint64_t value = 0; bool interacting = false; };
        bool ReadCommandSample(void* self, CommandSample& sample) noexcept
        {
            __try
            {
                const auto* bytes = static_cast<const uint8_t*>(self);
                // The released class's render slot identifies this instance.
                // Other OpenShim features own different slots in this vtable.
                if (!self || *reinterpret_cast<const uintptr_t*>(self) + 6 * sizeof(uintptr_t) != g_commandSlot)
                    return false;
                // Touch/alternate layout uses a different interaction path;
                // leave it fully visible until that path is qualified.
                if (*reinterpret_cast<const uint8_t*>(g_commandAlt)) return false;
                const int selected = *reinterpret_cast<const int*>(bytes + 0x188);
                const int category = *reinterpret_cast<const int*>(bytes + 0x117C);
                const int navigation = *reinterpret_cast<const int*>(bytes + 0x119C);
                if (selected < 0 || selected > 91 || category < -1 || category > 10 || navigation < 0 || navigation > 3)
                    return false;
                const auto node = *reinterpret_cast<const uintptr_t*>(bytes + 0x1180);
                const bool nested = node && *reinterpret_cast<const uintptr_t*>(node) != 0;
                sample.interacting = selected > 0 || category >= 0 || navigation != 0 || nested;
                uint64_t value = static_cast<uint32_t>(category);
                const auto mix = [&](uintptr_t next) { value = (value ^ next) * 1099511628211ull; };
                mix(selected); mix(navigation); mix(node);
                for (int i = 0; i < selected; ++i)
                    mix(*reinterpret_cast<const uint32_t*>(bytes + 0x1C + i * sizeof(uint32_t)));
                sample.value = value;

                // Native action bytes cover rebinding/controller inputs too.
                // These are the thirteen row actions and ten unit-group actions
                // read by the released renderer, not physical Windows keys.
                const auto* inputs = reinterpret_cast<const uint8_t*>(g_commandInputs);
                for (size_t i = 0; i < 13; ++i)
                    sample.interacting = sample.interacting ||
                        **reinterpret_cast<const uint8_t* const*>(g_commandBindings + i * sizeof(uintptr_t)) != 0;
                for (size_t i = 0; i < 10; ++i)
                    sample.interacting = sample.interacting || inputs[0x20 + i] != 0;
                sample.interacting = sample.interacting || inputs[0x1D] != 0;

                // A world click or firing alone must not reveal the panel.
                // The native pointer action counts only inside its own rows.
                if (inputs[0])
                {
                    const auto* mouse = reinterpret_cast<const int*>(g_commandMouse);
                    const auto* rows = reinterpret_cast<const int*>(g_commandRects);
                    for (size_t i = 0; i < 13; ++i)
                        if (mouse[0] >= rows[i*4] && mouse[0] <= rows[i*4+2] &&
                            mouse[1] >= rows[i*4+1] && mouse[1] <= rows[i*4+3])
                            sample.interacting = true;
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        void UpdateCommandOpacity(void* self)
        {
            CommandSample sample;
            const bool readable = ReadCommandSample(self,sample);
            const uint64_t now = GetTickCount64();
            float opacity = 1;
            AcquireSRWLockExclusive(&g_lock);
            auto& activity = g_state.groups[kCommands];
            if (!readable || !g_state.owner || !g_settings.groups[kCommands].enabled)
            {
                activity = {};
                g_commandInstance = 0;
                g_productionDamaged.store(false,std::memory_order_relaxed);
            }
            else
            {
                const uintptr_t instance = reinterpret_cast<uintptr_t>(self);
                if (instance != g_commandInstance) { activity = {}; g_commandInstance = instance; }
                // Damage to one of the player's producers (NoteDamage) wakes the panel.
                const bool damaged = g_productionDamaged.exchange(false,std::memory_order_acq_rel);
                activity.Observe(sample.value,now,sample.interacting || damaged);
                opacity = activity.Opacity(g_settings.groups[kCommands],now);
            }
            ReleaseSRWLockExclusive(&g_lock);
            g_opacity[kCommands].store(opacity,std::memory_order_relaxed);
        }

        // A fault in the post-draw consumer must not reach the engine.
        void CallCommandPostDraw(CommandPanelPostDraw post, void* self, float opacity) noexcept
        {
            __try { post(self,opacity); }
            __except (EXCEPTION_EXECUTE_HANDLER) {}
        }

        // The render-scope consumer's halves; a fault in either must not
        // reach the engine. A faulting `before` counts as no change.
        bool CallCommandBefore(CommandPanelBeforeRender before, void* self) noexcept
        {
            __try { return before(self); }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        void CallCommandAfter(CommandPanelAfterRender after, void* self) noexcept
        {
            __try { after(self); }
            __except (EXCEPTION_EXECUTE_HANDLER) {}
        }

        void __fastcall CommandDraw(void* self, void*)
        {
            if (g_commandsReady.load(std::memory_order_acquire)) UpdateCommandOpacity(self);
            // Outside the fade scope: the render scopes change engine state
            // the stock render reads, drawing nothing themselves.
            CommandPanelAfterRender activeAfter[kMaxCommandScopes] = {};
            bool scoped[kMaxCommandScopes] = {};
            for (size_t i = 0; i < kMaxCommandScopes; ++i)
            {
                const auto before = g_commandBefore[i].load(std::memory_order_acquire);
                const auto after = g_commandAfter[i].load(std::memory_order_acquire);
                if (before && after && CallCommandBefore(before, self))
                {
                    activeAfter[i] = after;
                    scoped[i] = true;
                }
            }
            const float previous = BeginDraw(Group::Commands);
            // Rendering also processes native command input, selection and
            // menu sounds. Always execute it, including when alpha is zero.
            __try
            {
                reinterpret_cast<CommandRender>(g_commandRender)(self);
                // Inside the fade scope, so the consumer's native draws fade
                // with the panel. EXU's command claim restyles the native
                // rows itself; a stock-styled extra row would not match.
                if (!ExternallyOwned(Group::Commands))
                {
                    for (size_t i = 0; i < kMaxCommandScopes; ++i)
                    {
                        if (const auto post = g_commandPostDraw[i].load(std::memory_order_acquire))
                            CallCommandPostDraw(post, self, g_drawOpacity);
                    }
                }
            }
            __finally
            {
                EndDraw(previous);
                // Also on a fault unwinding through the stock render.
                for (size_t i = kMaxCommandScopes; i > 0; --i)
                {
                    if (scoped[i - 1])
                        CallCommandAfter(activeAfter[i - 1], self);
                }
            }
        }

        bool BindCommand()
        {
            if (!g_commandBound)
            {
                const HookEngine::EngineRow rows[] = {
                    {"HudFadeCommandRender",&g_commandRender}, {"HudFadeCommandRenderSlot",&g_commandSlot},
                    {"HudFadeCommandBindings",&g_commandBindings}, {"HudFadeCommandInputs",&g_commandInputs},
                    {"HudFadeCommandMouse",&g_commandMouse}, {"CommandMenuRowRects",&g_commandRects},
                    {"CommandMenuAltLayoutFlag",&g_commandAlt},
                };
                g_commandBound = HookEngine::BindEngineRows("Command HUD fading",rows) ? 1 : -1;
                if (g_commandBound > 0)
                {
                    uint32_t target = 0;
                    SIZE_T read = 0;
                    if (!ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<const void*>(g_commandSlot),
                        &target,sizeof(target),&read) || read != sizeof(target) || target != g_commandRender)
                    {
                        g_commandBound = -1;
                        Log(L"[HUDFADE] Command interface stands down: render slot ownership differs\n");
                    }
                }
            }
            return g_commandBound > 0;
        }

        // The one writer of the command render slot. With the fade off and no
        // EXU claim the wrapper is stock plus the post-draw callback: opacity
        // stays 1 and the stock renderer runs unchanged.
        bool InstallCommandSlot()
        {
            if (g_commandSlotReady.load(std::memory_order_acquire)) return true;
            if (!BindCommand()) return false;
            HookEngine::CodePatchLock lock;
            if (g_commandSlotReady.load(std::memory_order_acquire)) return true;
            const uint32_t hook = reinterpret_cast<uint32_t>(CommandDraw);
            uint32_t current = 0;
            SIZE_T read = 0;
            if (!ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<const void*>(g_commandSlot),
                &current,sizeof(current),&read) || read != sizeof(current) || current != g_commandRender)
                return false;
            if (!WritePatchBytes(g_commandSlot,reinterpret_cast<const uint8_t*>(&hook),sizeof(hook))) return false;
            g_commandSlotReady.store(true,std::memory_order_release);
            Log(L"[HUDFADE] Command interface render slot wrapper installed\n");
            return true;
        }

        bool InstallCommand()
        {
            if (g_commandsReady.load(std::memory_order_acquire)) return true;
            if (!InstallCommandSlot()) return false;
            g_commandsReady.store(true,std::memory_order_release);
            Log(L"[HUDFADE] Command interface sprite/text scope installed\n");
            return true;
        }

        uint32_t __cdecl FillColorHook(uint32_t a, uint32_t b)
        {
            return ScaleAlpha(g_originalFillColor(a, b), g_drawOpacity);
        }

        template<Group Role>
        void __cdecl TextDraw(void* v, int x, int y, float* w, float* h, const char* text,
            void* font, uint32_t color, int background, int mode, int alignX, int alignY)
        {
            if (ExternallyOwned(Role)) return;
            const float previous = BeginDraw(Role);
            __try { reinterpret_cast<Text>(g_text)(v,x,y,w,h,text,font,color,background,mode,alignX,alignY); }
            __finally { EndDraw(previous); }
        }
        void __cdecl WeaponText(void* font, void* v, int x, int y, const char* text)
        {
            if (ExternallyOwned(Group::Weapons)) return;
            IntroCockpit::PlaceWeaponRow(x,y);
            const float previous = BeginDraw(Group::Weapons);
            __try { reinterpret_cast<Font>(g_font)(font,v,x,y,text); }
            __finally { EndDraw(previous); }
        }
        void __cdecl WeaponIcon(void* v, int id, int x, int y, uint32_t flags, float scale)
        {
            if (ExternallyOwned(Group::Weapons)) return;
            IntroCockpit::PlaceWeaponRow(x,y);
            const float previous = BeginDraw(Group::Weapons);
            __try { reinterpret_cast<Sprite>(g_sprite)(v,id,x,y,flags,scale); }
            __finally { EndDraw(previous); }
        }
        // Last stock weapon-list backdrop rectangle, for overlays that sit
        // next to it (kill ticker). Frame thread writes, frame thread reads.
        struct PlateRect { int x = 0, y = 0, w = 0, h = 0; uint64_t tick = 0; };
        PlateRect g_plateRect;
        void __cdecl WeaponPlate(void* v, void* material, int id, int x, int y, int w, int h, uint32_t flags, float z)
        {
            g_plateRect = {x, y, w, h, GetTickCount64()};
            IntroCockpit::BeginWeaponList();
            if (ExternallyOwned(Group::Weapons)) return;
            // It also holds the hull and ammo bars, and covers the dash's ball.
            if (g_dashOwner.load(std::memory_order_acquire)) return;
            const float previous = BeginDraw(Group::Weapons);
            __try { reinterpret_cast<SizedSprite>(g_sizedSprite)(v,material,id,x,y,w,h,flags,z); }
            __finally { EndDraw(previous); }
        }

        void __cdecl HullLabel(void* v, void* material, int id, int x, int y, int w, int h, uint32_t flags, float z)
        {
            if (ExternallyOwned(Group::Hull)) return;
            if (!TransformNativeHudLabel(Group::Hull, x, y, w, h, flags)) return;
            const float previous = BeginDraw(Group::Hull);
            __try { reinterpret_cast<SizedSprite>(g_sizedSprite)(v,material,id,x,y,w,h,flags,z); }
            __finally { EndDraw(previous); }
        }
        void __cdecl HullFill(void* v, void* material, int id, int x, int y, int w, int h, uint32_t flags, float z)
        {
            if (ExternallyOwned(Group::Hull)) return;
            int savedPane[4]{};
            bool paneModified = false;
            if (!BeginNativeHudFill(Group::Hull, v, x, y, w, h, savedPane, paneModified)) return;
            const float previous = BeginDraw(Group::Hull);
            __try { reinterpret_cast<SizedSprite>(g_sizedSprite)(v,material,id,x,y,w,h,flags,z); }
            __finally { EndDraw(previous); EndNativeHudFill(v, savedPane, paneModified); }
        }
        void __cdecl AmmoText(void* font, void* v, int x, int y, const char* text)
        {
            if (ExternallyOwned(Group::Ammo)) return;
            if (const auto* plan = ActiveNativePlan(Group::Ammo))
            {
                if (!plan->visible) return;
                if (!SameRect(plan->source, plan->target))
                {
                    NativeHud::Point mapped{};
                    if (plan->MapPoint({x, y}, mapped)) { x = mapped.x; y = mapped.y; }
                }
            }
            const float previous = BeginDraw(Group::Ammo);
            __try { reinterpret_cast<Font>(g_font)(font,v,x,y,text); }
            __finally { EndDraw(previous); }
        }
        void __cdecl AmmoMark(void* v, int x1, int y1, int x2, int y2, uint32_t color, uint32_t mode)
        {
            if (ExternallyOwned(Group::Ammo)) return;
            if (const auto* plan = ActiveNativePlan(Group::Ammo))
            {
                if (!plan->visible) return;
                if (!SameRect(plan->source, plan->target))
                {
                    NativeHud::Point p1{}, p2{};
                    if (!plan->MapPoint({x1, y1}, p1) || !plan->MapPoint({x2 + 1, y2 + 1}, p2)) return;
                    x1 = p1.x;
                    y1 = p1.y;
                    x2 = (std::max)(p1.x, p2.x - 1);
                    y2 = (std::max)(p1.y, p2.y - 1);
                }
            }
            const float previous = BeginDraw(Group::Ammo);
            __try { reinterpret_cast<Fill>(g_fill)(v,x1,y1,x2,y2,color,mode); }
            __finally { EndDraw(previous); }
        }
        bool InstallMeters()
        {
            if (g_metersReady.load(std::memory_order_acquire)) return true;
            if (!BindMeters()) return false;
            bool ok = HudPalette::InstallAmmoDrawAdapters();
            ok = RedirectCallTarget(g_meterSites[0],g_sizedSprite,reinterpret_cast<uintptr_t>(HullLabel)) && ok;
            ok = RedirectCallTarget(g_meterSites[1],g_sizedSprite,reinterpret_cast<uintptr_t>(HullFill)) && ok;
            ok = RedirectCallTarget(g_meterSites[2],g_font,reinterpret_cast<uintptr_t>(AmmoText)) && ok;
            for (size_t i = 3; i < 6; ++i)
                ok = RedirectCallTarget(g_meterSites[i],g_fill,reinterpret_cast<uintptr_t>(AmmoMark)) && ok;
            g_metersReady.store(ok,std::memory_order_release);
            if (ok) Log(L"[HUDFADE] Hull/ammo sprite, shots-text and cost-marker scopes installed\n");
            return ok;
        }

        bool BindRows()
        {
            static int bound = 0;
            if (!bound)
            {
                const HookEngine::EngineRow rows[] = {
                    {"HudFadeColorSprite",&g_color[0]}, {"HudFadeColorFill",&g_color[1]},
                    {"HudFadeText",&g_text}, {"HudFadeFont",&g_font},
                    {"HudFeedbackSprite",&g_sprite}, {"HudSpriteSubmit",&g_sizedSprite},
                    {"HudFadeGetTeam",&g_getTeam}, {"HudFadeGetPlayer",&g_getPlayer},
                    {"HudFadeGetScrap",&g_values[0]}, {"HudFadeGetMaxScrap",&g_values[1]},
                    {"HudFadeGetPilots",&g_values[2]}, {"HudFadeGetMaxPilots",&g_values[3]},
                    {"HudFadeGetCarrier",&g_carrier}, {"HudFadeGetSelected",&g_selected},
                    {"HudFadeGetLinkable",&g_linkable}, {"HudFadeGetAmmo",&g_ammo}, {"HudFadeGetWeapon",&g_weapon},
                    {"HudFadeScrapTitle",&g_sites[0]}, {"HudFadeScrapValue",&g_sites[1]},
                    {"HudFadePilotTitle",&g_sites[2]}, {"HudFadePilotValue",&g_sites[3]},
                    {"HudFadeWeaponPlate",&g_sites[4]}, {"HudFadeWeaponIcon",&g_sites[5]}, {"HudFadeWeaponText",&g_sites[6]},
                };
                bound = HookEngine::BindEngineRows("Contextual HUD", rows) ? 1 : -1;
            }
            return bound > 0;
        }

        bool Install()
        {
            if (g_ready.load(std::memory_order_acquire)) return true;
            if (!BindRows()) return false;
            ResolveLocalPlayerLookupForVerifiedGogBuild();
            if (!g_GameObjectGetHandleAddr || !g_BzrFn_GetPlayerHandle) return false;
            // The sprite mode-to-ARGB helper (g_color[0]) is shared with
            // EngineFlames RGB tinting via SpriteColorHook; the fill helper
            // (g_color[1]) is owned exclusively here. Both start with ten
            // whole, relocatable bytes.
            static const uint8_t expectedFill[10] = {
                0x55,0x8B,0xEC,0x51,0x8B,0x45,0x0C,0x83,0xE0,0x07
            };
            if (!SpriteColorHook::EnsureInstalled(g_color[0])) return false;
            if (!InstallInlineDetour32(
                    g_fillDetour,
                    g_color[1],
                    reinterpret_cast<void*>(FillColorHook),
                    sizeof(expectedFill),
                    expectedFill,
                    sizeof(expectedFill),
                    BZROpenShim::PublishTrampolineSlot(g_originalFillColor)))
            {
                return false;
            }
            bool ok = true;
            ok = RedirectCallTarget(g_sites[0],g_text,reinterpret_cast<uintptr_t>(TextDraw<Group::Scrap>)) && ok;
            ok = RedirectCallTarget(g_sites[1],g_text,reinterpret_cast<uintptr_t>(TextDraw<Group::Scrap>)) && ok;
            ok = RedirectCallTarget(g_sites[2],g_text,reinterpret_cast<uintptr_t>(TextDraw<Group::Pilots>)) && ok;
            ok = RedirectCallTarget(g_sites[3],g_text,reinterpret_cast<uintptr_t>(TextDraw<Group::Pilots>)) && ok;
            ok = RedirectCallTarget(g_sites[4],g_sizedSprite,reinterpret_cast<uintptr_t>(WeaponPlate)) && ok;
            ok = RedirectCallTarget(g_sites[5],g_sprite,reinterpret_cast<uintptr_t>(WeaponIcon)) && ok;
            ok = RedirectCallTarget(g_sites[6],g_font,reinterpret_cast<uintptr_t>(WeaponText)) && ok;
            g_ready.store(ok,std::memory_order_release);
            if (ok) Log(L"[HUDFADE] Scoped weapon-list and scrap/pilot draw adapters installed\n");
            return ok;
        }

        bool InstallForSettings(const Settings& settings)
        {
            const bool commands = settings.groups[kCommands].enabled;
            const bool meters = settings.groups[static_cast<size_t>(Group::Hull)].enabled || settings.groups[static_cast<size_t>(Group::Ammo)].enabled;
            const bool radar = settings.groups[kRadar].enabled;
            // Qualify the command-specific region before installing shared
            // helpers for a command-only configuration. A refused command
            // adapter must not disable the other independently enabled groups.
            const bool commandBound = !commands || BindCommand();
            const bool meterBound = !meters || BindMeters();
            const bool radarBound = !radar || BindRadar();
            bool otherGroups = false;
            for (size_t i = 0; i < kSafeFrameGroups; ++i)
                otherGroups = otherGroups || settings.groups[i].enabled;
            if (!otherGroups && !(commands && commandBound) && !(meters && meterBound) && !(radar && radarBound)) return false;
            if (!Install()) return false;
            const bool commandOk = commandBound && (!commands || InstallCommand());
            const bool meterOk = meterBound && (!meters || InstallMeters());
            const bool radarOk = radarBound && (!radar || InstallRadar());
            return commandOk && meterOk && radarOk;
        }

        bool Snapshot(uint64_t& identity, std::array<uint64_t,kGroups>& values, MeterSample& meters) noexcept
        {
            __try
            {
                void* player = reinterpret_cast<Current>(g_getPlayer)();
                void* team = reinterpret_cast<Current>(g_getTeam)();
                if (!player || !team) return false;
                const int handle = reinterpret_cast<Handle>(g_GameObjectGetHandleAddr)(player);
                if (!handle || g_BzrFn_GetPlayerHandle() != handle || GameObjectFromHandleGog(handle) != player) return false;
                const int number = *reinterpret_cast<const int*>(static_cast<const uint8_t*>(player) + ObjectLayout::kGameObjectActualTeam);
                if (number < 0 || number >= 16) return false;
                identity = (static_cast<uint64_t>(static_cast<uint32_t>(handle)) << 32) | static_cast<uint32_t>(number + 1);
                uint32_t resources[4]{};
                for (size_t i = 0; i < 4; ++i)
                {
                    resources[i] = reinterpret_cast<Value>(g_values[i])(team);
                    if (resources[i] > 100000000u) return false;
                }
                values[1] = (static_cast<uint64_t>(resources[0]) << 32) | resources[1];
                values[2] = (static_cast<uint64_t>(resources[2]) << 32) | resources[3];
                void* carrier = reinterpret_cast<Pointer>(g_carrier)(player);
                const uint32_t ammo = reinterpret_cast<Value>(g_ammo)(player);
                // Hash copied loadout identities only; never retain or later
                // dereference a weapon/carrier pointer from a preceding frame.
                uint64_t weaponState = ammo;
                const auto mix = [&](uintptr_t value) { weaponState = (weaponState ^ value) * 1099511628211ull; };
                if (carrier)
                {
                    mix(reinterpret_cast<Value>(g_selected)(carrier));
                    mix(reinterpret_cast<Value>(g_linkable)(carrier));
                    for (int slot = 0; slot < 5; ++slot)
                        mix(reinterpret_cast<uintptr_t>(reinterpret_cast<Weapon>(g_weapon)(carrier,slot)));
                }
                values[0] = weaponState;
                meters = SampleMeters(player,carrier,weaponState,ammo);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        bool ReadGauges(PlayerGauges& out) noexcept
        {
            __try
            {
                void* player = reinterpret_cast<Current>(g_getPlayer)();
                void* team = reinterpret_cast<Current>(g_getTeam)();
                if (!player || !team) return false;
                out.hull = reinterpret_cast<Health>(g_health)(player);
                out.maxHull = reinterpret_cast<Health>(g_maxHealth)(player);
                out.ammo = reinterpret_cast<Value>(g_ammo)(player);
                out.maxAmmo = reinterpret_cast<Value>(g_maxAmmo)(player);
                out.scrap = reinterpret_cast<Value>(g_values[0])(team);
                out.pilots = reinterpret_cast<Value>(g_values[2])(team);
                return out.ammo <= 100000000u && out.maxAmmo <= 100000000u && out.scrap <= 100000000u && out.pilots <= 100000000u;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        int Integer(const std::string& key, int fallback, int low, int high)
        {
            std::string value;
            if (!TryGetUserConfigString("Display",key.c_str(),value)) return fallback;
            char* end = nullptr;
            const long number = std::strtol(value.c_str(),&end,10);
            return end == value.c_str() || *end || number < low || number > high ? fallback : static_cast<int>(number);
        }
    }

    bool InstallWeaponListAnchor()
    {
        static bool installed = false;
        if (installed) return true;
        if (!IsCompatibleGameVersion() || !BindRows()) return false;
        HookEngine::FrameThreadSitesScope frameSites;
        installed = RedirectCallTarget(g_sites[4],g_sizedSprite,reinterpret_cast<uintptr_t>(WeaponPlate));
        if (installed) Log(L"[HUDFADE] Weapon-list backdrop anchor observer installed\n");
        return installed;
    }
    void NoteWeaponListRect(int x, int y, int w, int h) noexcept { g_plateRect = {x, y, w, h, GetTickCount64()}; }
    bool WeaponListRect(uint64_t maxAgeMs, int& x, int& y, int& w, int& h) noexcept
    {
        const PlateRect rect = g_plateRect;
        const uint64_t now = GetTickCount64();
        if (!rect.tick || now < rect.tick || now - rect.tick > maxAgeMs) return false;
        x = rect.x; y = rect.y; w = rect.w; h = rect.h;
        return true;
    }
    bool ResourceDrawAdaptersNeeded() noexcept { return g_ready.load(std::memory_order_acquire) && (g_resources.load(std::memory_order_relaxed) || g_dashOwner.load(std::memory_order_relaxed)); }
    uint32_t ExternalOwnership() noexcept {return g_externalOwner.load(std::memory_order_acquire);}
    bool ExternallyOwned(Group group) noexcept
    {
        using namespace HudOwnership;
        const uint32_t bit=group==Group::Hull?Hull:group==Group::Ammo?Ammo:
            group==Group::Weapons?Weapons:group==Group::Scrap?Scrap:group==Group::Radar?Radar:group==Group::Commands?Commands:group==Group::Pilots?DashPilots:0;
        return Claimed(ExternalOwnership() | g_dashOwner.load(std::memory_order_acquire),bit);
    }
    bool SetDashOwnership(uint32_t mask)
    {
        if (mask)
        {
            HookEngine::FrameThreadSitesScope frameSites;
            if (!IsCompatibleGameVersion() || !Install() || !InstallMeters()) return false;
            if ((mask & HudOwnership::DashRadar) && (!InstallRadar() || !InstallRadarDots()))
                Log(L"[HUDFADE] The stock radar keeps its own look on the intro cockpit's dish\n");
        }
        g_dashOwner.store(mask,std::memory_order_release);
        return true;
    }
    bool ReadPlayerGauges(PlayerGauges& out)
    {
        if (!IsCompatibleGameVersion() || !BindRows() || !BindMeters()) return false;
        return ReadGauges(out);
    }
    uint32_t SetExternalOwnership(uint32_t mask)
    {
        const auto old=ExternalOwnership();
        if (!HudOwnership::Valid(mask) || (mask && !IsCompatibleGameVersion())) return old;
        if (mask==old) return old;
        // Lua update/render thread only, like the existing HUD preference bridge.
        HookEngine::FrameThreadSitesScope frameSites;
        if ((mask&HudOwnership::Commands) && (!Install() || !InstallCommand())) return old;
        if (mask&(HudOwnership::Hull|HudOwnership::Ammo|HudOwnership::Weapons|HudOwnership::Scrap))
        {
            if (!Install()) return old;
            if ((mask&(HudOwnership::Hull|HudOwnership::Ammo)) && !InstallMeters()) return old;
        }
        g_externalOwner.store(mask,std::memory_order_release);
        Log(L"[HUD-OWNER] EXU presentation mask=0x%02X; OpenShim yields claimed draws, palette and fading\n",mask);
        return mask;
    }
    bool RegisterCommandPanelPostDraw(CommandPanelPostDraw callback)
    {
        if (!callback || !IsCompatibleGameVersion()) return false;
        size_t slot = kMaxCommandScopes;
        for (size_t i = 0; i < kMaxCommandScopes; ++i)
        {
            CommandPanelPostDraw expected = nullptr;
            if (g_commandPostDraw[i].compare_exchange_strong(expected, callback, std::memory_order_acq_rel) ||
                expected == callback)
            {
                slot = i;
                break;
            }
        }
        if (slot >= kMaxCommandScopes)
            return false;
        HookEngine::FrameThreadSitesScope frameSites;
        if (InstallCommandSlot()) return true;
        g_commandPostDraw[slot].store(nullptr, std::memory_order_release);
        Log(L"[HUDFADE] Command panel post-draw not installed: render slot unavailable\n");
        return false;
    }
    bool RegisterRadarPostDraw(RadarPostDraw callback)
    {
        if (!callback || !IsCompatibleGameVersion()) return false;
        RadarPostDraw expected = nullptr;
        if (!g_radarPostDraw.compare_exchange_strong(expected,callback,std::memory_order_acq_rel) &&
            expected != callback)
            return false;
        HookEngine::FrameThreadSitesScope frameSites;
        if (InstallRadarSlot()) return true;
        g_radarPostDraw.store(nullptr,std::memory_order_release);
        Log(L"[HUDFADE] Radar post-draw not installed: render slot unavailable\n");
        return false;
    }
    bool RegisterCommandPanelRenderScope(CommandPanelBeforeRender before, CommandPanelAfterRender after)
    {
        if (!before || !after || !IsCompatibleGameVersion()) return false;
        size_t slot = kMaxCommandScopes;
        for (size_t i = 0; i < kMaxCommandScopes; ++i)
        {
            CommandPanelBeforeRender expected = nullptr;
            if (g_commandBefore[i].compare_exchange_strong(expected, before, std::memory_order_acq_rel) ||
                expected == before)
            {
                slot = i;
                break;
            }
        }
        if (slot >= kMaxCommandScopes)
            return false;
        // The wrapper runs `before` only once `after` is set too.
        g_commandAfter[slot].store(after, std::memory_order_release);
        HookEngine::FrameThreadSitesScope frameSites;
        if (InstallCommandSlot()) return true;
        g_commandBefore[slot].store(nullptr, std::memory_order_release);
        Log(L"[HUDFADE] Command panel render scope not installed: render slot unavailable\n");
        return false;
    }
    bool WantsProductionDamage() noexcept { return g_productionWatch.load(std::memory_order_acquire); }
    void NoteDamage(const void* victim) noexcept
    {
        if (!victim || !g_productionWatch.load(std::memory_order_acquire) || !g_BzrFn_GetPlayerHandle) return;
        __try
        {
            if (!IsProducerObject(victim)) return;
            const int handle = g_BzrFn_GetPlayerHandle();
            const auto* player = static_cast<const uint8_t*>(handle ? GameObjectFromHandleGog(handle) : nullptr);
            if (!player) return;
            // The player's own producers only (actual team of the player's
            // own team, ObjectLayout::kGameObjectActualTeam), so nothing hidden is read.
            const auto* bytes = static_cast<const uint8_t*>(victim);
            if (*reinterpret_cast<const int*>(bytes + ObjectLayout::kGameObjectActualTeam) ==
                *reinterpret_cast<const int*>(player + ObjectLayout::kGameObjectActualTeam))
                g_productionDamaged.store(true,std::memory_order_release);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    bool RadarOnDash() noexcept { return HudOwnership::Claimed(g_dashOwner.load(std::memory_order_acquire),HudOwnership::DashRadar) && !ExternallyOwned(Group::Radar); }
    float RadarDrawOpacity() noexcept { return !ExternallyOwned(Group::Radar) && g_inRadar && g_radarFrame.active ? g_drawOpacity : 1; }
    float BeginDraw(Group group) noexcept
    {
        const float previous = g_drawOpacity;
        if (ExternallyOwned(group)) return previous;
        const bool meter = group == Group::Hull || group == Group::Ammo;
        if (g_ready.load(std::memory_order_acquire) && (!meter || g_metersReady.load(std::memory_order_acquire)) &&
            (group != Group::Radar || g_radarReady.load(std::memory_order_acquire)) && static_cast<size_t>(group) < kGroups)
            g_drawOpacity *= g_opacity[static_cast<size_t>(group)].load(std::memory_order_relaxed);
        return previous;
    }
    void EndDraw(float previous) noexcept { g_drawOpacity = previous; }
    float CurrentDrawOpacity() noexcept { return g_drawOpacity; }
    void ResetMission() noexcept
    {
        AcquireSRWLockExclusive(&g_lock); g_state.Reset(); g_commandInstance = 0;
        g_radarInstance = 0; g_radarOwner = 0; g_radarContacts = {}; ReleaseSRWLockExclusive(&g_lock);
        g_productionDamaged.store(false,std::memory_order_relaxed);
        for (auto& opacity : g_opacity) opacity.store(1,std::memory_order_relaxed);
    }
    bool EnsureNativeHudAdapter()
    {
        if (g_nativeHudReady.load(std::memory_order_acquire))
        {
            if (NativeHud::Runtime::Capabilities() != NativeHud::kAllCapabilities)
                NativeHud::Runtime::SetAdapterCapabilities(NativeHud::kAllCapabilities);
            return true;
        }
        if (!IsCompatibleGameVersion())
        {
            NativeHud::Runtime::SetAdapterCapabilities(0);
            return false;
        }
        HookEngine::FrameThreadSitesScope frameSites;
        if (!InstallStatusSlot() || !InstallMeters())
        {
            NativeHud::Runtime::SetAdapterCapabilities(0);
            return false;
        }
        g_nativeHudReady.store(true, std::memory_order_release);
        NativeHud::Runtime::SetAdapterCapabilities(NativeHud::kAllCapabilities);
        Log(L"[NATIVEHUD] Hull/ammo meter layout adapter qualified (capabilities=0x%X)\n", NativeHud::kAllCapabilities);
        return true;
    }

    bool RegisterStatusRenderOverride(StatusRenderOverride callback)
    {
        if (!callback || !IsCompatibleGameVersion()) return false;
        HookEngine::FrameThreadSitesScope frameSites;
        if (!InstallStatusSlot()) return false;
        g_statusRenderOverride.store(callback, std::memory_order_release);
        return true;
    }

    bool NativeHudMeterVisible(Group group) noexcept
    {
        const auto* plan = ActiveNativePlan(group);
        return !plan || plan->visible;
    }

    bool NativeHudMeterTargetRect(Group group, int& x, int& y, int& w, int& h) noexcept
    {
        const auto* plan = ActiveNativePlan(group);
        if (!plan || !plan->visible || SameRect(plan->source, plan->target)) return false;
        x = plan->target.x;
        y = plan->target.y;
        w = plan->target.w;
        h = plan->target.h;
        return true;
    }

    bool TransformNativeHudLabel(Group group, int& x, int& y, int& w, int& h, uint32_t& flags) noexcept
    {
        const auto* plan = ActiveNativePlan(group);
        if (!plan) return true;
        if (!plan->visible) return false;
        if (SameRect(plan->source, plan->target)) return true;
        double vx = x;
        double vy = y;
        if (flags & 0x10000u) vx -= (w >> 1);
        else if (flags & 0x20000u) vx -= w;
        if (flags & 0x40000u) vy -= (h >> 1);
        else if (flags & 0x80000u) vy -= h;
        NativeHud::Sprite mapped{};
        if (plan->MapSprite({vx, vy, static_cast<double>(w), static_cast<double>(h)}, mapped))
        {
            x = static_cast<int>(std::lround(mapped.x));
            y = static_cast<int>(std::lround(mapped.y));
            w = (std::max)(1, static_cast<int>(std::lround(mapped.w)));
            h = (std::max)(1, static_cast<int>(std::lround(mapped.h)));
            flags &= ~(0x10000u | 0x20000u | 0x40000u | 0x80000u);
        }
        return true;
    }

    bool BeginNativeHudFill(Group group, void* buffer, int& x, int& y, int& w, int& h,
                            int savedPane[4], bool& paneModified) noexcept
    {
        paneModified = false;
        const auto* plan = ActiveNativePlan(group);
        if (!plan) return true;
        if (!plan->visible) return false;
        if (SameRect(plan->source, plan->target)) return true;
        if (!buffer) return false;
        auto* pane = reinterpret_cast<int*>(static_cast<uint8_t*>(buffer) + 8);
        std::memcpy(savedPane, pane, sizeof(int) * 4);
        const NativeHud::Clip clip{pane[0], pane[1], pane[2], pane[3]};
        NativeHud::Clip mappedClip{};
        if (!plan->MapClip(clip, mappedClip)) return false;
        if (mappedClip.left > mappedClip.right || mappedClip.top > mappedClip.bottom) return false;
        NativeHud::Sprite mappedSprite{};
        const NativeHud::Sprite sourceSprite{
            static_cast<double>(clip.left + x),
            static_cast<double>(clip.top + y),
            static_cast<double>(w),
            static_cast<double>(h),
        };
        if (!plan->MapSprite(sourceSprite, mappedSprite)) return false;
        pane[0] = mappedClip.left;
        pane[1] = mappedClip.top;
        pane[2] = mappedClip.right;
        pane[3] = mappedClip.bottom;
        paneModified = true;
        x = static_cast<int>(std::lround(mappedSprite.x)) - mappedClip.left;
        y = static_cast<int>(std::lround(mappedSprite.y)) - mappedClip.top;
        w = (std::max)(1, static_cast<int>(std::lround(mappedSprite.w)));
        h = (std::max)(1, static_cast<int>(std::lround(mappedSprite.h)));
        return true;
    }

    void EndNativeHudFill(void* buffer, const int savedPane[4], bool paneModified) noexcept
    {
        if (!paneModified || !buffer) return;
        std::memcpy(static_cast<uint8_t*>(buffer) + 8, savedPane, sizeof(int) * 4);
    }

    bool ReloadConfig()
    {
        // The HUD sites run on the frame thread only.
        HookEngine::FrameThreadSitesScope frameSites;
        EnsureNativeHudAdapter();
        Settings settings;
        const char* prefixes[] = {"WeaponList", "ScrapHud", "PilotHud", "CommandHud", "HullHud", "AmmoHud", "RadarHud"};
        for (size_t i = 0; i < kGroups; ++i)
        {
            auto& group = settings.groups[i];
            const std::string prefix = prefixes[i];
            TryGetUserConfigBool("Display",(prefix + "Fade").c_str(),group.enabled);
            group.idlePercent = Integer(prefix + "IdleOpacity",i == kCommands ? 0 : 25,0,100);
            group.delayMs = Integer(prefix + "FadeDelay",2500,0,30000);
            group.fadeMs = Integer(prefix + "FadeDuration",500,0,5000);
        }
        TryGetUserConfigBool("Display","RadarCompassAlwaysVisible",settings.radarCompassAlwaysVisible);
        g_keepCompass.store(settings.radarCompassAlwaysVisible,std::memory_order_relaxed);
        AcquireSRWLockExclusive(&g_lock); g_settings = settings; g_state.Reset(); g_commandInstance = 0;
        g_radarInstance = 0; g_radarOwner = 0; g_radarContacts = {}; ReleaseSRWLockExclusive(&g_lock);
        for (auto& opacity : g_opacity) opacity.store(1,std::memory_order_relaxed);
        g_read = true;
        g_resources.store(settings.groups[1].enabled || settings.groups[2].enabled,std::memory_order_relaxed);
        g_productionDamaged.store(false,std::memory_order_relaxed);
        const bool compatible = IsCompatibleGameVersion();
        const bool wantProducers = settings.groups[1].enabled || settings.groups[2].enabled || settings.groups[kCommands].enabled;
        const bool producers = compatible && wantProducers && BindProducers();
        if (compatible && wantProducers && !producers)
            Log(L"[HUDFADE] Producer build-menu pin and producer-damage wake stand down: rows unavailable\n");
        // Published after BindProducers filled the vtables (NoteDamage acquires).
        g_productionWatch.store(producers && settings.groups[kCommands].enabled,std::memory_order_release);
        if (!settings.Active()) { RefreshScrapPilotHudLayout(); return true; }
        if (!compatible) return false;
        const bool installed = InstallForSettings(settings);
        RefreshScrapPilotHudLayout();
        return installed;
    }
    const char* UnavailableReason()
    {
        return !IsCompatibleGameVersion() ? "Unavailable: HUD fading requires Battlezone 98 Redux 2.2.301." : nullptr;
    }
    void Tick()
    {
        // A DLL disappearing without its normal Lua-close callback must not
        // leave stock HUD areas suppressed in later missions.
        if (ExternalOwnership() && !GetModuleHandleW(L"exu.dll")) SetExternalOwnership(0);
        // The HUD sites run on the frame thread only.
        HookEngine::FrameThreadSitesScope frameSites;
        if (!g_read) { ReloadConfig(); return; }
        Settings settings;
        AcquireSRWLockShared(&g_lock); settings = g_settings; ReleaseSRWLockShared(&g_lock);
        if (!settings.Active() || !IsCompatibleGameVersion()) return;
        const uint64_t now = GetTickCount64();
        if (!g_ready.load(std::memory_order_acquire) ||
            (settings.groups[kCommands].enabled && !g_commandsReady.load(std::memory_order_acquire)) ||
            ((settings.groups[static_cast<size_t>(Group::Hull)].enabled || settings.groups[static_cast<size_t>(Group::Ammo)].enabled) &&
             !g_metersReady.load(std::memory_order_acquire)) ||
            (settings.groups[kRadar].enabled && !g_radarReady.load(std::memory_order_acquire)))
        {
            if (now >= g_retry)
            {
                g_retry = now + 1000;
                InstallForSettings(settings);
                RefreshScrapPilotHudLayout();
            }
            if (!g_ready.load(std::memory_order_acquire)) return;
        }
        uint64_t owner = 0;
        std::array<uint64_t,kGroups> values{};
        MeterSample meters;
        const auto ui = ReadShellUiState();
        if (!ui.readable || ui.wrapperActive || ui.screenPresent || !Snapshot(owner,values,meters)) { ResetMission(); return; }
        AcquireSRWLockExclusive(&g_lock);
        // The command renderer owns its own activity sample; stable resource
        // observations must not overwrite input/menu activity recorded there.
        // A producer build menu pins scrap and pilots (the costs it shows).
        const bool resources = settings.groups[static_cast<size_t>(Group::Scrap)].enabled ||
            settings.groups[static_cast<size_t>(Group::Pilots)].enabled;
        const uint32_t pinned = resources && ReadProductionMenu() ? Bit(Group::Scrap) | Bit(Group::Pilots) : 0;
        g_state.Observe(owner,values,now,kSafeFrameGroups,pinned);
        for (size_t i = 0; i < kSafeFrameGroups; ++i)
            g_opacity[i].store(g_state.groups[i].Opacity(settings.groups[i],now),std::memory_order_relaxed);
        for (size_t i = static_cast<size_t>(Group::Hull); i <= static_cast<size_t>(Group::Ammo); ++i)
        {
            auto& activity = g_state.groups[i];
            if (meters.readable)
                activity.Observe(i == static_cast<size_t>(Group::Hull) ? meters.hull : meters.ammo,now,
                    i == static_cast<size_t>(Group::Hull) ? meters.hullWarning : meters.ammoWarning);
            else activity = {};
            g_opacity[i].store(activity.Opacity(settings.groups[i],now),std::memory_order_relaxed);
        }
        ReleaseSRWLockExclusive(&g_lock);
    }
}

// Optional EXU-to-provider bridge. Exported by the actual plugin rather than
// changing the stable loader SDK table. EXU probes this capability explicitly.
extern "C" __declspec(dllexport) uint32_t __cdecl OpenShimSetExternalHudOwnership(uint32_t mask)
{
    try {return BZROpenShim::ContextualHud::SetExternalOwnership(mask);}
    catch (...) {return BZROpenShim::ContextualHud::ExternalOwnership();}
}
extern "C" __declspec(dllexport) uint32_t __cdecl OpenShimGetExternalHudOwnership()
{
    return BZROpenShim::ContextualHud::ExternalOwnership();
}
#if defined(_M_IX86)
#pragma comment(linker,"/EXPORT:OpenShimSetExternalHudOwnership=_OpenShimSetExternalHudOwnership")
#pragma comment(linker,"/EXPORT:OpenShimGetExternalHudOwnership=_OpenShimGetExternalHudOwnership")
#endif
