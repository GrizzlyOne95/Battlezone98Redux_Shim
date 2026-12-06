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
        ChargeOvershoot(10, 11, 2000, remainder);
        Check(remainder == 1.25, "2x, engine read one ms late: one more game ms owed");
        remainder = 0.25;
        ChargeOvershoot(10, 11, 1000, remainder);
        Check(remainder == 0.25, "1x, engine read one ms late: nothing owed");
        remainder = 0.25;
        ChargeOvershoot(10, 11, 500, remainder);
        Check(remainder == -0.25, "0.5x, engine read one ms late: half a ms overpaid");
        remainder = 0.25;
        ChargeOvershoot(10, 10, 2000, remainder);
        Check(remainder == 0.25, "no overshoot: unchanged");
        ChargeOvershoot(10, 0, 2000, remainder);
        Check(remainder == 0.25, "paused (engine dt 0): unchanged");
        ChargeOvershoot(199, kEngineClampMs, 2000, remainder);
        Check(remainder == 0.25, "clamped engine dt: not charged");

        // A negative remainder is repaid by the following frames.
        remainder = -0.75;
        const StepResult step = Step(10, 2000, remainder);
        Check(step.gameMs == 19 && remainder > 0.24 && remainder < 0.26, "negative remainder repaid next frame");
    }

    // Mirrors precise_timestep.cpp RunScaledFrame against a simulated engine
    // whose clock read sometimes lands a millisecond after the wrapper's and
    // which stores that later reading as its previous clock. Total game ms
    // must equal total real ms * speed.
    void SimulateLateTicks(uint32_t speed, const char* label)
    {
        uint64_t clock = 100000;
        const uint64_t start = clock;
        uint64_t engineLast = clock;
        uint64_t game = 0;
        double remainder = 0.0;
        for (int frame = 0; frame < 3000; ++frame)
        {
            clock += 5 + static_cast<uint64_t>(frame % 13);  // 5..17 ms frames
            uint64_t now = clock;
            StepResult step = Step(static_cast<uint32_t>(now - engineLast), speed, remainder);
            while (step.gameMs == 0)
            {
                now = ++clock;
                step = Step(static_cast<uint32_t>(now - engineLast), speed, remainder);
            }
            const uint64_t wrapperLast = now - step.gameMs;
            if (frame % 3 == 0)
                ++clock;  // the engine reads its clock one ms later
            const uint32_t engineMs = static_cast<uint32_t>(clock - wrapperLast);
            ChargeOvershoot(step.gameMs, engineMs, speed, remainder);
            game += engineMs;
            engineLast = clock;
        }
        const double expected = static_cast<double>(clock - start) * speed / kUnity;
        const double error = static_cast<double>(game) + remainder - expected;
        Check(error > -1e-6 && error < 1e-6, label);
        Check(remainder > -2.0 && remainder < 2.0, label);
    }

    void TestLateTicksStayExact()
    {
        SimulateLateTicks(1000, "1x with late engine ticks: game == real");
        SimulateLateTicks(1500, "1.5x with late engine ticks: game == real * 1.5");
        SimulateLateTicks(2000, "2x with late engine ticks: game == real * 2");
        SimulateLateTicks(4000, "4x with late engine ticks: game == real * 4");
        SimulateLateTicks(500, "0.5x with late engine ticks: game == real * 0.5");
    }
}

int main()
{
    TestParse();
    TestExactOverTime();
    TestSlowMotionWaits();
    TestClamp();
    TestOvershoot();
    TestLateTicksStayExact();
    if (OpenShimTest::FailureCount() != 0)
    {
        std::fprintf(stderr, "game_speed_policy_tests: %d check(s) failed\n", OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("game_speed_policy_tests: all checks passed\n");
    return 0;
}
