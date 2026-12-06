#include "game_speed_policy.h"

#include <cstdio>
#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::GameSpeedPolicy;

namespace
{
    void TestParse()
    {
        uint32_t milli = 0;
        Check(ParseSpeed("2", milli) && milli == 2000, "2 parses");
        Check(ParseSpeed("1.0", milli) && milli == kUnity, "1.0 is unity");
        Check(ParseSpeed(" 0.5x ", milli) && milli == 500, "0.5x with spaces parses");
        Check(ParseSpeed("1.5X", milli) && milli == 1500, "1.5X parses");
        Check(ParseSpeed("0.25", milli) && milli == kMinMilli, "lower bound accepted");
        Check(ParseSpeed("4", milli) && milli == kMaxMilli, "upper bound accepted");
        milli = 7;
        Check(!ParseSpeed("0.2", milli) && milli == 7, "below range rejected, output untouched");
        Check(!ParseSpeed("8", milli), "above range rejected");
        Check(!ParseSpeed("fast", milli), "word rejected");
        Check(!ParseSpeed("", milli), "empty rejected");
        Check(!ParseSpeed("2 x", milli), "junk after number rejected");
        Check(!ParseSpeed("nan", milli), "nan rejected");
        Check(!ParseSpeed(nullptr, milli), "null rejected");
    }

    // Sum of game ms over many frames equals real ms * speed to within one ms.
    void CheckTotal(uint32_t speed, uint32_t frameMs, int frames, const char* label)
    {
        double remainder = 0.0;
        uint64_t game = 0;
        for (int i = 0; i < frames; ++i)
        {
            const StepResult step = Step(frameMs, speed, remainder);
            Check(step.gameMs > 0 && !step.clamped, label);
            game += step.gameMs;
        }
        const double expected = static_cast<double>(frameMs) * frames * speed / kUnity;
        const double error = static_cast<double>(game) + remainder - expected;
        Check(error > -1e-6 && error < 1e-6, label);
        Check(remainder >= 0.0 && remainder < 1.0, label);
    }

    void TestExactOverTime()
    {
        CheckTotal(1500, 7, 1000, "1.5x at 7 ms frames is exact");
        CheckTotal(2000, 16, 1000, "2x at 16 ms frames is exact");
        CheckTotal(4000, 6, 1000, "4x at 6 ms frames is exact");
        CheckTotal(500, 17, 1000, "0.5x at 17 ms frames is exact");
        CheckTotal(250, 33, 1000, "0.25x at 33 ms frames is exact");
    }

    void TestSlowMotionWaits()
    {
        double remainder = 0.0;
        StepResult step = Step(1, 500, remainder);
        Check(step.gameMs == 0 && remainder == 0.0, "0.5x after 1 real ms waits, remainder untouched");
        step = Step(2, 500, remainder);
        Check(step.gameMs == 1 && remainder == 0.0, "0.5x after 2 real ms gives 1 game ms");
        step = Step(0, 2000, remainder);
        Check(step.gameMs == 0, "no real time passed: wait, like the engine's own spin");
    }

    void TestClamp()
    {
        double remainder = 0.6;
        StepResult step = Step(50, 4000, remainder);
        Check(step.gameMs == kEngineClampMs && step.clamped && remainder == 0.0,
              "4x at 50 ms caps at 200 and drops the excess");
        remainder = 0.0;
        step = Step(50, 3990, remainder);
        Check(step.gameMs == 199 && !step.clamped, "just under the clamp is not capped");
        remainder = 0.0;
        step = Step(1000, 2000, remainder);
        Check(step.gameMs == kEngineClampMs && step.clamped && remainder == 0.0, "a long hitch caps at 200");
    }

    void TestOvershoot()
    {
        double remainder = 0.25;
        ChargeOvershoot(10, 11, remainder);
        Check(remainder == -0.75, "engine read one ms late: charged to the remainder");
        remainder = 0.25;
        ChargeOvershoot(10, 10, remainder);
        Check(remainder == 0.25, "no overshoot: unchanged");
        ChargeOvershoot(10, 0, remainder);
        Check(remainder == 0.25, "paused (engine dt 0): unchanged");
        ChargeOvershoot(199, kEngineClampMs, remainder);
        Check(remainder == 0.25, "clamped engine dt: not charged");

        // A negative remainder is repaid by the following frames.
        remainder = -0.75;
        const StepResult step = Step(10, 2000, remainder);
        Check(step.gameMs == 19 && remainder > 0.24 && remainder < 0.26, "negative remainder repaid next frame");
    }
}

int main()
{
    TestParse();
    TestExactOverTime();
    TestSlowMotionWaits();
    TestClamp();
    TestOvershoot();
    if (OpenShimTest::FailureCount() != 0)
    {
        std::fprintf(stderr, "game_speed_policy_tests: %d check(s) failed\n", OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("game_speed_policy_tests: all checks passed\n");
    return 0;
}
