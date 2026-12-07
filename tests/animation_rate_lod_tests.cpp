#include "animation_rate_lod.h"
#include "test_check.h"

#include <cmath>
#include <cstdio>
#include <limits>

using namespace openshim::animlod;
using OpenShimTest::Check;

int main()
{
    // Stride thresholds
    Check(UpdateStrideForDepth(-5.0f) == 1u, "negative depth -> stride 1");
    Check(UpdateStrideForDepth(0.0f) == 1u, "zero depth -> stride 1");
    Check(UpdateStrideForDepth(79.9f) == 1u, "below mid threshold -> stride 1");
    Check(UpdateStrideForDepth(80.0f) == 2u, "at mid threshold -> stride 2");
    Check(UpdateStrideForDepth(149.9f) == 2u, "below far threshold -> stride 2");
    Check(UpdateStrideForDepth(150.0f) == 4u, "at far threshold -> stride 4");
    Check(UpdateStrideForDepth(500.0f) == 4u, "very far -> stride 4");
    Check(UpdateStrideForDepth(std::numeric_limits<float>::quiet_NaN()) == 1u, "NaN -> stride 1");

    // Tracker first-frame safety + throttling cadence
    Tracker<64> tracker;
    const uintptr_t entityA = 0x10001000u;

    // First time seen at 200m: MUST NOT skip (initializes bones)
    Check(!tracker.ShouldSkipUpdate(entityA, 1u, 200.0f), "first frame always updates");
    // Same frame again (secondary pass): does not skip
    Check(!tracker.ShouldSkipUpdate(entityA, 1u, 200.0f), "same frame does not override dedupe");

    // Over 20 frames at 200m (stride 4), should skip ~75% of frames and never starve > 4 frames
    int updated = 0;
    int skipped = 0;
    int maxConsecutiveSkips = 0;
    int consecutiveSkips = 0;
    for (uint32_t f = 2u; f <= 21u; ++f)
    {
        if (tracker.ShouldSkipUpdate(entityA, f, 200.0f))
        {
            ++skipped;
            ++consecutiveSkips;
            if (consecutiveSkips > maxConsecutiveSkips)
                maxConsecutiveSkips = consecutiveSkips;
        }
        else
        {
            ++updated;
            consecutiveSkips = 0;
        }
    }
    Check(updated >= 4 && updated <= 6, "far entity updates ~1/4 of frames");
    Check(skipped >= 14, "far entity skips ~3/4 of frames");
    Check(maxConsecutiveSkips <= 3, "never skips more than stride-1 consecutive frames");

    // Moving close (< 80m) immediately resumes full-rate updates
    Check(!tracker.ShouldSkipUpdate(entityA, 22u, 40.0f), "close entity updates every frame");
    Check(!tracker.ShouldSkipUpdate(entityA, 23u, 40.0f), "close entity updates consecutive frame");

    // Reset clears history so next sighting is treated as first frame
    tracker.Reset();
    Check(!tracker.ShouldSkipUpdate(entityA, 24u, 250.0f), "post-reset first frame updates");

    if (OpenShimTest::FailureCount() != 0)
    {
        std::printf("animation_rate_lod_tests FAILED (%d)\n", OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("animation_rate_lod_tests passed\n");
    return 0;
}
