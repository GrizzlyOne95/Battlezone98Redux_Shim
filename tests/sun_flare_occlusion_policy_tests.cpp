// Tests for include/sun_flare_occlusion_policy.h.
#include "sun_flare_occlusion_policy.h"

#include <cstdio>
#include <cstdlib>

using namespace BZROpenShim::SunFlareOcclusion;

static int g_failures = 0;
#define CHECK(cond)                                                              \
    do                                                                           \
    {                                                                            \
        if (!(cond))                                                             \
        {                                                                        \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                        \
        }                                                                        \
    } while (0)

int main()
{
    // First call and long gaps snap to the raw count.
    CHECK(Smooth(0.0, 900, 0.016, false).pixels == 900);
    CHECK(Smooth(10.0, 900, kResetGapSeconds, true).pixels == 900);
    CHECK(Smooth(10.0, 900, -1.0, true).pixels == 900);

    // Steady input stays put.
    CHECK(Smooth(900.0, 900, 0.016, true).pixels == 900);

    // A sudden full occlusion fades instead of snapping, and is mostly gone
    // after ~4 time constants of 60 fps frames.
    double s = 900.0;
    const SmoothResult first = Smooth(s, 0, 1.0 / 60.0, true);
    CHECK(first.pixels > 600 && first.pixels < 900);
    for (int i = 0; i < 15; ++i)
        s = Smooth(s, 0, 1.0 / 60.0, true).smoothed;
    CHECK(s < 900.0 * 0.05);

    // The fade-out never reports zero while the smoothed value is still above it.
    const SmoothResult tail = Smooth(0.4, 0, 1.0 / 60.0, true);
    CHECK(tail.smoothed > 0.01);
    CHECK(tail.pixels == 1);

    // Fully settled at zero reports zero, so Render stops drawing the flare.
    CHECK(Smooth(0.0, 0, 1.0 / 60.0, true).pixels == 0);

    // Frame-rate independence: two half steps land where one full step does.
    const double oneStep = Smooth(0.0, 1000, 0.02, true).smoothed;
    const double halfA = Smooth(0.0, 1000, 0.01, true).smoothed;
    const double halfB = Smooth(halfA, 1000, 0.01, true).smoothed;
    CHECK(std::abs(oneStep - halfB) < 1e-6);

    // A box clipped at the screen edge: the area drops to 400 while the
    // smoothed count is still near 1156, so it is clamped to the area.
    CHECK(Smooth(1156.0, 400, 1.0 / 60.0, true, 400).pixels == 400);
    // Unknown area leaves the count alone.
    CHECK(Smooth(1156.0, 1156, 1.0 / 60.0, true, 0).pixels == 1156);

    if (g_failures == 0)
        std::printf("sun_flare_occlusion_policy_tests: all passed\n");
    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
