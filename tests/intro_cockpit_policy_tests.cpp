#include "../include/intro_cockpit_policy.h"
#include "../include/hud_visibility_policy.h"

#include <cstdio>
#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::IntroCockpitPolicy;

namespace
{
    void TestDish()
    {
        const auto hd = DishOnScreen(1920, 1080);
        Check(hd.x == 453 && hd.y == 896 && hd.radius == 214, "dish at 1080p");
        const auto wide = DishOnScreen(2560, 1080);
        Check(wide.x - 1280 == hd.x - 960 && wide.y == hd.y && wide.radius == hd.radius, "dish keeps its distance from the centre");
        Check(DishOnScreen(0, 1080).radius == 0 && DishOnScreen(1920, -1).radius == 0, "no picture, no dish");
    }

    void TestFraction()
    {
        Check(Fraction(50, 200) == 0.25f, "quarter");
        Check(Fraction(300, 200) == 1.0f && Fraction(-5, 200) == 0.0f, "clamped");
        Check(Fraction(5, 0) == 0.0f && Fraction(NAN, 5) == 0.0f, "no capacity or junk is empty");
    }

    // Where the turn takes the top of the ball: x left, z ahead.
    void Top(const Ball& b, float& left, float& ahead)
    {
        float q[4];
        BallQuaternion(b, q);
        left = 2 * (q[0] * q[1] - q[2] * q[3]);
        ahead = 2 * (q[1] * q[2] + q[0] * q[3]);
    }

    void TestBall()
    {
        float left = 0, ahead = 0;
        Ball b;
        for (int i = 0; i < 200; ++i) StepBall(b, {50.0f}, 0.05f);
        Check(b.roll < -0.18f && b.roll >= -kBallLimit && b.pitch == 0.0f, "lean stops at the limit");
        float q[4];
        BallQuaternion(b, q);
        Check(std::fabs(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3] - 1.0f) < 1e-5f, "unit turn");
        for (int i = 0; i < 200; ++i) StepBall(b, {}, 0.05f);
        Check(std::fabs(b.roll) < 1e-4f, "settles back");
        StepBall(b, {NAN}, 0.05f);
        StepBall(b, {1.0f}, 0.0f);
        Check(std::fabs(b.roll) < 1e-4f, "junk and zero time ignored");
        for (int i = 0; i < 200; ++i) StepBall(b, {0, 0, 0, 0.1f, 0, 20.0f}, 0.05f);
        Check(std::fabs(b.pitch - 0.15f) < 0.001f && std::fabs(b.roll) < 1e-4f, "nose up and driving: the top rolls ahead");
        for (int i = 0; i < 200; ++i) StepBall(b, {0, 0, 0.1f, 0, 0, 9000.0f}, 0.05f);
        Check(std::fabs(b.roll + 0.03f) < 0.001f && std::fabs(b.pitch) < 1e-4f, "left side up; a jump to another place is not speed");
        // Measured in game: 20 m/s ahead with the nose 0.1 down, then the same to the right with that side down.
        for (int i = 0; i < 200; ++i) StepBall(b, {0, 0, 0, -0.1f, 0, 20.0f}, 0.05f);
        Top(b, left, ahead);
        Check(ahead > 0.08f && std::fabs(left) < 1e-4f, "driving ahead takes the top ahead although the nose dips");
        for (int i = 0; i < 200; ++i) StepBall(b, {0, 0, 0.1f, 0, -20.0f, 0}, 0.05f);
        Top(b, left, ahead);
        Check(left < -0.08f && std::fabs(ahead) < 1e-4f, "strafing right takes it right");
        for (int i = 0; i < 200; ++i) StepBall(b, {1.0f}, 0.05f);
        Top(b, left, ahead);
        Check(left > 0.1f, "a left turn takes it left");
    }

    void TestIntoCraft()
    {
        const float s = std::sin(0.15f), c = std::cos(0.15f), up[3] = {0, 1, 0}, ahead[3] = {0, 0, 1};
        const float noseUp[4] = {c, -s, 0, 0}, left[4] = {std::cos(0.785398f), 0, std::sin(0.785398f), 0};
        float o[3];
        IntoCraft(noseUp, up, o);
        Check(std::fabs(o[2] - std::sin(0.3f)) < 1e-4f && std::fabs(o[1] - std::cos(0.3f)) < 1e-4f, "nose up: up lies ahead");
        IntoCraft(left, ahead, o);
        Check(std::fabs(o[0] + 1.0f) < 1e-4f && std::fabs(o[2]) < 1e-4f, "turned left: old ahead is on the right");
    }

    void TestRates()
    {
        const float still[4] = {1, 0, 0, 0};
        const float yaw[4] = {std::cos(0.05f), 0, std::sin(0.05f), 0};       // 0.1 rad about y
        const float flipped[4] = {-yaw[0], 0, -yaw[2], 0};                   // the same turn
        float p = 0, y = 0;
        TurnRates(still, yaw, 0.1f, p, y);
        Check(std::fabs(y - 1.0f) < 0.01f && std::fabs(p) < 1e-5f, "yaw rate");
        TurnRates(still, flipped, 0.1f, p, y);
        Check(std::fabs(y - 1.0f) < 0.01f, "sign of the quaternion does not matter");
        const float a[4] = {std::cos(0.4f), std::sin(0.4f), 0, 0};
        TurnRates(a, a, 0.1f, p, y);
        Check(std::fabs(y) < 1e-5f && std::fabs(p) < 1e-5f, "no turn, no rate");
        TurnRates(still, yaw, 0.0f, p, y);
        Check(y == 0 && p == 0, "zero time");
    }

    void TestHiddenParts()
    {
        HiddenParts h;
        int a = 0, b = 0;
        Check(h.Hide(&a, true) && !h.Hide(&a, false), "hidden once");
        Check(!h.Hide(&b, false) && !h.Restore(&b, false), "a part that was already hidden stays hidden");
        Check(h.Restore(&a, false) && h.Empty(), "ours comes back");
        h.Hide(&a, true);
        Check(!h.Restore(&a, true) && h.Empty(), "a part someone else showed is left alone");
    }

    void TestKey()
    {
        using namespace BZROpenShim::HudVisibilityPolicy;
        KeyLatch latch;
        KeyMessage k;
        k.msg = kWmKeyDown; k.scanCode = kScanBackslash; k.ctrl = true;
        Check(Decide(k, true, latch) == KeyAction::Pass, "the HUD chord ignores backslash");
        Check(Decide(k, true, latch, kScanBackslash) == KeyAction::SwallowToggle, "Ctrl+backslash toggles");
        k.msg = kWmKeyUp; k.ctrl = false;
        Check(Decide(k, true, latch, kScanBackslash) == KeyAction::Swallow, "its key-up is swallowed");
        k.msg = kWmKeyDown;
        Check(Decide(k, true, latch, kScanBackslash) == KeyAction::Pass, "plain backslash passes");
        k.ctrl = true;
        Check(Decide(k, false, latch, kScanBackslash) == KeyAction::Pass, "closed gate passes");
    }
}

int main()
{
    TestDish(); TestFraction(); TestBall(); TestIntoCraft(); TestRates(); TestHiddenParts(); TestKey();
    if (OpenShimTest::FailureCount() != 0)
    {
        std::fprintf(stderr, "intro_cockpit_policy_tests: %d check(s) failed\n", OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("intro_cockpit_policy_tests: all checks passed\n");
    return 0;
}
