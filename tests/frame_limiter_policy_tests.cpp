// Frame limiter rules ([Graphics] FrameLimit). Pure logic: no engine, no
// game, no Win32.

#include "frame_limiter_policy.h"

#include <cstdint>
#include <cstdio>
#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::FrameLimiterPolicy;

namespace
{
    void TestParse()
    {
        uint32_t fps = 777;
        Check(ParseLimit("60", fps) && fps == 60, "60");
        Check(ParseLimit(" 144 ", fps) && fps == 144, "144 with spaces");
        Check(ParseLimit("240\t", fps) && fps == 240, "240 with tab");
        Check(ParseLimit("0", fps) && fps == kOff, "0 is off");
        Check(ParseLimit("off", fps) && fps == kOff, "off");
        Check(ParseLimit(" OFF ", fps) && fps == kOff, "OFF with spaces");
        Check(ParseLimit("20", fps) && fps == kMinFps, "lowest accepted");
        Check(ParseLimit("1000", fps) && fps == kMaxFps, "highest accepted");

        fps = 777;
        Check(!ParseLimit(nullptr, fps), "null refused");
        Check(!ParseLimit("", fps), "empty refused");
        Check(!ParseLimit("19", fps), "below the floor refused");
        Check(!ParseLimit("1001", fps), "above the ceiling refused");
        Check(!ParseLimit("-60", fps), "negative refused");
        Check(!ParseLimit("+60", fps), "sign refused");
        Check(!ParseLimit("60fps", fps), "trailing text refused");
        Check(!ParseLimit("59.94", fps), "fraction refused");
        Check(!ParseLimit("offline", fps), "off with trailing text refused");
        Check(!ParseLimit("99999999999999999999", fps), "overflow refused");
        Check(fps == 777, "a refused value leaves the output alone");
    }

    void TestInterval()
    {
        Check(IntervalTicks(kOff, 10000000) == 0, "off has no interval");
        Check(IntervalTicks(60, 0) == 0, "unknown tick rate has no interval");
        Check(IntervalTicks(60, -5) == 0, "negative tick rate has no interval");
        Check(IntervalTicks(100, 10000000) == 100000, "100 fps at 10 MHz");
        Check(IntervalTicks(60, 10000000) == 166667, "60 fps rounds to nearest");
        Check(IntervalTicks(144, 10000000) == 69444, "144 fps rounds to nearest");
        Check(IntervalTicks(30, 3000000) == 100000, "30 fps at 3 MHz");
    }

    void TestPacing()
    {
        const int64_t interval = 1000;
        PaceState state;

        // The first frame only starts the grid.
        Check(Advance(state, 5000, interval) == 0 && state.armed && state.anchor == 5000,
              "first frame sets the anchor");

        // A fast frame waits out the rest of its interval.
        Check(Advance(state, 5300, interval) == 700 && state.anchor == 6000,
              "fast frame waits to the grid");
        // The next frame is measured from the released start, not from when
        // the wait happened to end, so wake-up jitter does not accumulate.
        Check(Advance(state, 6250, interval) == 750 && state.anchor == 7000,
              "grid holds across frames");

        // Exactly on time: nothing to wait.
        Check(Advance(state, 8000, interval) == 0 && state.anchor == 8000,
              "on-time frame does not wait");

        // Slightly late: start at once, keep the grid, and the following
        // fast frame is shortened so the average holds.
        Check(Advance(state, 9200, interval) == 0 && state.anchor == 9000,
              "slightly late frame keeps the grid");
        Check(Advance(state, 9500, interval) == 500 && state.anchor == 10000,
              "the frame after a late one catches the grid up");

        // Exactly one interval late still keeps the grid.
        Check(Advance(state, 12000, interval) == 0 && state.anchor == 11000,
              "one interval late keeps the grid");
        // More than one interval behind: restart from now, no burst.
        Check(Advance(state, 14500, interval) == 0 && state.anchor == 14500,
              "a hitch restarts the grid");
        Check(Advance(state, 14600, interval) == 900 && state.anchor == 15500,
              "pacing resumes after a hitch");

        // A clock that jumped backwards (or an anchor from a slower limit)
        // can never cost more than one interval.
        Check(Advance(state, 100, interval) == interval && state.anchor == 1100,
              "wait is capped at one interval");

        // Turning the limiter off disarms it; turning it back on starts a
        // fresh grid instead of using the stale anchor.
        Check(Advance(state, 2000, 0) == 0 && !state.armed, "off disarms");
        Check(Advance(state, 900000, interval) == 0 && state.armed && state.anchor == 900000,
              "re-arming starts a fresh grid");

        // A frame loop slower than the cap never waits.
        PaceState slow;
        int64_t now = 0;
        int64_t waited = 0;
        for (int i = 0; i < 50; ++i)
        {
            now += 1300;  // every frame takes 1.3 intervals
            waited += Advance(slow, now, interval);
        }
        Check(waited == 0, "a loop slower than the cap is never held back");

        // A frame loop faster than the cap averages exactly the cap.
        PaceState fast;
        now = 0;
        Advance(fast, now, interval);
        const int64_t start = now;
        for (int i = 0; i < 100; ++i)
        {
            now += 250 + (i % 3) * 100;  // work: 250, 350 or 450 ticks
            now += Advance(fast, now, interval);
        }
        Check(now - start == 100 * interval, "a fast loop averages the cap exactly");
    }

    void TestSleepSplit()
    {
        Check(SleepTicks(1000, 200) == 800, "sleep stops a margin early");
        Check(SleepTicks(200, 200) == 0, "a wait no longer than the margin is all spin");
        Check(SleepTicks(150, 200) == 0, "a short wait is all spin");
        Check(SleepTicks(0, 200) == 0, "no wait, no sleep");
        Check(SleepTicks(-5, 200) == 0, "negative wait, no sleep");
        Check(SleepTicks(1000, 0) == 1000, "zero margin sleeps the whole wait");
        Check(SleepTicks(1000, -1) == 0, "negative margin never sleeps");
    }
}

int main()
{
    std::printf("frame_limiter_policy_tests\n");
    TestParse();
    TestInterval();
    TestPacing();
    TestSleepSplit();
    if (OpenShimTest::FailureCount() != 0)
    {
        std::printf("FAILED: %d assertion(s)\n", OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("all frame limiter policy tests passed\n");
    return 0;
}
