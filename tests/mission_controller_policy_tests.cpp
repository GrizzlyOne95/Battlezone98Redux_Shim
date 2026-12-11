#include "mission_controller_policy.h"

#include <cmath>
#include <cstdio>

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

    using namespace BZROpenShim::MissionController;
    namespace BU = BZROpenShim::UiController;

    Config EnabledCfg()
    {
        Config cfg{};
        cfg.enabled = true;
        cfg.deadzone = 0.20f;
        cfg.mouseSpeedPxPerSec = 520.0f;
        return cfg;
    }

    void TestStickDriveAndHysteresis()
    {
        Config cfg = EnabledCfg();
        Processor proc;
        FrameOutput out{};

        // Full forward: throttle up + turbo, no strafe.
        BU::GamepadSnapshot pad{};
        pad.connected = true;
        pad.leftY = 32767;
        proc.Step(pad, cfg, 0.016f, out);
        Check((out.heldKeys & kKeyThrottleUp) != 0, "full forward holds throttle up (Q)");
        Check((out.heldKeys & kKeyTurbo) != 0, "full forward also holds turbo (W)");
        Check((out.heldKeys & kKeyThrottleDown) == 0, "full forward does not throttle down");

        // Ease back into the hysteresis band: still engaged above axisOff.
        // Curved magnitude for raw 0.30 with dz 0.20 is ~0.03 - below off,
        // so use a deflection that curves to ~0.30 (raw ~0.62).
        pad.leftY = 20300;
        proc.Step(pad, cfg, 0.016f, out);
        Check((out.heldKeys & kKeyThrottleUp) != 0, "hysteresis band keeps throttle up held");
        Check((out.heldKeys & kKeyTurbo) == 0, "turbo releases below full forward");

        // Inside the deadzone/curve floor: released.
        pad.leftY = 3000;
        proc.Step(pad, cfg, 0.016f, out);
        Check(out.heldKeys == 0, "near-center stick releases all drive keys");

        // Back + strafe right.
        pad.leftY = -20000;
        pad.leftX = 20000;
        proc.Step(pad, cfg, 0.016f, out);
        Check((out.heldKeys & kKeyThrottleDown) != 0, "back holds throttle down (S)");
        Check((out.heldKeys & kKeyStrafeRight) != 0, "right holds strafe right (D)");
        Check((out.heldKeys & kKeyStrafeLeft) == 0, "right does not strafe left");

        // Reset (context exit) clears the whole desired state.
        proc.Reset(out);
        Check(out.heldKeys == 0 && !out.mouseLeftHeld && !out.mouseRightHeld &&
              out.mouseDx == 0 && out.mouseDy == 0,
              "Reset clears held keys, mouse buttons, and deltas");
    }

    void TestButtonsAndTaps()
    {
        Config cfg = EnabledCfg();
        Processor proc;
        FrameOutput out{};

        BU::GamepadSnapshot pad{};
        pad.connected = true;
        pad.buttons = BU::kBtnA | BU::kBtnB | BU::kBtnLeftShoulder | BU::kBtnRightShoulder |
                      BU::kBtnDpadLeft | BU::kBtnDpadRight;
        pad.rightTrigger = 200;
        pad.leftTrigger = 200;
        proc.Step(pad, cfg, 0.016f, out);
        Check((out.heldKeys & kKeyJump) != 0, "A holds jump (E)");
        Check((out.heldKeys & kKeyDeploy) != 0, "B holds deploy (K)");
        Check((out.heldKeys & kKeyZoomOut) != 0, "LB holds zoom out");
        Check((out.heldKeys & kKeyZoomIn) != 0, "RB holds zoom in");
        Check((out.heldKeys & kKeyTrackYawLeft) != 0, "D-pad left holds track yaw left");
        Check((out.heldKeys & kKeyTrackYawRight) != 0, "D-pad right holds track yaw right");
        Check(out.mouseLeftHeld, "RT holds LMB fire");
        Check(out.mouseRightHeld, "LT holds RMB weapon cycle");

        // Edge taps fire once, on the press frame only.
        pad.buttons = BU::kBtnX | BU::kBtnY | BU::kBtnStart | BU::kBtnBack |
                      BU::kBtnLeftThumb | BU::kBtnRightThumb | BU::kBtnDpadUp | BU::kBtnDpadDown;
        pad.leftTrigger = 0;
        pad.rightTrigger = 0;
        proc.Step(pad, cfg, 0.016f, out);
        Check(out.middleTap, "X taps special weapon (MMB)");
        Check((out.tapKeys & kKeyLink) != 0, "Y taps link weapons (L)");
        Check(out.escapeTap, "Start taps Esc (pause)");
        Check((out.tapKeys & kKeyCenter) != 0, "View taps center view (C)");
        Check((out.tapKeys & kKeyCloak) != 0, "L3 taps cloak (G)");
        Check((out.tapKeys & kKeyZoomReset) != 0, "R3 taps zoom reset");
        Check((out.tapKeys & kKeyFrontalTarget) != 0, "D-pad up taps frontal target (T)");
        Check((out.tapKeys & kKeyBeacon) != 0, "D-pad down taps drop beacon (P)");
        Check(out.heldKeys == 0, "tap frame holds no keys");

        // Holding the tap buttons does not repeat (beacon spam guard).
        proc.Step(pad, cfg, 0.50f, out);
        Check(out.tapKeys == 0 && !out.middleTap && !out.escapeTap,
              "held tap buttons do not repeat");

        // Disconnect resets everything.
        pad.connected = false;
        proc.Step(pad, cfg, 0.016f, out);
        Check(out.heldKeys == 0 && out.tapKeys == 0 && !out.mouseLeftHeld && !out.mouseRightHeld &&
              !out.middleTap && !out.escapeTap,
              "disconnected pad yields the all-clear state");

        // Disabled config yields the all-clear state too.
        cfg.enabled = false;
        pad.connected = true;
        pad.buttons = BU::kBtnA;
        proc.Step(pad, cfg, 0.016f, out);
        Check(out.heldKeys == 0, "disabled config yields no held keys");

        // Context re-entry: Start/X held through the pause menu (seeded
        // after Reset) must not bounce back as Esc/special taps.
        Processor reentered;
        BU::GamepadSnapshot heldPad{};
        heldPad.connected = true;
        heldPad.buttons = BU::kBtnStart | BU::kBtnX;
        FrameOutput rout{};
        reentered.Reset(rout);
        reentered.SeedPrevButtons(heldPad.buttons);
        reentered.Step(heldPad, EnabledCfg(), 0.016f, rout);
        Check(!rout.escapeTap && !rout.middleTap,
              "seeded held Start/X do not tap on mission re-entry");
    }

    void TestRightStickMouse()
    {
        Config cfg = EnabledCfg();
        Processor proc;
        FrameOutput out{};

        BU::GamepadSnapshot pad{};
        pad.connected = true;
        pad.rightX = 32767;  // full right
        proc.Step(pad, cfg, 0.10f, out);
        // Curved full deflection = 1.0 -> 520 * 0.10 = 52 px.
        Check(out.mouseDx == 52, "full right stick moves mouse +52px in 0.1s");
        Check(out.mouseDy == 0, "no vertical drift");

        // Stick up aims up (negative dy).
        pad.rightX = 0;
        pad.rightY = 32767;
        proc.Step(pad, cfg, 0.10f, out);
        Check(out.mouseDy == -52, "stick up aims up (-52px)");

        // Sub-pixel remainders accumulate instead of being lost.
        pad.rightY = 0;
        pad.rightX = 12000;  // curves to ~0.09 -> ~4.7px per 0.1s frame
        int total = 0;
        for (int i = 0; i < 10; ++i)
        {
            proc.Step(pad, cfg, 0.10f, out);
            total += out.mouseDx;
        }
        Check(total >= 40 && total <= 54, "small deflection accumulates over frames");
    }
}

int main()
{
    TestStickDriveAndHysteresis();
    TestButtonsAndTaps();
    TestRightStickMouse();
    std::printf("mission_controller_policy_tests: %d checks, %d failures\n", g_Checks, g_Failures);
    return g_Failures == 0 ? 0 : 1;
}
