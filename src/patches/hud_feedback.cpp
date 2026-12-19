#include "hud_feedback.h"
#include "hud_feedback_policy.h"
#include "hud_color_policy.h"
#include "bzr_hooks.h"
#include "career_accuracy.h"
#include "bzr_hooks_internal.h"
#include "bzr_object_layout.h"
#include "bzr_options_ui.h"
#include "contextual_hud.h"
#include "game_state.h"
#include "hook_engine.h"
#include "hud_gauge_overlay.h"
#include "hud_visibility.h"
#include "kill_ticker.h"
#include "local_damage.h"
#include "mp_match_modifiers.h"
#include "offline_display_message.h"
#include "subtitles.h"
#include "subtitles_policy.h"
#include "openshim_events.h"
#include "patcher.h"
#include "shim_log.h"
#include "stock_reticle_fx.h"

#include <Windows.h>
#include <atomic>
#include <intrin.h>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

namespace BZROpenShim::HudFeedback
{
    namespace
    {
        using namespace Hooks;
        using Sprite = void(__cdecl*)(void*, int, int, int, uint32_t, float);
        using Fill = void(__cdecl*)(void*, int, int, int, int, uint32_t, int);
        using Scale = uint64_t(__cdecl*)();
        using Damage = uint32_t(__thiscall*)(void*, void*, uint32_t);
        using GetHandle = int(__thiscall*)(void*);
        using TeamRelation = bool(__thiscall*)(void*, int);
        using GetPlayerObj = void*(__cdecl*)();
        using GetCarrierFn = void*(__thiscall*)(void*);
        using GetWeaponFn = void*(__thiscall*)(void*, int);

        struct ReticleAnchor
        {
            int x = 0;
            int y = 0;
            float sx = 1.0f;
            float sy = 1.0f;
            uint64_t tickMs = 0;
            bool valid = false;
        };

        constexpr size_t kCarrierHardpointMaskOffset = 0x2C;
        constexpr size_t kCarrierSelectedMaskOffset = 0x30;
        constexpr size_t kWeaponClassOffset = 0x08;
        constexpr size_t kWeaponOrdnanceClassOffset = 0x0C;
        constexpr size_t kClassSigOffset = 0x0C;
        constexpr size_t kOrdnanceLifeSpanOffset = 0x50;
        constexpr size_t kOrdnanceShotSpeedOffset = 0x54;
        constexpr int kWeaponSlotCount = 5;
        constexpr uint64_t kReticleAnchorMaxAgeMs = 150;

        SRWLOCK g_stateLock = SRWLOCK_INIT;
        Settings g_settings;
        Pulse g_pulse;
        DamageIndicatorSettings g_incomingSettings;
        IncomingPulses g_incoming;
        ReticleAnchor g_reticleAnchor;
        bool g_configRead = false; // game/UI thread only
        bool g_subscribed = false;
        bool g_drawReady = false;
        uint64_t g_nextInstall = 0;
        std::atomic<bool> g_hitsEnabled{false};
        std::atomic<bool> g_incomingEnabled{false};
        std::atomic<bool> g_killsEnabled{false};
        std::atomic<bool> g_weaponRangeEnabled{false};
        std::atomic<bool> g_needsDraw{false};
        std::atomic<bool> g_damageReady{false};
        uint32_t g_sprite = 0, g_fill = 0, g_scale = 0, g_drawCall = 0, g_reticle = 0;
        uint32_t g_weaponGetPlayer = 0, g_weaponGetCarrier = 0, g_weaponGetWeapon = 0;
        bool g_weaponRangeReady = false;
        bool g_weaponRangeAttempted = false;
        bool g_weaponRangePainterSet = false;
        uint32_t g_cameraRecord = 0, g_viewRecord = 0;
        bool g_cameraReady = false;
        uint32_t g_friendTeam = 0, g_enemyTeam = 0;
        bool g_relationReady = false;
        uint32_t g_tint = 0;
        bool g_ghostReady = false;
        int g_indicatorPlayer = 0; // safe-frame thread only
        uint32_t g_damageSites[4] = {};
        InlineDetour32 g_damageDetours[4] = {};
        std::atomic<uintptr_t> g_originalDamage[4] = {};
        LONG g_drawLog = 1;
        LONG g_hitLogBudget = 8;
        LONG g_incomingLogBudget = 8;

        bool NeedsDamage(const Settings& settings)
        {
            return settings.hits || g_incomingEnabled.load(std::memory_order_relaxed) ||
                g_killsEnabled.load(std::memory_order_relaxed);
        }

        bool InstallCamera()
        {
            if (g_cameraReady) return true;
            const HookEngine::EngineRow rows[] = {
                {"GetCameraRecord", &g_cameraRecord}, {"ViewRecord", &g_viewRecord},
            };
            g_cameraReady = HookEngine::BindEngineRows("Damage indicator camera", rows);
            if (g_cameraReady) Log(L"[HUDFEEDBACK] Incoming damage uses main-view inverse rotation (cockpit/chase only)\n");
            return g_cameraReady;
        }

