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

    // CulledBoneSyncTracker: unknown / visible / culled cadence / re-entry / reset
    CulledBoneSyncTracker<64> boneTracker;
    const uintptr_t skelA = 0x20004000u;

    // Never-seen skeleton always syncs (safe default for newly spawned units)
    Check(boneTracker.ShouldSyncBone(skelA, 10u), "unknown skeleton always syncs");
    Check(boneTracker.ShouldSyncBone(0u, 10u), "null skeleton key always syncs");

    // Visible on frame 10 -> syncs on frame 10 and 11 (grace=1 for sim-before-render)
    boneTracker.NoteEntitySkeleton(skelA, 10u, true);
    Check(boneTracker.ShouldSyncBone(skelA, 10u), "visible same frame syncs");
    Check(boneTracker.ShouldSyncBone(skelA, 11u), "visible previous frame syncs");

    // Not visible on frame 11+ -> throttled to 1/16th rate over 32 frames (2 syncs)
    int culledSyncs = 0;
    for (uint32_t f = 12u; f < 44u; ++f)
    {
        if (boneTracker.ShouldSyncBone(skelA, f))
            ++culledSyncs;
    }
    Check(culledSyncs == 2, "culled skeleton syncs exactly 2 times in 32 frames (1/16 rate)");

    // Becoming visible again on frame 44 immediately restores full-rate sync
    boneTracker.NoteEntitySkeleton(skelA, 44u, true);
    Check(boneTracker.ShouldSyncBone(skelA, 44u), "re-entered view syncs immediately");
    Check(boneTracker.ShouldSyncBone(skelA, 45u), "re-entered view syncs next frame");

    // Explicitly noted as culled (e.g. fog-culled without ever being visible) throttles too
    const uintptr_t skelFog = 0x20008000u;
    boneTracker.NoteEntitySkeleton(skelFog, 50u, false);
    int fogCulledSyncs = 0;
    for (uint32_t f = 51u; f < 83u; ++f)
    {
        if (boneTracker.ShouldSyncBone(skelFog, f))
            ++fogCulledSyncs;
    }
    Check(fogCulledSyncs == 2, "never-visible fog-culled skeleton syncs 2 times in 32 frames");

    // Reset restores unknown -> always sync
    boneTracker.Reset();
    Check(boneTracker.ShouldSyncBone(skelA, 90u), "post-reset skeleton always syncs");

    // Shadow-pass decisions reuse the main pass's last depth
    // (separate trackers so the two keys cannot share a slot)
    Tracker<64> shadowTracker;
    Tracker<64> nearTracker;
    const uintptr_t entityS = 0x20002000u;
    const uintptr_t entityNear = 0x20003000u;
    Check(!shadowTracker.ShouldSkipUpdateAtLastDepth(entityS, 1u), "shadow pass: unknown entity updates");
    Check(!shadowTracker.ShouldSkipUpdate(entityS, 1u, 300.0f), "main pass records far depth");
    Check(!nearTracker.ShouldSkipUpdate(entityNear, 1u, 10.0f), "main pass records near depth");
    int shadowSkips = 0;
    int nearShadowSkips = 0;
    for (uint32_t f = 2u; f <= 9u; ++f)
    {
        const bool shadowSkip = shadowTracker.ShouldSkipUpdateAtLastDepth(entityS, f);
        // Main pass later in the same frame agrees with the shadow pass.
        Check(shadowTracker.ShouldSkipUpdate(entityS, f, 300.0f) == shadowSkip,
              "main pass agrees with shadow pass in the same frame");
        shadowSkips += shadowSkip ? 1 : 0;
        nearShadowSkips += nearTracker.ShouldSkipUpdateAtLastDepth(entityNear, f) ? 1 : 0;
    }
    Check(shadowSkips == 6, "far entity: shadow pass skips 6 of 8 frames at stride 4");
    Check(nearShadowSkips == 0, "near entity: shadow pass never skips");

    if (OpenShimTest::FailureCount() != 0)
    {
        std::printf("animation_rate_lod_tests FAILED (%d)\n", OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("animation_rate_lod_tests passed\n");
    return 0;
}
