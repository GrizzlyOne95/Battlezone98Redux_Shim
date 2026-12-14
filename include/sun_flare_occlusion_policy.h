// sun_flare_occlusion_policy.h
// BZR Open Shim - pure smoothing rule for the sun flare's visible-pixel count
// (sun_flare_occlusion.cpp). Engine-free so it is unit-tested on its own.
#pragma once

#include <cmath>

namespace BZROpenShim::SunFlareOcclusion
{
    inline constexpr double kSmoothingSeconds = 0.06;
    // A gap this long means the flare was off screen or the sun was behind the
    // camera: restart from the raw value instead of fading in from a stale one.
    inline constexpr double kResetGapSeconds = 0.25;

    struct SmoothResult
    {
        double smoothed = 0.0; // carried to the next frame
        int pixels = 0;        // what the stock Render should see this frame
    };

    // dt is seconds since the previous Render; negative or >= kResetGapSeconds
    // (or a first call) snaps to the raw count.
    inline SmoothResult Smooth(double previous, int raw, double dt, bool havePrevious) noexcept
    {
        SmoothResult r;
        if (!havePrevious || dt <= 0.0 || dt >= kResetGapSeconds)
            r.smoothed = raw;
        else
            r.smoothed = previous + (raw - previous) * (1.0 - std::exp(-dt / kSmoothingSeconds));

        // Render only draws the flare while the count is non-zero, so a
        // fade-out must not reach zero before the smoothed value has.
        r.pixels = static_cast<int>(std::lround(r.smoothed));
        if (r.pixels == 0 && r.smoothed > 0.01)
            r.pixels = 1;
        return r;
    }
}