        bool ReadView(std::array<float, 9>& inverse, int& player) noexcept
        {
            if (!g_cameraReady || !g_BzrFn_GetPlayerHandle) return false;
            __try
            {
                const int mode = *reinterpret_cast<const int*>(g_viewRecord + 8);
                // Cockpit and chase only; auxiliary/cinematic/overview panes
                // must not display another view's incoming-damage information.
                if (mode != 0 && mode != 1) return false;
                player = g_BzrFn_GetPlayerHandle();
                if (!player || !GameObjectFromHandleGog(player)) return false;
                using CameraRecord = const uint8_t*(__cdecl*)();
                const auto* record = reinterpret_cast<CameraRecord>(g_cameraRecord)();
                if (!record) return false;
                std::memcpy(inverse.data(), record + 0x40, sizeof(float) * inverse.size());
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        Settings ReadSettings(Pulse* pulse = nullptr)
        {
            AcquireSRWLockShared(&g_stateLock);
            const Settings settings = g_settings;
            if (pulse) *pulse = g_pulse;
            ReleaseSRWLockShared(&g_stateLock);
            return settings;
        }

        int ReadInteger(const char* key, int fallback, int low, int high)
        {
            std::string text;
            if (!TryGetUserConfigString("Display", key, text)) return fallback;
            char* end = nullptr;
            const long value = std::strtol(text.c_str(), &end, 10);
            if (end == text.c_str() || *end != '\0' || value < low || value > high) return fallback;
            return static_cast<int>(value);
        }

        // Classifies the stock reticle's current object against the local
        // player, using the same native team policy and disguise rule as the
        // radar palette. Any doubt returns None, which keeps the base color.
        Relation ClassifyContact(void* object) noexcept
        {
            if (!g_relationReady || !object || !g_GameObjectGetHandleAddr || !g_BzrFn_GetPlayerHandle) return Relation::None;
            __try
            {
                // Released code treats Reticle+0xAC as a complete GameObject;
                // require its handle to round-trip before reading any field.
                const int handle = reinterpret_cast<GetHandle>(g_GameObjectGetHandleAddr)(object);
                if (!handle || GameObjectFromHandleGog(handle) != object) return Relation::None;
                const int playerHandle = g_BzrFn_GetPlayerHandle();
                void* player = playerHandle ? GameObjectFromHandleGog(playerHandle) : nullptr;
                if (!player || player == object) return Relation::None;
                const auto* bytes = static_cast<const uint8_t*>(object);
                const int team = *reinterpret_cast<const int*>(bytes + ObjectLayout::kGameObjectActualTeam);
                const int perceived = *reinterpret_cast<const int*>(bytes + ObjectLayout::kGameObjectPerceivedTeam);
                // Never reveal a disguised object's real team.
                if (team < 0 || team >= 16 || team != perceived) return Relation::None;
                if (team == 0) return Relation::Neutral;
                if (reinterpret_cast<TeamRelation>(g_enemyTeam)(player, team)) return Relation::Enemy;
                if (reinterpret_cast<TeamRelation>(g_friendTeam)(player, team)) return Relation::Friend;
                return Relation::Neutral;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return Relation::None; }
        }

        // Draws the stock reticle sprite through the native tint mode, which
        // replaces the sprite's palette color (alpha included) with argb.
        void TintedStock(void* viewport, int sprite, int x, int y, uint32_t flags, float scale, uint32_t argb) noexcept
        {
            auto* tint = reinterpret_cast<uint32_t*>(g_tint);
            const uint32_t saved = *tint;
            *tint = argb;
            __try { reinterpret_cast<Sprite>(g_sprite)(viewport, sprite, x, y, (flags & ~7u) | 5u, scale); }
            __finally { *tint = saved; }
        }

        // Called at the one stock main-reticle sprite submission. Its x/y are
        // the engine's projected aim point, not a guessed screen center.
        void __cdecl DrawReticle(void* viewport, int sprite, int x, int y, uint32_t flags, float scale)
        {
            const int stockX = x, stockY = y;
            const auto original = reinterpret_cast<Sprite>(g_sprite);
            // Ctrl+= hidden: no reticle, hit marker or damage arc. The stock
            // switch already skips this draw; this covers a frame where it
            // was set back (a view key) before HudVisibility::Tick ran.
            if (HudVisibility::IsHidden())
                return;
            Pulse pulse;
            const Settings settings = ReadSettings(&pulse);
            DamageIndicatorSettings incomingSettings;
            IncomingPulses incoming;
            AcquireSRWLockShared(&g_stateLock);
            incomingSettings = g_incomingSettings;
            incoming = g_incoming;
            ReleaseSRWLockShared(&g_stateLock);
            const ShellUiState ui = ReadShellUiState();
            if ((!settings.NeedsDraw() && !incomingSettings.enabled) || !ui.readable || ui.wrapperActive || ui.screenPresent)
            {
                original(viewport, sprite, x, y, flags, scale);
                return;
            }

            Rect clip;
            float sx = 0, sy = 0;
            bool contact = false;
            void* contactObject = nullptr;
            bool valid = false;
            __try
            {
                const auto* pane = static_cast<const int*>(viewport);
                clip = {pane[2], pane[3], pane[4], pane[5], 0};
                bool coordinatesValid = true;
                // The stock flags include pane-relative coordinates.
                if ((flags & 0x200000u) != 0)
                {
                    const int64_t px = static_cast<int64_t>(x) + clip.left;
                    const int64_t py = static_cast<int64_t>(y) + clip.top;
                    if (px < -65535 || px > 65535 || py < -65535 || py > 65535)
                    {
                        coordinatesValid = false;
                    }
                    else { x = static_cast<int>(px); y = static_cast<int>(py); }
                }
                const uint64_t pair = reinterpret_cast<Scale>(g_scale)();
                const uint32_t bitsX = static_cast<uint32_t>(pair);
                const uint32_t bitsY = static_cast<uint32_t>(pair >> 32);
                std::memcpy(&sx, &bitsX, sizeof(sx));
                std::memcpy(&sy, &bitsY, sizeof(sy));
                contactObject = *reinterpret_cast<void* const*>(g_reticle + 0xAC);
                contact = contactObject != nullptr;
                valid = coordinatesValid;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {}

            // Display only (contact tint, hit markers, weapon range), so it runs online too.
            const Settings& effective = settings;
            const uint64_t frameNow = GetTickCount64();
            if (valid && settings.weaponRange)
            {
                AcquireSRWLockExclusive(&g_stateLock);
                g_reticleAnchor = {x, y, sx, sy, frameNow, true};
                ReleaseSRWLockExclusive(&g_stateLock);
            }
            const bool hitsOn = settings.hits;
            const float strength = hitsOn ? pulse.Strength(frameNow, settings.hitDurationMs) : 0.0f;
            const float kick = hitsOn ? pulse.Kick(frameNow, settings.hitDurationMs) : 0.0f;
            const int targets = hitsOn ? pulse.Targets(frameNow, settings.hitDurationMs) : 1;
            const Relation relation = valid && effective.reactive && contact ? ClassifyContact(contactObject) : Relation::None;
            const uint32_t markerColor = pulse.ColorFor(frameNow, settings.hitDurationMs, settings.hitColor);
            const float killStrength = hitsOn ? pulse.KillStrength(frameNow, KillDurationMs(settings.hitDurationMs)) : 0.0f;
            const DrawPlan plan = valid
                ? MakeDrawPlan(effective, x, y, sx, sy, clip, contact, strength, relation, kick, targets, markerColor, killStrength) : DrawPlan{};
            if (!plan.replacesStock)
            {
                // The ripple scales about the aim point, so it needs the
                // stock centering bits; otherwise the art would grow from a corner.
                GhostPlan ghost;
                if (valid && hitsOn && (flags & 0x50000u) == 0x50000u)
                {
                    const int ghostMs = GhostDurationMs(settings.hitDurationMs);
                    ghost = MakeGhostPlan(pulse.Progress(frameNow, ghostMs), kick,
                        pulse.Targets(frameNow, ghostMs),
                        pulse.ColorFor(frameNow, ghostMs, settings.hitColor), settings.hitOpacity);
                }
                // Team tint recolors the stock art only through the shader:
                // the native tint would multiply already-colored art to mud.
                const bool tinted = relation == Relation::Friend || relation == Relation::Enemy;
                bool shaded = false;
                if (valid && settings.stockShader && (tinted || ghost.count || ghost.baseScale > 1.0f))
                {
                    StockReticleFx::Frame fx;
                    fx.sprite = sprite; fx.x = stockX; fx.y = stockY; fx.flags = flags; fx.scale = scale;
                    fx.uiScaleX = sx; fx.uiScaleY = sy; fx.ghost = ghost; fx.ringRgb = pulse.ColorFor(frameNow, GhostDurationMs(settings.hitDurationMs), settings.hitColor);
                    fx.tintRgb = RelationColor(relation, 0xFFFFFF); fx.tintAmount = tinted ? 0.85f : 0.0f;
                    fx.flash = 0.5f * kick;
                    shaded = StockReticleFx::Draw(viewport, fx);
                }
                if (!shaded)
                {
                    const float base = scale > 0 && std::isfinite(scale) ? scale : 1.0f;
                    original(viewport, sprite, stockX, stockY, flags, base * ghost.baseScale);
                    for (size_t i = 0; g_ghostReady && i < ghost.count; ++i)
                        TintedStock(viewport, sprite, stockX, stockY, flags, base * ghost.rings[i].scale, ghost.rings[i].argb);
                }
            }
            for (size_t i = 0; i < plan.count; ++i)
            {
                const auto& r = plan.rects[i];
                reinterpret_cast<Fill>(g_fill)(viewport, r.left, r.top, r.right, r.bottom, r.color, 0);
            }
            std::array<float, 9> inverse{};
            int player = 0;
            if (valid && incomingSettings.enabled && ReadView(inverse, player))
            {
                const auto now = GetTickCount64();
                const auto groups = GroupIncomingArcs(incoming, now, incomingSettings.durationMs, player, inverse);
                for (size_t group = 0; group < groups.count; ++group)
                {
                    const auto& entry = groups.entries[group];
                    const auto arcs = MakeDamageIndicatorPlan(incomingSettings, x, y, sx, sy, clip,
                        entry.angle, entry.strength, entry.severity, entry.owners, entry.kick, groups.attackers);
                    for (size_t i = 0; i < arcs.count; ++i)
                    {
                        const auto& r = arcs.rects[i];
                        reinterpret_cast<Fill>(g_fill)(viewport, r.left, r.top, r.right, r.bottom, r.color, 0);
                    }
                }
            }
            if (plan.count && InterlockedExchange(&g_drawLog, 0))
                Log(L"[HUDFEEDBACK] Draw at stock aim point (%d,%d), scale=(%.2f,%.2f), rects=%zu\n",
                    x, y, sx, sy, plan.count);
        }

        bool InstallWeaponRange()
        {
            if (g_weaponRangeReady) return true;
            if (g_weaponRangeAttempted) return false;
            g_weaponRangeAttempted = true;
            const HookEngine::EngineRow rows[] = {
                {"HudFadeGetPlayer", &g_weaponGetPlayer},
                {"HudFadeGetCarrier", &g_weaponGetCarrier},
            };
            const uint32_t weaponAddr = HookEngine::ResolveNamedAddress("Carrier::GetWeapon");
            if (!HookEngine::BindEngineRows("HUD weapon range", rows) || !weaponAddr || !HudGaugeOverlay::Ensure())
                return false;
            g_weaponGetWeapon = weaponAddr;
            g_weaponRangeReady = true;
            Log(L"[HUDFEEDBACK] Active weapon range reticle widget ready\n");
            return true;
        }

        bool ReadActiveWeaponRangeSeh(ActiveWeaponRangeSummary& out) noexcept
        {
            out = ActiveWeaponRangeSummary{};
            __try
            {
                void* player = reinterpret_cast<GetPlayerObj>(static_cast<uintptr_t>(g_weaponGetPlayer))();
                if (!player) return true;
                void* carrier = reinterpret_cast<GetCarrierFn>(static_cast<uintptr_t>(g_weaponGetCarrier))(player);
                if (!carrier) return true;
                const auto* carrierBytes = static_cast<const uint8_t*>(carrier);
                const uint32_t hardpoints = *reinterpret_cast<const uint32_t*>(carrierBytes + kCarrierHardpointMaskOffset);
                const uint32_t selected = *reinterpret_cast<const uint32_t*>(carrierBytes + kCarrierSelectedMaskOffset);
                const uint32_t activeMask = hardpoints & selected;
                if (activeMask == 0) return true;
                const auto getWeapon = reinterpret_cast<GetWeaponFn>(static_cast<uintptr_t>(g_weaponGetWeapon));
                for (int slot = 0; slot < kWeaponSlotCount; ++slot)
                {
                    if ((activeMask & (1u << slot)) == 0) continue;
                    const auto* weapon = static_cast<const uint8_t*>(getWeapon(carrier, slot));
                    if (!weapon) continue;
                    const auto* weaponClass = *reinterpret_cast<const uint8_t* const*>(weapon + kWeaponClassOffset);
                    const auto* ordnance = *reinterpret_cast<const uint8_t* const*>(weapon + kWeaponOrdnanceClassOffset);
                    if (!weaponClass || !ordnance) continue;
                    const uint32_t weaponSig = *reinterpret_cast<const uint32_t*>(weaponClass + kClassSigOffset);
                    const uint32_t ordnanceSig = *reinterpret_cast<const uint32_t*>(ordnance + kClassSigOffset);
                    if (!IsDirectFireRangeWeapon(weaponSig, ordnanceSig)) continue;
                    const float lifeSpan = *reinterpret_cast<const float*>(ordnance + kOrdnanceLifeSpanOffset);
                    const float shotSpeed = *reinterpret_cast<const float*>(ordnance + kOrdnanceShotSpeedOffset);
                    out.Add(ComputeDirectFireMeters(shotSpeed, lifeSpan));
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                out = ActiveWeaponRangeSummary{};
                return false;
            }
        }

        bool PaintWeaponRange(const HudGaugeOverlay::Frame& frame) noexcept
        {
            if (!g_weaponRangeEnabled.load(std::memory_order_relaxed) || !g_weaponRangeReady)
                return true;
            const ShellUiState ui = ReadShellUiState();
            if (!ui.readable || ui.wrapperActive || ui.screenPresent)
                return true;

            ReticleAnchor anchor;
            uint32_t textRgb = 0xFFFFFFu;
            int opacity = 100;
            AcquireSRWLockShared(&g_stateLock);
            anchor = g_reticleAnchor;
            textRgb = g_settings.color & 0xFFFFFFu;
            opacity = g_settings.opacity;
            ReleaseSRWLockShared(&g_stateLock);

            const uint64_t now = GetTickCount64();
            if (!anchor.valid || now < anchor.tickMs || now - anchor.tickMs > kReticleAnchorMaxAgeMs)
                return true;

            ActiveWeaponRangeSummary summary;
            if (!ReadActiveWeaponRangeSeh(summary))
                return false;
            char label[32] = {};
            if (!FormatWeaponRangeLabel(summary, label, sizeof(label)))
                return true;
            static char s_lastLoggedLabel[32] = {};
            if (std::strcmp(label, s_lastLoggedLabel) != 0)
            {
                std::memcpy(s_lastLoggedLabel, label, sizeof(label));
                Log(L"[HUDFEEDBACK] weapon range readout: %hs\n", label);
            }

            float textW = 0.0f, textH = 0.0f;
            __try { frame.measure(frame.style, label, &textW, &textH); }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }

            const WeaponRangeBox box = ComputeWeaponRangeBox(
                anchor.x, anchor.y, anchor.sx, anchor.sy, textW, textH, frame.viewW, frame.viewH);
            const uint32_t alpha = static_cast<uint32_t>(std::clamp(opacity, 25, 100) * 255 / 100);
            const uint32_t textArgb = (alpha << 24) | textRgb;
            const uint32_t panelAlpha = (alpha * 140u) / 255u;
            const uint32_t panelArgb = (panelAlpha << 24) | 0x000000u;
            return HudGaugeOverlay::DrawPanelText(
                frame, box.x1, box.y1, box.x2, box.y2, panelArgb,
                box.textX, box.textY, label, textArgb, 0);
        }

        bool InstallDraw()
        {
            if (g_drawReady) return true;
            const HookEngine::EngineRow rows[] = {
                {"HudFeedbackReticleCall", &g_drawCall}, {"HudFeedbackSprite", &g_sprite},
                {"HudFillRect", &g_fill}, {"HudFeedbackScale", &g_scale}, {"ReticleGlobal", &g_reticle},
            };
            if (!HookEngine::BindEngineRows("HUD feedback draw", rows)) return false;
            // Optional: team tint stands down alone if these rows fail.
            const HookEngine::EngineRow relationRows[] = {
                {"HudPaletteFriendTeam", &g_friendTeam}, {"HudPaletteEnemyTeam", &g_enemyTeam},
            };
            g_relationReady = HookEngine::BindEngineRows("Reticle team tint", relationRows);
            // Optional: the stock-art hit ripple stands down alone without the tint global.
            const HookEngine::EngineRow ghostRows[] = { {"HudPaletteSpriteTint", &g_tint} };
            g_ghostReady = HookEngine::BindEngineRows("Stock reticle ripple", ghostRows);
            g_drawReady = RedirectCallTarget(g_drawCall, g_sprite, reinterpret_cast<uintptr_t>(DrawReticle));
            if (g_drawReady) Log(L"[HUDFEEDBACK] Stock main-reticle draw adapter installed (team tint %ls, ripple %ls)\n",
                g_relationReady ? L"ready" : L"unavailable", g_ghostReady ? L"ready" : L"unavailable");
            return g_drawReady;
        }

        struct DamageContext
        {
            DamageSample sample;
            void* object = nullptr;
            bool localVictim = false;
            bool hasDirection = false;
            Direction direction;
            // Kill ticker: runs in every session, network games included.
            bool kills = false;
            bool alliedVictim = false;
            KillTicker::DamageKind kind = KillTicker::DamageKind::Craft;
            char odf[KillTicker::kOdfChars + 1] = {};
        };

        // True when the victim is on the local player's team or an allied
        // team. The player object is the attacker here. Unreadable or
        // out-of-range teams count as allied, so doubt never adds a line.
        bool IsAlliedVictim(void* player, const void* victim) noexcept
        {
            __try
            {
                const int victimTeam = *reinterpret_cast<const int*>(
                    static_cast<const uint8_t*>(victim) + ObjectLayout::kGameObjectActualTeam);
                const int playerTeam = *reinterpret_cast<const int*>(
                    static_cast<const uint8_t*>(player) + ObjectLayout::kGameObjectActualTeam);
                if (victimTeam < 0 || victimTeam >= 16) return true;
                if (victimTeam == 0) return false; // neutral
                if (victimTeam == playerTeam) return true;
                return g_relationReady && reinterpret_cast<TeamRelation>(g_friendTeam)(player, victimTeam);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return true; }
        }

        // Career accuracy: is this team friendly to the local player? Asked
        // only for a recorded shot; no relation row means same-team only.
        bool AccuracyTeamAllied(int team) noexcept
        {
            if (!g_relationReady || !g_BzrFn_GetPlayerHandle) return false;
            __try
            {
                void* const player = GameObjectFromHandleGog(g_BzrFn_GetPlayerHandle());
                return player && reinterpret_cast<TeamRelation>(g_friendTeam)(player, team);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        DamageContext BeforeDamage(void* receiver, void* damage, KillTicker::DamageKind kind) noexcept
        {
            DamageContext context;
            // Hit markers, incoming arcs and the kill ticker run in every
            // session; the ticker applies its own stricter online rules.
            const bool singlePlayer = IsSinglePlayerSession();
            const bool wantHits = g_hitsEnabled.load(std::memory_order_relaxed);
            const bool wantIncoming = g_incomingEnabled.load(std::memory_order_relaxed);
            const bool wantKills = g_killsEnabled.load(std::memory_order_relaxed);
            if (!g_damageReady.load(std::memory_order_acquire) ||
                (!wantHits && !wantIncoming && !wantKills) ||
                !receiver || !damage || !g_GameObjectGetHandleAddr ||
                !g_BzrFn_GetPlayerHandle || !g_BzrFn_ResolveObj76GameObject)
                return context;
            // In a network game the kill ticker must also see other
            // attackers' hits, to know whose hit was last.
            const bool observeAll = wantKills && !singlePlayer;
            __try
            {
                // All four qualified DamageAlloc entries receive the
                // distributedObject subobject, +0x18 from the complete object.
                context.object = static_cast<uint8_t*>(receiver) - 0x18;
                auto* const* fields = static_cast<void* const*>(damage);
                if (!fields[0] || !fields[1] || fields[0] == fields[1]) return {};
                void* attacker = g_BzrFn_ResolveObj76GameObject(fields[0]);
                if (!attacker) return {};
                const auto get = reinterpret_cast<GetHandle>(g_GameObjectGetHandleAddr);
                context.sample.attacker = get(attacker);
                const int player = g_BzrFn_GetPlayerHandle();
                context.sample.localAttacker = context.sample.attacker == player;
                context.sample.victim = get(context.object);
                context.localVictim = player != 0 && context.sample.victim == player;
                if (!context.sample.attacker || (!context.sample.localAttacker && !context.localVictim && !observeAll) ||
                    GameObjectFromHandleGog(context.sample.attacker) != attacker ||
                    GameObjectFromHandleGog(context.sample.victim) != context.object) return {};
                if (context.localVictim && wantIncoming)
                {
                    float source[3]{}, victim[3]{};
                    if (TryGetGameObjectWorldPosition(attacker, source) && TryGetGameObjectWorldPosition(context.object, victim))
                    {
                        context.direction = {source[0] - victim[0], source[1] - victim[1], source[2] - victim[2]};
                        context.hasDirection = Normalize(context.direction);
                    }
                }
                context.sample.before = *reinterpret_cast<const float*>(static_cast<const uint8_t*>(context.object) + 0x200);
                context.sample.weaponSource = true;
                context.sample.singlePlayer = singlePlayer;
                context.kills = wantKills;
                context.kind = kind;
                if (wantKills && context.sample.localAttacker)
                {
                    context.alliedVictim = IsAlliedVictim(attacker, context.object);
                    TryGetCraftOdfName(context.object, context.odf, sizeof(context.odf));
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return {}; }
            return context;
        }

        void AfterDamage(DamageContext context) noexcept
        {
            if ((!context.sample.localAttacker && !context.localVictim && !context.kills) || !context.object) return;
            __try
            {
                context.sample.sameLifetime = GameObjectFromHandleGog(context.sample.victim) == context.object;
                if (!context.sample.sameLifetime) return;
                context.sample.after = *reinterpret_cast<const float*>(static_cast<const uint8_t*>(context.object) + 0x200);
                context.localVictim = context.localVictim && g_BzrFn_GetPlayerHandle &&
                    context.sample.victim == g_BzrFn_GetPlayerHandle();
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return; }
            if (context.kills)
            {
                KillTicker::KillSample kill;
                kill.victim = context.sample.victim;
                kill.attacker = context.sample.attacker;
                kill.before = context.sample.before;
                kill.after = context.sample.after;
                kill.sameLifetime = context.sample.sameLifetime;
                kill.localAttacker = context.sample.localAttacker;
                kill.alliedVictim = context.alliedVictim;
                kill.kind = context.kind;
                KillTicker::NoteDamage(kill, context.odf, context.sample.singlePlayer);
            }
            if (g_hitsEnabled.load(std::memory_order_relaxed) && ConfirmsHit(context.sample))
                PublishSimEvent(OpenShimEventType::SimDamageApplied, context.sample.victim, context.sample.attacker,
                    IsKillshot(context.sample) ? 1 : 0, 1);
            if (g_incomingEnabled.load(std::memory_order_relaxed) && context.hasDirection &&
                ConfirmsIncoming(context.sample, context.localVictim))
            {
                // Copy values only; no object pointer survives this callback.
                // Fixed storage, no allocation and no rendering in the hook.
                AcquireSRWLockExclusive(&g_stateLock);
                if (g_incomingSettings.enabled)
                    g_incoming.Add(GetTickCount64(), g_incomingSettings.durationMs,
                        context.sample.victim, context.sample.attacker, context.direction, context.sample.before - context.sample.after);
                ReleaseSRWLockExclusive(&g_stateLock);
                // Budgeted decision log (a few lines per mission).
                if (InterlockedDecrement(&g_incomingLogBudget) >= 0)
                    Log(L"[HUDFEEDBACK] Incoming arc recorded victim=0x%x attacker=0x%x sp=%d\n",
                        static_cast<unsigned>(context.sample.victim), static_cast<unsigned>(context.sample.attacker),
                        context.sample.singlePlayer ? 1 : 0);
            }
        }

        // MP match modifiers (#1107): DAMAGE::value (+0x0C, pinned by the
        // MpModsDamageValueRead row) is scaled once per DAMAGE while it is in
        // flight and restored afterwards, since the caller may reuse it for
        // the next splash receiver. A nested call with the same DAMAGE
        // (Building forwards through slot 0x38) is not scaled again; a nested
        // call with another DAMAGE (a chain explosion) is. Game thread only;
        // ResetMission clears the list in case an SEH unwind skipped a
        // destructor.
        constexpr int kMaxScaledDamage = 8;
        void* g_scaledDamage[kMaxScaledDamage] = {};
        int g_scaledDamageCount = 0;
        class MatchDamageScale
        {
        public:
            explicit MatchDamageScale(void* damage)
            {
                if (!damage || g_scaledDamageCount >= kMaxScaledDamage) return;
                for (int i = 0; i < g_scaledDamageCount; ++i)
                    if (g_scaledDamage[i] == damage) return;
                const float k = MatchModifiers::DamageEntryScale();
                if (k == 1.0f) return;
                g_scaledDamage[g_scaledDamageCount++] = damage;
                m_value = reinterpret_cast<float*>(static_cast<uint8_t*>(damage) + 0x0C);
                m_before = *m_value;
                *m_value = m_before * k;
            }
            ~MatchDamageScale()
            {
                if (!m_value) return;
                *m_value = m_before;
                if (g_scaledDamageCount > 0) --g_scaledDamageCount;
            }
            MatchDamageScale(const MatchDamageScale&) = delete;
            MatchDamageScale& operator=(const MatchDamageScale&) = delete;
        private:
            float* m_value = nullptr;
            float m_before = 0.0f;
        };

        template<size_t Index>
        uint32_t __fastcall DamageHook(void* receiver, void*, void* damage, uint32_t argument)
        {
            auto address = g_originalDamage[Index].load(std::memory_order_acquire);
            while (!address) { YieldProcessor(); address = g_originalDamage[Index].load(std::memory_order_acquire); }
            const auto original = reinterpret_cast<Damage>(address);
            // Scaled before the HUD's before-sample so its confirmation sees
            // the value the engine applies.
            const MatchDamageScale matchScale(damage);
            // Command-fade wake on producer damage; receiver is the
            // distributedObject subobject, complete object at -0x18.
            if (receiver) ContextualHud::NoteDamage(static_cast<const uint8_t*>(receiver) - 0x18);
            // Career accuracy: powerups are not targets.
            if constexpr (Index != 3)
                if (receiver) CareerAccuracy::NoteDamage(static_cast<const uint8_t*>(receiver) - 0x18, damage);
            const DamageContext context = BeforeDamage(receiver, damage, static_cast<KillTicker::DamageKind>(Index));
            if constexpr (Index == 1)
            {
                // Craft only: the localized damage scorch keeps the hit point
                // of bullet and splash damage (its caller's return address).
                const LocalDamage::CraftCapture scorch = LocalDamage::BeforeCraftDamage(
                    receiver, damage, argument, reinterpret_cast<uintptr_t>(_ReturnAddress()));
                const uint32_t result = original(receiver, damage, argument);
                LocalDamage::AfterCraftDamage(scorch);
                AfterDamage(context);
                return result;
            }
            else
            {
                const uint32_t result = original(receiver, damage, argument);
                AfterDamage(context);
                return result;
            }
        }

        bool InstallDamage()
        {
            if (g_damageReady.load(std::memory_order_acquire)) return true;
            ResolveLocalPlayerLookupForVerifiedGogBuild();
            const HookEngine::EngineRow rows[] = {
                {"HudFeedbackBuildingDamage", &g_damageSites[0]}, {"HudFeedbackCraftDamage", &g_damageSites[1]},
                {"HudFeedbackPersonDamage", &g_damageSites[2]}, {"HudFeedbackPowerupDamage", &g_damageSites[3]},
            };
            if (!g_GameObjectGetHandleAddr || !g_BzrFn_GetPlayerHandle || !g_BzrFn_ResolveObj76GameObject ||
                !HookEngine::BindEngineRows("HUD damage confirmation", rows)) return false;
            if (!g_relationReady)
            {
                // Optional: the kill ticker's allied-victim filter falls back
                // to same-team only if these rows fail.
                const HookEngine::EngineRow relationRows[] = {
                    {"HudPaletteFriendTeam", &g_friendTeam}, {"HudPaletteEnemyTeam", &g_enemyTeam},
                };
                g_relationReady = HookEngine::BindEngineRows("Kill ticker team filter", relationRows);
            }
            CareerAccuracy::SetTeamRelation(AccuracyTeamAllied);
            void* const hooks[] = {reinterpret_cast<void*>(DamageHook<0>), reinterpret_cast<void*>(DamageHook<1>),
                reinterpret_cast<void*>(DamageHook<2>), reinterpret_cast<void*>(DamageHook<3>)};
            static const uint8_t expected[4][9] = {
                {0x55,0x8B,0xEC,0x81,0xEC,0xE0,0,0,0}, {0x55,0x8B,0xEC,0x81,0xEC,0xB4,1,0,0},
                {0x55,0x8B,0xEC,0x81,0xEC,0x80,0,0,0}, {0x55,0x8B,0xEC,0x81,0xEC,0xD8,0,0,0},
            };
            for (size_t i = 0; i < 4; ++i)
            {
                if (!InstallInlineDetour32(g_damageDetours[i], g_damageSites[i], hooks[i], 9, expected[i], 9)) return false;
                g_originalDamage[i].store(reinterpret_cast<uintptr_t>(g_damageDetours[i].trampoline), std::memory_order_release);
            }
            g_damageReady.store(true, std::memory_order_release);
            Log(L"[HUDFEEDBACK] Post-damage confirmation adapters installed (hits/arcs/kill ticker all sessions)\n");
            return true;
        }

        void EventSink(const OpenShimEvent& event, void*)
        {
            const auto type = static_cast<OpenShimEventType>(event.type);
            if (type == OpenShimEventType::SimSessionStarted || type == OpenShimEventType::SimSessionEnded)
                ResetMission();
            if (type != OpenShimEventType::SimDamageApplied || !g_hitsEnabled.load(std::memory_order_relaxed) ||
                SimEventArg(event, 3) == 0) return;
            const Settings settings = ReadSettings();
            const uint64_t now = GetTickCount64();
            if (now < event.tickMs || now - event.tickMs >= static_cast<uint64_t>(settings.hitDurationMs)) return;
            const auto ui = ReadShellUiState();
            if (!ui.readable || ui.wrapperActive || ui.screenPresent) return;
            AcquireSRWLockExclusive(&g_stateLock);
            g_pulse.Start(event.tickMs, SimEventArg(event, 0), SimEventArg(event, 2) != 0);
            ReleaseSRWLockExclusive(&g_stateLock);
            if (InterlockedDecrement(&g_hitLogBudget) >= 0)
                Log(L"[HUDFEEDBACK] Confirmed player hit victim=%d attacker=%d sp=%d\n", SimEventArg(event, 0), SimEventArg(event, 1),
                    IsSinglePlayerSession() ? 1 : 0);
        }
    }

    Settings PreviewSettings() { return ReadSettings(); }

    DamageIndicatorSettings PreviewDamageSettings()
    {
        AcquireSRWLockShared(&g_stateLock);
        const auto settings = g_incomingSettings;
        ReleaseSRWLockShared(&g_stateLock);
        return settings;
    }

    bool ReloadConfig()
    {
        // The HUD and damage sites run on the frame thread only.
        HookEngine::FrameThreadSitesScope frameSites;
        Settings settings;
        std::string text;
        if (TryGetUserConfigString("Display", "ReticleStyle", text)) settings.style = ParseStyle(text);
        if (TryGetUserConfigString("Display", "ReticleColor", text)) settings.color = ParseColor(text);
        if (TryGetUserConfigString("Display", "HitMarkerColor", text)) settings.hitColor = ParseColor(text);
        settings.hitSizePercent = ReadInteger("HitMarkerSize", 100, 50, 200);
        settings.hitOpacity = ReadInteger("HitMarkerOpacity", 100, 25, 100);
        settings.sizePercent = ReadInteger("ReticleSize", 100, 50, 200);
        settings.thickness = ReadInteger("ReticleThickness", 2, 1, 3);
        settings.opacity = ReadInteger("ReticleOpacity", 100, 25, 100);
        settings.hitDurationMs = ReadInteger("HitMarkerDuration", 120, 60, 400);
        TryGetUserConfigBool("Display", "ReticleOutline", settings.outline);
        TryGetUserConfigBool("Display", "ReactiveReticle", settings.reactive);
        TryGetUserConfigBool("Display", "ReticleWeaponRange", settings.weaponRange);
        TryGetUserConfigBool("Display", "HitMarkers", settings.hits);
        TryGetUserConfigBool("Display", "StockReticleShader", settings.stockShader);
        DamageIndicatorSettings incoming;
        TryGetUserConfigBool("Display", "DamageIndicators", incoming.enabled);
        if (TryGetUserConfigString("Display", "DamageIndicatorColor", text))
            if (const auto color = HudColors::Parse(text)) incoming.color = *color;
        incoming.sizePercent = ReadInteger("DamageIndicatorSize", 100, 50, 200);
        incoming.opacity = ReadInteger("DamageIndicatorOpacity", 75, 25, 100);
        incoming.durationMs = ReadInteger("DamageIndicatorDuration", 600, 150, 2000);
        bool kills = false;
        TryGetUserConfigBool("Display", "KillTicker", kills);
        bool offlineMessages = false;
        TryGetUserConfigBool("Display", "OfflineDisplayMessage", offlineMessages);
        bool subtitles = false, subtitleBackground = true;
        TryGetUserConfigBool("Display", "Subtitles", subtitles);
        TryGetUserConfigBool("Display", "SubtitleBackground", subtitleBackground);
        const float subtitleScale =
            TryGetUserConfigString("Display", "SubtitleSize", text) ? Subtitles::ParseSize(text) : 1.0f;
        const int subtitleOpacity = subtitleBackground ? ReadInteger("SubtitleOpacity", 65, 0, 100) : 0;
        AcquireSRWLockExclusive(&g_stateLock);
        g_settings = settings;
        g_pulse.Reset();
        g_incomingSettings = incoming;
        g_incoming.Reset();
        g_reticleAnchor = ReticleAnchor{};
        ReleaseSRWLockExclusive(&g_stateLock);
        g_hitsEnabled.store(settings.hits, std::memory_order_relaxed);
        g_incomingEnabled.store(incoming.enabled, std::memory_order_relaxed);
        g_weaponRangeEnabled.store(settings.weaponRange, std::memory_order_relaxed);
        g_needsDraw.store(settings.NeedsDraw() || incoming.enabled, std::memory_order_relaxed);
        g_configRead = true;
        InterlockedExchange(&g_drawLog, 1);
        // The kill ticker is published before the damage adapters can see
        // it, so the first qualified kill already has somewhere to go.
        const bool compatible = IsCompatibleGameVersion();
        const bool killsReady = KillTicker::Configure(kills && compatible);
        g_killsEnabled.store(kills && killsReady, std::memory_order_relaxed);
        const bool offlineReady = OfflineDisplayMessage::Configure(offlineMessages && compatible);
        const bool subtitlesReady = Subtitles::Configure(subtitles && compatible, subtitleScale, subtitleOpacity);
        if (settings.weaponRange && compatible)
        {
            if (InstallWeaponRange() && !g_weaponRangePainterSet)
            {
                HudGaugeOverlay::SetPainter(HudGaugeOverlay::Slot::WeaponRange, &PaintWeaponRange);
                g_weaponRangePainterSet = true;
            }
        }
        else if (g_weaponRangePainterSet)
        {
            HudGaugeOverlay::SetPainter(HudGaugeOverlay::Slot::WeaponRange, nullptr);
            g_weaponRangePainterSet = false;
        }
        if (NeedsDamage(settings) && !g_subscribed) g_subscribed = SubscribeEvents(EventSink, nullptr);
        if (!NeedsDamage(settings) && g_subscribed) { UnsubscribeEvents(EventSink, nullptr); g_subscribed = false; }
        const bool needsReticle = settings.NeedsDraw() || incoming.enabled;
        if (!needsReticle && !kills) return (!offlineMessages || offlineReady) && (!subtitles || subtitlesReady);
        if (!compatible) return false;
        bool ok = !needsReticle || ((!incoming.enabled || InstallCamera()) && InstallDraw());
        ok = ok && (!NeedsDamage(settings) || (g_subscribed && InstallDamage()));
        return ok && (!kills || killsReady) && (!offlineMessages || offlineReady) && (!subtitles || subtitlesReady);
    }

    bool DamageEntryReady()
    {
        return g_damageReady.load(std::memory_order_acquire);
    }

    const char* UnavailableReason()
    {
        return !IsCompatibleGameVersion()
            ? "Unavailable: reticle feedback requires Battlezone 98 Redux 2.2.301." : nullptr;
    }

    void Tick()
    {
        // The HUD and damage sites run on the frame thread only.
        HookEngine::FrameThreadSitesScope frameSites;
        if (!g_configRead) { ReloadConfig(); return; }
        const bool kills = g_killsEnabled.load(std::memory_order_relaxed);
        if (kills) KillTicker::Tick();
        Subtitles::Tick();
        const bool needsReticle = g_needsDraw.load(std::memory_order_relaxed);
        // The command fade's producer-damage wake and the localized damage
        // scorch need the damage adapters alone (no event subscription, no
        // reticle draw).
        const bool production = ContextualHud::WantsProductionDamage() || LocalDamage::WantsDamage() ||
            CareerAccuracy::WantsDamage() || MatchModifiers::WantsDamageEntry();
        // Shots count only once the damage adapters can credit their hits.
        if (g_damageReady.load(std::memory_order_acquire)) CareerAccuracy::Tick();
        if (!needsReticle && !kills && !production) return;
        const Settings settings = ReadSettings();
        if (!IsCompatibleGameVersion()) return;
        if (g_incomingEnabled.load(std::memory_order_relaxed))
        {
            std::array<float, 9> inverse{};
            int player = 0;
            if (!ReadView(inverse, player)) player = 0;
            if (player != g_indicatorPlayer || !player)
            {
                AcquireSRWLockExclusive(&g_stateLock);
                g_incoming.Reset();
                ReleaseSRWLockExclusive(&g_stateLock);
                g_indicatorPlayer = player;
            }
        }
        if ((!needsReticle || (g_drawReady && (!g_incomingEnabled.load(std::memory_order_relaxed) || g_cameraReady))) &&
            (!(NeedsDamage(settings) || production) || g_damageReady.load(std::memory_order_acquire))) return;
        const uint64_t now = GetTickCount64();
        if (now < g_nextInstall) return;
        g_nextInstall = now + 1000;
        if (needsReticle)
        {
            if (g_incomingEnabled.load(std::memory_order_relaxed) && !InstallCamera()) return;
            if (!InstallDraw()) return;
        }
        if ((NeedsDamage(settings) && g_subscribed) || production) InstallDamage();
    }

    void ResetMission() noexcept
    {
        g_scaledDamageCount = 0;
        StockReticleFx::Invalidate();
        KillTicker::ResetMission();
        CareerAccuracy::ResetMission();
        OfflineDisplayMessage::ResetMission();
        Subtitles::ResetMission();
        AcquireSRWLockExclusive(&g_stateLock);
        g_pulse.Reset();
        g_incoming.Reset();
        g_reticleAnchor = ReticleAnchor{};
        ReleaseSRWLockExclusive(&g_stateLock);
        InterlockedExchange(&g_hitLogBudget, 8);
        InterlockedExchange(&g_incomingLogBudget, 8);
    }
}
