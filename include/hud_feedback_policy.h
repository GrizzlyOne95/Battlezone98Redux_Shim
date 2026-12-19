#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <string_view>

namespace BZROpenShim::HudFeedback
{
    enum class Style { Stock, Cross, Dot, CrossDot };

    struct Settings
    {
        Style style = Style::Stock;
        uint32_t color = 0xFFFFFFFFu;
        int sizePercent = 100;
        int thickness = 2;
        int opacity = 100;
        bool outline = false;
        bool reactive = false;
        bool hits = false;
        int hitDurationMs = 120;
        uint32_t hitColor = 0xFFFFFFFFu;
        int hitSizePercent = 100;
        int hitOpacity = 100;
        // Stock-style reticle effects through the runtime shader material;
        // off falls back to the sprite-only ripple.
        bool stockShader = true;
        // Optional small active direct-fire weapon range readout near the reticle.
        bool weaponRange = false;
        bool NeedsDraw() const { return style != Style::Stock || reactive || hits || weaponRange; }
    };

    inline bool TokenEquals(std::string_view a, std::string_view b)
    {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
        {
            const char c = a[i] >= 'A' && a[i] <= 'Z' ? static_cast<char>(a[i] + ('a' - 'A')) : a[i];
            const char d = b[i] >= 'A' && b[i] <= 'Z' ? static_cast<char>(b[i] + ('a' - 'A')) : b[i];
            if (c != d) return false;
        }
        return true;
    }

    inline Style ParseStyle(std::string_view text)
    {
        if (TokenEquals(text, "Cross")) return Style::Cross;
        if (TokenEquals(text, "Dot")) return Style::Dot;
        if (TokenEquals(text, "CrossDot")) return Style::CrossDot;
        return Style::Stock;
    }

    inline uint32_t ParseColor(std::string_view text)
    {
        if (TokenEquals(text, "Green")) return 0xFF40FF40u;
        if (TokenEquals(text, "Cyan")) return 0xFF40FFFFu;
        if (TokenEquals(text, "Amber")) return 0xFFFFC040u;
        return 0xFFFFFFFFu;
    }

    struct DamageSample
    {
        int victim = 0;
        int attacker = 0;
        float before = 0;
        float after = 0;
        bool sameLifetime = false;
        bool localAttacker = false;
        bool weaponSource = false;
        // Real session type, read by the kill ticker only; hit and arc
        // confirmation do not depend on it (they run online too).
        bool singlePlayer = false;
    };

    inline bool ConfirmsHit(const DamageSample& s)
    {
        return s.localAttacker && s.weaponSource && s.sameLifetime &&
            s.victim != 0 && s.attacker != 0 && s.victim != s.attacker &&
            std::isfinite(s.before) && std::isfinite(s.after) &&
            s.before > 0.0f && s.after < s.before;
    }

    // A confirmed hit that took the victim from alive to dead.
    inline bool IsKillshot(const DamageSample& s) { return ConfirmsHit(s) && s.after <= 0.0f; }

    // Killshot marker colour (ARGB, same order as hitColor).
    inline constexpr uint32_t kKillColor = 0xFFFF3228u;

    // A kill is drawn over the victim's explosion, so its marker stays up
    // longer than a normal hit's whatever HitMarkerDuration says.
    inline int KillDurationMs(int hitDurationMs) { return std::max(hitDurationMs, 1000); }

    // How the local player relates to the stock reticle's current object.
    // None means no classification (no contact, ambiguous or disguised).
    enum class Relation { None, Neutral, Friend, Enemy };

    inline constexpr uint32_t kFriendColor = 0xFF40FF40u;
    inline constexpr uint32_t kEnemyColor = 0xFFFF4040u;

    inline uint32_t RelationColor(Relation relation, uint32_t fallback)
    {
        if (relation == Relation::Friend) return kFriendColor;
        if (relation == Relation::Enemy) return kEnemyColor;
        return fallback;
    }

