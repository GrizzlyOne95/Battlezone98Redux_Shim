#include "sun_watch_log.h"
#include "test_check.h"
#include <cstdio>

using BZROpenShim::SunWatchLog::kBurstLimit;
using BZROpenShim::SunWatchLog::kQuietMs;
using BZROpenShim::SunWatchLog::NullTracker;
using BZROpenShim::SunWatchLog::NullTransition;
using BZROpenShim::SunWatchLog::Throttle;

int main()
{
    // First kBurstLimit events log immediately, even at the same tick.
    Throttle throttle;
    for (uint32_t i = 1; i <= kBurstLimit; ++i)
    {
        uint32_t skipped = 99;
        CHECK(throttle.Take(1000, skipped));
        CHECK(skipped == 0);
        CHECK(throttle.seen == i);
    }

    // Past the burst limit, events within kQuietMs are suppressed and counted.
    uint32_t skipped = 99;
    CHECK(!throttle.Take(1000, skipped));
    CHECK(!throttle.Take(1000 + kQuietMs - 1, skipped));
    CHECK(throttle.seen == kBurstLimit + 2);
    CHECK(throttle.skipped == 2);

    // At +kQuietMs the next event logs and reports the suppressed count.
    CHECK(throttle.Take(1000 + kQuietMs, skipped));
    CHECK(skipped == 2);
    CHECK(throttle.skipped == 0);

    // Wraparound across 32-bit GetTickCount() boundary stays throttled and then fires.
    throttle.lastTickMs = 0xFFFFF000u;
    CHECK(!throttle.Take(0x00000100u, skipped));
    CHECK(throttle.Take(0xFFFFF000u + kQuietMs, skipped));
    CHECK(skipped == 1);

    // Mission boundary resets burst budget and skipped count.
    throttle.Reset();
    CHECK(throttle.seen == 0);
    CHECK(throttle.Take(5000, skipped));
    CHECK(skipped == 0);

    // Null-transition tracker: inactive (pre-mission / teardown) does not fire.
    NullTracker tracker;
    CHECK(tracker.ObserveNull(false, 100) == NullTransition::None);
    uint32_t durationMs = 99;
    CHECK(tracker.ObserveLive(200, durationMs) == NullTransition::None);
    CHECK(durationMs == 0);

    // Active mid-mission: live -> null fires once; steady-state null stays quiet.
    CHECK(tracker.ObserveNull(true, 1000) == NullTransition::BecameNull);
    CHECK(tracker.ObserveNull(true, 1050) == NullTransition::None);
    CHECK(tracker.ObserveNull(true, 1500) == NullTransition::None);

    // Returning to live reports the null duration and clears the state.
    CHECK(tracker.ObserveLive(1750, durationMs) == NullTransition::RestoredFromNull);
    CHECK(durationMs == 750);
    CHECK(tracker.ObserveLive(1800, durationMs) == NullTransition::None);
    CHECK(durationMs == 0);

    // Mission boundary clears an in-progress null state so next mission starts clean.
    CHECK(tracker.ObserveNull(true, 2000) == NullTransition::BecameNull);
    tracker.Reset();
    CHECK(tracker.ObserveLive(2500, durationMs) == NullTransition::None);

    if (OpenShimTest::FailureCount() == 0)
        std::printf("sun_watch_log_tests: all passed\n");
    return OpenShimTest::ExitCode();
}
