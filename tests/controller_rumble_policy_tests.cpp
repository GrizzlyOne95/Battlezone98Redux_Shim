#include "controller_rumble_policy.h"

#include <cmath>
#include <cstdio>
#include <limits>

namespace
{
    int g_Checks = 0;
    int g_Failures = 0;

    void Check(bool condition, const char* message)
    {
        ++g_Checks;
        if (!condition)
        {
            ++g_Failures;
            std::fprintf(stderr, "FAIL: %s\n", message);
        }
    }

    using namespace BZROpenShim::ControllerRumble;

    constexpr float kFrame = 1.0f / 60.0f;

    Sample Craft(uint32_t handle, float health, uint32_t ammo, float maxHealth = 1000.0f)
    {
        Sample s{};
        s.valid = true;
        s.handle = handle;
        s.health = health;
        s.maxHealth = maxHealth;
        s.ammo = ammo;
        return s;
    }

    Config Strength(int percent)
    {
        Config cfg{};
        cfg.strengthPercent = percent;
        return cfg;
    }

    bool Silent(const Motors& m) { return m.left == 0 && m.right == 0; }

    void TestOffAndInvalid()
    {
        Check(Config{}.strengthPercent == 0, "vibration is off by default");
        Check(ClampStrengthPercent(-5) == 0 && ClampStrengthPercent(250) == 100 &&
              ClampStrengthPercent(40) == 40, "strength clamps to 0-100");

        Processor proc;
        // Off: a big hit produces nothing.
        proc.Step(Craft(7, 1000.0f, 100), false, kFrame, Strength(0));
        Check(Silent(proc.Step(Craft(7, 500.0f, 100), false, kFrame, Strength(0))),
              "strength 0 never drives the motors");

        // Unreadable craft: nothing, whatever the numbers say.
        Sample bad = Craft(7, 500.0f, 100);
        bad.valid = false;
        Check(Silent(proc.Step(bad, true, kFrame, Strength(100))), "an invalid sample is silent");

        Check(!SampleLooksSane(Craft(0, 500.0f, 10)), "handle 0 is not a craft");
        Check(!SampleLooksSane(Craft(7, -1.0f, 10)), "negative hull is rejected");
        Check(!SampleLooksSane(Craft(7, 500.0f, 10, 0.0f)), "zero hull maximum is rejected");
        Check(!SampleLooksSane(Craft(7, std::numeric_limits<float>::quiet_NaN(), 10)),
              "a NaN hull is rejected");
        Check(!SampleLooksSane(Craft(7, std::numeric_limits<float>::infinity(), 10)),
              "an infinite hull is rejected");
        Check(!SampleLooksSane(Craft(7, 500.0f, 2000000000u)), "absurd ammo is rejected");
        Check(SampleLooksSane(Craft(7, 0.0f, 0)), "a dead craft with no ammo is still readable");
    }

    void TestBaselineAndCraftChange()
    {
        Processor proc;
        const Config cfg = Strength(100);

        // First sample of a damaged craft is only a baseline.
        Check(Silent(proc.Step(Craft(7, 300.0f, 50), false, kFrame, cfg)),
              "the first sample of a craft is a baseline, not a hit");
        Check(Silent(proc.Step(Craft(7, 300.0f, 50), false, kFrame, cfg)), "steady hull is silent");

        // Hopping into a weaker craft is not a hit either.
        Check(Silent(proc.Step(Craft(9, 100.0f, 5), true, kFrame, cfg)),
              "a new craft with less hull and ammo is a baseline, not a hit or a shot");

        // A hit, then a craft change mid-pulse: the pulse stops with the craft.
        Check(!Silent(proc.Step(Craft(9, 50.0f, 5, 100.0f), false, kFrame, cfg)), "a hit on the new craft rumbles");
        Check(Silent(proc.Step(Craft(11, 1000.0f, 5), false, kFrame, cfg)),
              "changing craft drops the pulse in progress");

        // An invalid frame in between forgets the baseline.
        proc.Step(Craft(11, 1000.0f, 5), false, kFrame, cfg);
        Sample gone{};
        proc.Step(gone, false, kFrame, cfg);
        Check(Silent(proc.Step(Craft(11, 200.0f, 5), false, kFrame, cfg)),
              "the first sample after an unreadable frame is a baseline again");

        // Repairs are silent.
        Check(Silent(proc.Step(Craft(11, 900.0f, 5), false, kFrame, cfg)), "hull going up is silent");
    }

