#pragma once

#include "contextual_hud_policy.h"
#include "engine_flame_color.h"
#include <cstdint>

namespace BZROpenShim::SpriteColorHook
{
    inline constexpr uint32_t kNoFlameRgbOverride = 0xFFFFFFFFu;

    // Pure colour composition for the shared sprite packed-color helper
    // (0x0068F030 on GOG 2.2.301): EngineFlames overrides RGB while keeping
    // stock alpha, and ContextualHud scales alpha while keeping RGB.
    inline uint32_t ApplyTransforms(uint32_t stockColor,
                                    uint32_t flameRgbOverride,
                                    float hudOpacity) noexcept
    {
        uint32_t color = stockColor;
        if (flameRgbOverride != kNoFlameRgbOverride)
            color = EngineFlameColor::TintVertex(color, flameRgbOverride);
        if (hudOpacity < 1.0f)
            color = ContextualHud::ScaleAlpha(color, hudOpacity);
        return color;
    }

    // Installs (idempotently) the single shared inline detour on the native
    // sprite packed-color helper (HudFadeColorSprite / EngineFlame::SpriteColour).
    // Safe to call in any order from ContextualHud and EngineFlames.
    // When knownAddress != 0 (bound via HudFadeColorSprite), verifies it matches
    // the already-installed target if another consumer installed first.
    bool EnsureInstalled(uintptr_t knownAddress = 0);

    // Thread-local RAII scope for EngineFlames RGB vertex tinting.
    struct FlameRgbScope
    {
        uint32_t previous;
        explicit FlameRgbScope(uint32_t rgb) noexcept;
        ~FlameRgbScope() noexcept;
        FlameRgbScope(const FlameRgbScope&) = delete;
        FlameRgbScope& operator=(const FlameRgbScope&) = delete;
    };
}