    struct Pulse
    {
        uint64_t started = 0;
        bool active = false;
        // Kill flash window; a later non-kill hit never shortens or clears it.
        uint64_t killStarted = 0;
        bool killActive = false;
        // Distinct victims confirmed recently, so splash hitting several
        // objects reads larger than one. Full handles; never object pointers.
        std::array<int, 8> victims{};
        std::array<uint64_t, 8> victimTicks{};
        void Start(uint64_t now) { started = now; active = true; }
        void Start(uint64_t now, int victim, bool kill)
        {
            if (kill) { killStarted = now; killActive = true; }
            Start(now, victim);
        }
        void Start(uint64_t now, int victim)
        {
            Start(now);
            if (!victim) return;
            size_t slot = 0;
            for (size_t i = 0; i < victims.size(); ++i)
            {
                if (victims[i] == victim) { slot = i; break; }
                if (victimTicks[i] < victimTicks[slot]) slot = i;
            }
            victims[slot] = victim;
            victimTicks[slot] = now;
        }
        void Reset() { active = false; killActive = false; victims = {}; victimTicks = {}; }
        bool KillFlash(uint64_t now, int durationMs) const
        {
            return killActive && durationMs > 0 && now >= killStarted &&
                now - killStarted < static_cast<uint64_t>(durationMs);
        }
        uint32_t ColorFor(uint64_t now, int durationMs, uint32_t normal) const
        {
            return KillFlash(now, durationMs) ? kKillColor : normal;
        }
        // Full for two thirds of the kill window, then fading; 0 when idle.
        float KillStrength(uint64_t now, int durationMs) const
        {
            if (!KillFlash(now, durationMs)) return 0;
            return std::min(1.0f, 3.0f * (1.0f - static_cast<float>(now - killStarted) / durationMs));
        }
        float Strength(uint64_t now, int durationMs) const
        {
            if (!active || now < started || durationMs <= 0) return 0;
            const uint64_t elapsed = now - started;
            if (elapsed >= static_cast<uint64_t>(durationMs)) return 0;
            return std::min(1.0f, 2.0f * (1.0f - static_cast<float>(elapsed) / durationMs));
        }
        // 1 at the confirming hit, easing to 0 over the first 45 percent of
        // the duration: the marker pops outward and settles while it holds.
        float Kick(uint64_t now, int durationMs) const
        {
            if (!active || now < started || durationMs <= 0) return 0;
            const float progress = static_cast<float>(now - started) / durationMs;
            if (progress >= 0.45f) return 0;
            const float k = 1.0f - progress / 0.45f;
            return k * k;
        }
        // 0 at the confirming hit rising to 1 at durationMs; -1 when idle.
        float Progress(uint64_t now, int durationMs) const
        {
            if (!active || now < started || durationMs <= 0) return -1;
            const uint64_t elapsed = now - started;
            if (elapsed >= static_cast<uint64_t>(durationMs)) return -1;
            return static_cast<float>(elapsed) / durationMs;
        }
        int Targets(uint64_t now, int durationMs) const
        {
            if (Strength(now, durationMs) <= 0) return 0;
            int count = 0;
            for (size_t i = 0; i < victims.size(); ++i)
                if (victims[i] && victimTicks[i] <= now && now - victimTicks[i] < static_cast<uint64_t>(durationMs)) ++count;
            return std::max(count, 1);
        }
    };

    // The stock sprite reticle's own hit pulse: the weapon's reticle art
    // ripples outward as fading copies, and the reticle itself pops. The
    // copies use the native sprite tint, so their ARGB multiplies the art.
    struct GhostRing { float scale = 1; uint32_t argb = 0; };
    struct GhostPlan
    {
        float baseScale = 1;  // multiplier for the stock reticle draw
        std::array<GhostRing, 4> rings = {};
        size_t count = 0;
    };

    // The ripple outlives the short tick marker so the expansion reads.
    inline int GhostDurationMs(int hitDurationMs) { return std::clamp(hitDurationMs * 2, 200, 600); }

    inline GhostPlan MakeGhostPlan(float progress, float kick, int targets, uint32_t rgb, int opacity)
    {
        GhostPlan plan;
        if (!std::isfinite(progress) || progress < 0 || progress >= 1) return plan;
        const int n = std::clamp(targets, 1, 4);
        const float k = std::isfinite(kick) ? std::clamp(kick, 0.0f, 1.0f) : 0.0f;
        plan.baseScale = 1.0f + 0.12f * k * (1.0f + 0.25f * static_cast<float>(n - 1));
        // More targets: more, wider rings, each trailing the last.
        const float reach = 0.55f + 0.15f * static_cast<float>(n - 1);
        const float peak = static_cast<float>(std::clamp(opacity, 25, 100)) * 0.01f * 0.85f;
        for (int i = 0; i < n; ++i)
        {
            const float p = (progress - 0.12f * static_cast<float>(i)) / (1.0f - 0.12f * static_cast<float>(i));
            if (p <= 0 || p >= 1) continue;
            const float ease = 1.0f - (1.0f - p) * (1.0f - p);
            const float fade = (1.0f - p) * (1.0f - p);
            const uint32_t a = static_cast<uint32_t>(std::lround(255.0f * peak * fade));
            if (a == 0) continue;
            plan.rings[plan.count++] = {1.0f + reach * ease, (a << 24) | (rgb & 0xFFFFFFu)};
        }
        return plan;
    }

