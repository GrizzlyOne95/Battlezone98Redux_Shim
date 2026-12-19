#include "pilot_fps_aim_policy.h"

#include <cmath>
#include <cstdio>
#include <limits>
#include "test_check.h"

using OpenShimTest::Check;

using namespace BZROpenShim;
namespace P = PilotFpsAimPolicy;

namespace
{
    bool Near(float a, float b)
    {
        return std::fabs(a - b) < 1e-5f;
    }

    // A frame the option drives: the player's own pilot, walking, mouse
    // below the stock clamp.
    P::YawQuery Driven()
    {
        P::YawQuery q;
        q.active = true;
        q.isUserPilot = true;
        q.userDriven = true;
        q.controlSteer = 0.25f;
        q.rawValid = true;
        q.rawSteer = 0.25f;
        q.omegaSpin = 3.0f;
        return q;
    }

    void TestSessionGate()
    {
        P::Session s;
        Check(!P::Active(s), "default session is off");
        s.singlePlayer = true;
        s.mpGateLift = true;
        Check(!P::Active(s), "option off: never active");
        s.optionOn = true;
        s.mpGateLift = false;
        Check(P::Active(s), "option on, single player");
        s.singlePlayer = false;
        Check(!P::Active(s), "option on, network game without the gate lift");
        s.mpGateLift = true;
        Check(P::Active(s), "option on, network game with the host's gate lift");
    }

    void TestSensitivityBlock()
    {
        Check(P::SensitivityBlock(0) == P::kBlockWalk, "standing uses the walk block");
        Check(P::SensitivityBlock(1) == P::kBlockCrouch, "crouching down uses the crouch block");
        Check(P::SensitivityBlock(2) == P::kBlockCrouch, "crouched uses the crouch block");
        Check(P::SensitivityBlock(3) == P::kBlockCrouch, "standing up uses the crouch block");
    }

    void TestEffectiveSteer()
    {
        // Below the clamp the control value is the answer, whatever raw says.
        Check(Near(P::EffectiveSteer(0.4f, true, 0.4f), 0.4f), "below the clamp");
        Check(Near(P::EffectiveSteer(0.4f, true, 9.0f), 0.4f), "below the clamp, stale raw ignored");
        Check(Near(P::EffectiveSteer(0.0f, true, 9.0f), 0.0f), "inputs disabled: zero stays zero");
        Check(Near(P::EffectiveSteer(-0.4f, false, 0.0f), -0.4f), "no raw value");

        // At the clamp the unclamped axis takes over, in either direction.
        Check(Near(P::EffectiveSteer(1.0f, true, 6.5f), 6.5f), "past the clamp, right");
        Check(Near(P::EffectiveSteer(-1.0f, true, -6.5f), -6.5f), "past the clamp, left");
        Check(Near(P::EffectiveSteer(1.0f, true, 1.0f), 1.0f), "exactly at the clamp");
        Check(Near(P::EffectiveSteer(1.0f, false, 6.5f), 1.0f), "at the clamp without a raw value");

        // An arrow key holds the control at +-1 while the mouse does
        // something else: the key wins unless the mouse agrees.
        Check(Near(P::EffectiveSteer(1.0f, true, -6.5f), 1.0f), "key right, mouse left");
        Check(Near(P::EffectiveSteer(-1.0f, true, 6.5f), -1.0f), "key left, mouse right");
        Check(Near(P::EffectiveSteer(1.0f, true, 0.3f), 1.0f), "key right, slow mouse right");

        // Garbage is bounded or ignored.
        Check(Near(P::EffectiveSteer(1.0f, true, 5000.0f), P::kMaxSteer), "bounded above");
        Check(Near(P::EffectiveSteer(-1.0f, true, -5000.0f), -P::kMaxSteer), "bounded below");
        Check(Near(P::EffectiveSteer(1.0f, true, std::numeric_limits<float>::quiet_NaN()), 1.0f), "NaN raw");
        Check(Near(P::EffectiveSteer(1.0f, true, std::numeric_limits<float>::infinity()), 1.0f), "infinite raw");
    }

    void TestDecideDrives()
    {
        P::YawQuery q = Driven();
        P::YawResult r = P::Decide(q);
        Check(r.drive, "driven frame drives");
        // Slow mouse: the same yaw rate stock settles at while standing.
        Check(Near(r.yawRate, 0.75f), "yaw rate = omegaSpin * steer");

        q.controlSteer = -1.0f;
        q.rawSteer = -10.0f;
        r = P::Decide(q);
        Check(r.drive && Near(r.yawRate, -30.0f), "a fast flick is not capped at omegaSpin");

        q.rawValid = false;
        r = P::Decide(q);
        Check(r.drive && Near(r.yawRate, -3.0f), "without the raw axis the stock cap stays");

        q = Driven();
        q.omegaSpin = 0.5f;  // the crouch block's default
        r = P::Decide(q);
        Check(r.drive && Near(r.yawRate, 0.125f), "crouch block gives the finer aim");

        q = Driven();
        q.controlSteer = 0.0f;
        q.rawSteer = 0.0f;
        r = P::Decide(q);
        Check(r.drive && r.yawRate == 0.0f, "no input: the turn stops at once");
    }

    void TestDecideStandsDown()
    {
        P::YawQuery q;
        Check(!P::Decide(q).drive, "default query is stock");

        q = Driven();
        q.active = false;
        Check(!P::Decide(q).drive, "inactive session");
        q = Driven();
        q.isUserPilot = false;
        Check(!P::Decide(q).drive, "not the player's pilot");
        q = Driven();
        q.userDriven = false;
        Check(!P::Decide(q).drive, "UserProcess did not run for it");

        q = Driven();
        q.omegaSpin = 0.0f;
        Check(!P::Decide(q).drive, "a class that cannot turn stays stock");
        q.omegaSpin = -1.0f;
        Check(!P::Decide(q).drive, "negative omegaSpin");
        q.omegaSpin = P::kMaxOmegaSpin * 2.0f;
        Check(!P::Decide(q).drive, "implausible omegaSpin");
        q.omegaSpin = std::numeric_limits<float>::quiet_NaN();
        Check(!P::Decide(q).drive, "NaN omegaSpin");

        q = Driven();
        q.controlSteer = std::numeric_limits<float>::quiet_NaN();
        Check(!P::Decide(q).drive, "NaN control steer");
        q.controlSteer = 1000.0f;
        Check(!P::Decide(q).drive, "implausible control steer");
    }
}

int main()
{
    TestSessionGate();
    TestSensitivityBlock();
    TestEffectiveSteer();
    TestDecideDrives();
    TestDecideStandsDown();
    if (OpenShimTest::ExitCode() != 0)
        return 1;
    std::printf("pilot_fps_aim_policy_tests: all checks passed\n");
    return 0;
}