    void TestHitScalingAndFade()
    {
        const Config full = Strength(100);

        // 20% of the hull in one frame is a full-strength pulse on both motors.
        Processor big;
        big.Step(Craft(7, 1000.0f, 100), false, kFrame, full);
        Motors m = big.Step(Craft(7, 800.0f, 100), false, kFrame, full);
        Check(m.left == 65535, "a 20% hull hit is full strength on the heavy motor");
        Check(m.right > 30000 && m.right < 35000, "the light motor runs at about half for a hit");

        // More than that saturates rather than overflowing.
        Processor huge;
        huge.Step(Craft(7, 1000.0f, 100), false, kFrame, full);
        m = huge.Step(Craft(7, 0.0f, 100), false, kFrame, full);
        Check(m.left == 65535, "a killing hit saturates");

        // A small hit uses the floor level.
        Processor small;
        small.Step(Craft(7, 1000.0f, 100), false, kFrame, full);
        m = small.Step(Craft(7, 990.0f, 100), false, kFrame, full);
        const int floorLevel = static_cast<int>(kMinHitLevel * 65535.0f);
        Check(std::abs(static_cast<int>(m.left) - floorLevel) <= 2, "a 1% hull hit uses the floor level");

        // Noise below the threshold is ignored.
        Processor noise;
        noise.Step(Craft(7, 1000.0f, 100), false, kFrame, full);
        Check(Silent(noise.Step(Craft(7, 999.0f, 100), false, kFrame, full)),
              "a 0.1% hull change in one frame does not pulse");
        // ...but a stream of them adds up, whatever the frame rate.
        Check(Silent(noise.Step(Craft(7, 998.0f, 100), false, kFrame, full)),
              "0.2% in total is still under the threshold");
        m = noise.Step(Craft(7, 997.0f, 100), false, kFrame, full);
        Check(m.left > 0, "small losses accumulate into a pulse");
        // Repair between small losses clears what had built up.
        Processor mended;
        mended.Step(Craft(7, 1000.0f, 100), false, kFrame, full);
        mended.Step(Craft(7, 998.5f, 100), false, kFrame, full);
        mended.Step(Craft(7, 1000.0f, 100), false, kFrame, full);
        Check(Silent(mended.Step(Craft(7, 998.5f, 100), false, kFrame, full)),
              "a repair resets the accumulated small loss");

        // Strength scales the output.
        Processor light;
        light.Step(Craft(7, 1000.0f, 100), false, kFrame, Strength(40));
        m = light.Step(Craft(7, 800.0f, 100), false, kFrame, Strength(40));
        Check(m.left > 25000 && m.left < 27000, "strength 40 scales a full hit to 40%");

        // The pulse ends by itself: full hit lasts kHitMinSeconds + kHitExtraSeconds.
        int frames = 0;
        bool monotonicTail = true;
        uint16_t last = 65535;
        for (; frames < 240; ++frames)
        {
            m = big.Step(Craft(7, 800.0f, 100), false, kFrame, full);
            if (Silent(m))
                break;
            if (m.left > last)
                monotonicTail = false;
            last = m.left;
        }
        Check(frames >= 20 && frames <= 26, "a full hit runs for about 0.4 s and then stops");
        Check(monotonicTail, "a hit never gets stronger while it fades");
        Check(Silent(big.Step(Craft(7, 800.0f, 100), false, kFrame, full)), "and stays off afterwards");

        // A long frame cannot stretch a pulse: dt is clamped but still counts.
        Processor hitch;
        hitch.Step(Craft(7, 1000.0f, 100), false, kFrame, full);
        hitch.Step(Craft(7, 800.0f, 100), false, kFrame, full);
        int hitchFrames = 0;
        for (; hitchFrames < 100; ++hitchFrames)
        {
            if (Silent(hitch.Step(Craft(7, 800.0f, 100), false, 5.0f, full)))
                break;
        }
        Check(hitchFrames <= 4, "long frames run the pulse down too");

        // A second, weaker hit during a strong pulse does not weaken it.
        Processor twice;
        twice.Step(Craft(7, 1000.0f, 100), false, kFrame, full);
        twice.Step(Craft(7, 800.0f, 100), false, kFrame, full);
        m = twice.Step(Craft(7, 790.0f, 100), false, kFrame, full);
        Check(m.left == 65535, "a small hit during a big pulse keeps the big level");
    }