    struct Rect { int left = 0, top = 0, right = 0, bottom = 0; uint32_t color = 0; };
    struct DrawPlan
    {
        std::array<Rect, 96> rects = {};
        size_t count = 0;
        bool replacesStock = false;
    };

    inline DrawPlan MakeDrawPlan(const Settings& settings, int x, int y, float scaleX, float scaleY,
                                Rect clip, bool contact, float hitStrength,
                                Relation relation = Relation::None, float hitKick = 0, int hitTargets = 1,
                                uint32_t hitColor = 0, float killStrength = 0)
    {
        DrawPlan plan;
        // Reject corrupt/stale panes and unreasonable scales before rounding.
        if (clip.right <= clip.left || clip.bottom <= clip.top ||
            clip.left < -65535 || clip.top < -65535 || clip.right > 65535 || clip.bottom > 65535 ||
            !std::isfinite(scaleX) || !std::isfinite(scaleY) || scaleX < 0.1f || scaleY < 0.1f ||
            scaleX > 8.0f || scaleY > 8.0f || x < clip.left || x >= clip.right || y < clip.top || y >= clip.bottom)
            return plan;
        const int percent = std::clamp(settings.sizePercent, 50, 200);
        const float sx = scaleX * percent * 0.01f;
        const float sy = scaleY * percent * 0.01f;
        const int width = std::clamp(settings.thickness, 1, 3);
        const uint32_t alpha = static_cast<uint32_t>(std::clamp(settings.opacity, 25, 100) * 255 / 100);
        const auto add = [&](int l, int t, int r, int b, uint32_t color) {
            l = std::max(l, clip.left); t = std::max(t, clip.top);
            r = std::min(r, clip.right - 1); b = std::min(b, clip.bottom - 1);
            if (l <= r && t <= b && plan.count < plan.rects.size())
                plan.rects[plan.count++] = {l, t, r, b, color};
        };
        const auto rect = [&](float l, float t, float r, float b, uint32_t rgb, uint32_t a) {
            const int left = x + static_cast<int>(std::lround(l * sx));
            const int top = y + static_cast<int>(std::lround(t * sy));
            const int right = x + static_cast<int>(std::lround(r * sx)) - 1;
            const int bottom = y + static_cast<int>(std::lround(b * sy)) - 1;
            if (left > right || top > bottom || a == 0) return;
            if (settings.outline) add(left - 1, top - 1, right + 1, bottom + 1, a << 24);
            add(left, top, right, bottom, (a << 24) | (rgb & 0xFFFFFFu));
        };
        const bool reacts = settings.reactive && contact;
        // Reactive feedback tints the reticle by team relation; an
        // unclassified or neutral contact keeps the configured color.
        const uint32_t color = reacts ? RelationColor(relation, settings.color) : settings.color;
        const float gap = reacts ? 1.0f : 3.0f;
        const float half = width * 0.5f;
        if (settings.style == Style::Cross || settings.style == Style::CrossDot)
        {
            rect(-8, -half, -gap, half, color, alpha);
            rect(gap, -half, 8, half, color, alpha);
            rect(-half, -8, half, -gap, color, alpha);
            rect(-half, gap, half, 8, color, alpha);
        }
        if (settings.style == Style::Dot || settings.style == Style::CrossDot)
            rect(-half, -half, half, half, color, alpha);
        // Contact brackets also work with the unmodified stock sprite.
        if (reacts)
        {
            for (const int sign : {-1, 1})
            {
                const float side = sign * 11.0f;
                rect(side - half, -3, side + half, 3, color, alpha);
            }
        }
        if (std::isfinite(killStrength) && killStrength > 0)
        {
            // The kill marker replaces the hit ticks: four red bars above, below
            // and beside the aim point. The stock art's own arms are diagonal, so
            // the bars never blend with it. The dark edge keeps them readable on
            // the victim's white explosion.
            const uint32_t killAlpha = static_cast<uint32_t>(
                std::clamp(settings.hitOpacity, 25, 100) * 255 / 100 * std::min(killStrength, 1.0f));
            const float size = static_cast<float>(std::clamp(settings.hitSizePercent, 50, 200)) / percent;
            const auto bar = [&](float l, float t, float r, float b) {
                const int left = x + static_cast<int>(std::lround(l * size * sx));
                const int top = y + static_cast<int>(std::lround(t * size * sy));
                const int right = x + static_cast<int>(std::lround(r * size * sx)) - 1;
                const int bottom = y + static_cast<int>(std::lround(b * size * sy)) - 1;
                if (!killAlpha) return;
                add(left - 1, top - 1, right + 1, bottom + 1, killAlpha << 24);
                add(left, top, right, bottom, (killAlpha << 24) | (kKillColor & 0xFFFFFFu));
            };
            bar(-27, -1.5f, -14, 1.5f);
            bar(14, -1.5f, 27, 1.5f);
            bar(-1.5f, -27, 1.5f, -14);
            bar(-1.5f, 14, 1.5f, 27);
        }
        else if (std::isfinite(hitStrength) && hitStrength > 0)
        {
            const uint32_t hitAlpha = static_cast<uint32_t>(
                std::clamp(settings.hitOpacity, 25, 100) * 255 / 100 * std::min(hitStrength, 1.0f));
            const float hitSize = static_cast<float>(std::clamp(settings.hitSizePercent, 50, 200)) / percent;
            const uint32_t markerRgb = hitColor ? hitColor : settings.hitColor;
            const float kick = std::isfinite(hitKick) ? std::clamp(hitKick, 0.0f, 1.0f) : 0.0f;
            // More targets confirmed in one window (splash, sweeps) read as
            // a bigger, longer marker: up to four targets add 30 percent each.
            const int targets = std::clamp(hitTargets, 1, 4);
            const float boost = 1.0f + 0.3f * static_cast<float>(targets - 1);
            const float push = kick * 5.0f * boost;
            const float tick = half * (1.0f + 0.5f * kick);
            const int steps = 4 + (targets - 1);
            for (const int dx : {-1, 1}) for (const int dy : {-1, 1})
                for (int step = 0; step < steps; ++step)
                {
                    const float px = dx * (11.0f + push + step);
                    const float py = dy * (11.0f + push + step);
                    rect((px - tick) * hitSize, (py - tick) * hitSize,
                         (px + tick) * hitSize, (py + tick) * hitSize, markerRgb, hitAlpha);
                }
        }
        plan.replacesStock = settings.style != Style::Stock && plan.count != 0;
        return plan;
    }

    // ---- Active weapon range widget near the reticle ------------------------
    // Direct-fire weapon range readout (e.g. "300m" for Blast Cannon, "200m"
    // for SP-Stabber, "90m" for Flash Cannon, or "90-200m" when multiple
    // linked direct-fire weapons have different ranges). Indirect/ballistic
    // ordnance (mortars/grenades), dispensers (mines), and specials are
    // omitted so the readout stays trustworthy.
    inline constexpr uint32_t kWeaponSigCannon = 0x43414E4Eu;   // 'CANN'
    inline constexpr uint32_t kWeaponSigMachineGun = 0x4D414348u; // 'MACH'
    inline constexpr uint32_t kWeaponSigLauncher = 0x4C41554Eu; // 'LAUN'
    inline constexpr uint32_t kWeaponSigMortar = 0x4D4F5254u;   // 'MORT'
    inline constexpr uint32_t kWeaponSigDispenser = 0x44495350u; // 'DISP'
    inline constexpr uint32_t kWeaponSigSniper = 0x534E4950u;    // 'SNIP' (snipergun)
    inline constexpr uint32_t kOrdnanceSigGrenade = 0x4752454Eu;   // 'GREN'
    inline constexpr uint32_t kOrdnanceSigSprayBomb = 0x5350424Du; // 'SPBM'
    inline constexpr uint32_t kOrdnanceSigBounceBomb = 0x424F4D42u; // 'BOMB'
    inline constexpr uint32_t kOrdnanceSigPopper = 0x504F5052u;    // 'POPR'