    void TestShots()
    {
        const Config full = Strength(100);
        Processor proc;
        proc.Step(Craft(7, 1000.0f, 100), false, kFrame, full);

        // Ammo spent with no pad fire input (keyboard/mouse player): silent.
        Check(Silent(proc.Step(Craft(7, 1000.0f, 99), false, kFrame, full)),
              "ammo spent without the pad's fire input is silent");

        // Fire held and ammo drops: a light pulse on the small motor only.
        Motors m = proc.Step(Craft(7, 1000.0f, 98), true, kFrame, full);
        const int shot = static_cast<int>(kShotLevel * 65535.0f);
        Check(m.left == 0 && std::abs(static_cast<int>(m.right) - shot) <= 2,
              "a shot is a light pulse on the small motor only");

        // Fire held with no ammo change (empty, or nothing equipped): silent
        // once the last shot's pulse has run out.
        for (int i = 0; i < 10; ++i)
            m = proc.Step(Craft(7, 1000.0f, 98), true, kFrame, full);
        Check(Silent(m), "holding fire without spending ammo is silent");

        // The ammo drop may land a few frames after the trigger is released.
        proc.Step(Craft(7, 1000.0f, 98), true, kFrame, full);
        proc.Step(Craft(7, 1000.0f, 98), false, kFrame, full);
        m = proc.Step(Craft(7, 1000.0f, 97), false, kFrame, full);
        Check(m.right != 0, "ammo spent just after the fire input still counts");

        // ...but not long after.
        for (int i = 0; i < 30; ++i)
            proc.Step(Craft(7, 1000.0f, 97), false, kFrame, full);
        Check(Silent(proc.Step(Craft(7, 1000.0f, 96), false, kFrame, full)),
              "ammo spent well after the fire input is silent");

        // Picking up ammo is silent.
        Check(Silent(proc.Step(Craft(7, 1000.0f, 200), true, kFrame, full)), "ammo going up is silent");

        // A hit and a shot together: heavy motor from the hit, light motor
        // the larger of the two.
        Processor both;
        both.Step(Craft(7, 1000.0f, 100), true, kFrame, full);
        m = both.Step(Craft(7, 990.0f, 99), true, kFrame, full);
        Check(m.left != 0 && m.right >= static_cast<uint16_t>(shot - 2),
              "a hit and a shot in one frame drive both motors");

        // A shot pulse is short.
        Processor brief;
        brief.Step(Craft(7, 1000.0f, 100), true, kFrame, full);
        brief.Step(Craft(7, 1000.0f, 99), true, kFrame, full);
        int frames = 0;
        for (; frames < 60; ++frames)
        {
            if (Silent(brief.Step(Craft(7, 1000.0f, 99), false, kFrame, full)))
                break;
        }
        Check(frames <= 5, "a shot pulse ends within a few frames");
    }

    void TestTurningOffMidPulse()
    {
        Processor proc;
        proc.Step(Craft(7, 1000.0f, 100), false, kFrame, Strength(100));
        Check(!Silent(proc.Step(Craft(7, 800.0f, 100), false, kFrame, Strength(100))), "pulse starts");
        Check(Silent(proc.Step(Craft(7, 800.0f, 100), false, kFrame, Strength(0))),
              "turning vibration off stops a pulse at once");
        Check(Silent(proc.Step(Craft(7, 800.0f, 100), false, kFrame, Strength(100))),
              "and turning it back on does not resume the old pulse");

        Processor reset;
        reset.Step(Craft(7, 1000.0f, 100), false, kFrame, Strength(100));
        reset.Step(Craft(7, 800.0f, 100), false, kFrame, Strength(100));
        reset.Reset();
        Check(Silent(reset.Step(Craft(7, 800.0f, 100), false, kFrame, Strength(100))),
              "Reset drops the pulse and the baseline");

        // dt of zero or NaN neither crashes nor advances anything oddly.
        Processor odd;
        odd.Step(Craft(7, 1000.0f, 100), false, 0.0f, Strength(100));
        const Motors m = odd.Step(Craft(7, 800.0f, 100), false, std::nanf(""), Strength(100));
        Check(m.left == 65535, "a NaN frame time still reports the hit");
    }
}

int main()
{
    TestOffAndInvalid();
    TestBaselineAndCraftChange();
    TestHitScalingAndFade();
    TestShots();
    TestTurningOffMidPulse();
    std::printf("controller_rumble_policy_tests: %d checks, %d failures\n", g_Checks, g_Failures);
    return g_Failures == 0 ? 0 : 1;
}