    inline bool IsDirectFireRangeWeapon(uint32_t weaponSig, uint32_t ordnanceSig) noexcept
    {
        if (ordnanceSig == 0)
            return false;
        if (weaponSig != kWeaponSigCannon && weaponSig != kWeaponSigMachineGun && weaponSig != kWeaponSigLauncher &&
            weaponSig != kWeaponSigSniper)
            return false;
        if (ordnanceSig == kOrdnanceSigGrenade || ordnanceSig == kOrdnanceSigSprayBomb ||
            ordnanceSig == kOrdnanceSigBounceBomb || ordnanceSig == kOrdnanceSigPopper)
            return false;
        return true;
    }

    inline int ComputeDirectFireMeters(float shotSpeed, float lifeSpan) noexcept
    {
        if (!std::isfinite(shotSpeed) || !std::isfinite(lifeSpan) || !(shotSpeed > 0.0f) || !(lifeSpan > 0.0f))
            return 0;
        const double raw = static_cast<double>(shotSpeed) * static_cast<double>(lifeSpan);
        if (!std::isfinite(raw) || raw < 5.0 || raw > 2000.0)
            return 0;
        return static_cast<int>(std::lround(raw));
    }

    struct ActiveWeaponRangeSummary
    {
        int minMeters = 0;
        int maxMeters = 0;
        int count = 0;

        void Add(int meters) noexcept
        {
            if (meters <= 0)
                return;
            if (count == 0)
            {
                minMeters = meters;
                maxMeters = meters;
            }
            else
            {
                if (meters < minMeters) minMeters = meters;
                if (meters > maxMeters) maxMeters = meters;
            }
            ++count;
        }
    };

    inline bool FormatWeaponRangeLabel(const ActiveWeaponRangeSummary& summary, char* out, size_t outSize) noexcept
    {
        if (!out || outSize < 2)
            return false;
        out[0] = '\0';
        if (summary.count <= 0 || summary.minMeters <= 0 || summary.maxMeters < summary.minMeters)
            return false;

        auto appendUint = [](char* dst, size_t cap, size_t& pos, int value) {
            char digits[16];
            size_t len = 0;
            unsigned v = static_cast<unsigned>(value);
            do { digits[len++] = static_cast<char>('0' + (v % 10u)); v /= 10u; } while (v > 0 && len < sizeof(digits));
            while (len > 0 && pos + 1 < cap) dst[pos++] = digits[--len];
        };

        size_t pos = 0;
        appendUint(out, outSize, pos, summary.minMeters);
        if (summary.maxMeters != summary.minMeters && pos + 1 < outSize)
        {
            out[pos++] = '-';
            appendUint(out, outSize, pos, summary.maxMeters);
        }
        if (pos + 1 < outSize)
            out[pos++] = 'm';
        out[pos] = '\0';
        return pos > 1;
    }

    struct WeaponRangeBox
    {
        int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
        int textX = 0, textY = 0;
    };

    inline WeaponRangeBox ComputeWeaponRangeBox(
        int reticleX, int reticleY, float sx, float sy,
        float textW, float textH, int viewW, int viewH) noexcept
    {
        const float ux = std::isfinite(sx) && sx > 0.25f ? sx : 1.0f;
        const float uy = std::isfinite(sy) && sy > 0.25f ? sy : 1.0f;
        const int w = std::max(1, static_cast<int>(std::ceil(std::isfinite(textW) && textW > 0.0f ? textW : 28.0f * ux)));
        const int h = std::max(1, static_cast<int>(std::ceil(std::isfinite(textH) && textH > 0.0f ? textH : 11.0f * uy)));
        const int padX = std::max(2, static_cast<int>(std::lround(3.0f * ux)));
        const int padY = std::max(1, static_cast<int>(std::lround(2.0f * uy)));
        const int boxW = w + padX * 2;
        const int boxH = h + padY * 2;

        int x1 = reticleX + static_cast<int>(std::lround(18.0f * ux));
        int y1 = reticleY + static_cast<int>(std::lround(14.0f * uy));
        const int margin = 4;
        if (viewW > boxW + margin * 2)
            x1 = std::clamp(x1, margin, viewW - boxW - margin);
        if (viewH > boxH + margin * 2)
            y1 = std::clamp(y1, margin, viewH - boxH - margin);

        WeaponRangeBox box;
        box.x1 = x1;
        box.y1 = y1;
        box.x2 = x1 + boxW;
        box.y2 = y1 + boxH;
        box.textX = x1 + padX;
        box.textY = y1 + padY;
        return box;
    }
}
