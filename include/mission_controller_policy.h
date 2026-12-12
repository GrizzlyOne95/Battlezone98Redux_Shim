#pragma once

// Pure, engine-independent in-mission gamepad policy (#1229 phase 2).
// Maps an XInput snapshot to the *desired* held-key/mouse state for the
// actions below: the runtime diffs this state into SendInput scancodes and
// relative mouse moves, because Redux reads in-mission keys through
// DirectInput/OIS, which window messages do not reach. The runtime looks up
// each action's key in the live input.map (mission_key_map_policy.h), so
// rebinds are followed; the stock defaults are:
//   Q/S throttle, W turbo, A/D strafe, E jump, K deploy, L link weapons,
//   G cloak, C center view, T frontal target, P drop beacon,
//   grey +/- zoom, grey Left/Right track yaw, LMB fire, RMB weapon cycle,
//   MMB special weapon, Esc pause.
//
//   Left stick   throttle/strafe (full-forward adds turbo)
//   Right stick  relative mouse (steer + pitch), curved
//   RT / LT      hold LMB fire / RMB weapon-cycle
//   A            hold E jump        B      hold K deploy
//   X            tap special weapon Y      tap link weapons
//   LB / RB      hold zoom out/in   D-pad  target / beacon / track yaw
//   Start        tap Esc (pause)    View   tap C center view
//   L3 / R3      tap G cloak / tap zoom reset

#include "ui_controller_policy.h"

#include <cstdint>

namespace BZROpenShim::MissionController
{
    using UiController::GamepadSnapshot;
    using UiController::Direction;

    // Held/tap key bits. The runtime maps each bit to one scancode.
    inline constexpr uint32_t kKeyThrottleUp    = 1u << 0;   // Q
    inline constexpr uint32_t kKeyThrottleDown  = 1u << 1;   // S
    inline constexpr uint32_t kKeyTurbo         = 1u << 2;   // W
    inline constexpr uint32_t kKeyStrafeLeft    = 1u << 3;   // A
    inline constexpr uint32_t kKeyStrafeRight   = 1u << 4;   // D
    inline constexpr uint32_t kKeyJump          = 1u << 5;   // E
    inline constexpr uint32_t kKeyDeploy        = 1u << 6;   // K
    inline constexpr uint32_t kKeyLink          = 1u << 7;   // L
    inline constexpr uint32_t kKeyCloak         = 1u << 8;   // G
    inline constexpr uint32_t kKeyCenter        = 1u << 9;   // C
    inline constexpr uint32_t kKeyFrontalTarget = 1u << 10;  // T
    inline constexpr uint32_t kKeyBeacon        = 1u << 11;  // P
    inline constexpr uint32_t kKeyZoomIn        = 1u << 12;  // GreyPlus
    inline constexpr uint32_t kKeyZoomOut       = 1u << 13;  // GreyMinus
    inline constexpr uint32_t kKeyZoomReset     = 1u << 14;  // GreyInsert
    inline constexpr uint32_t kKeyTrackYawLeft  = 1u << 15;  // GreyLeft
    inline constexpr uint32_t kKeyTrackYawRight = 1u << 16;  // GreyRight

    struct Config
    {
        bool enabled = false;
        float deadzone = 0.20f;
        // Full-deflection right-stick mouse speed, px/sec before the curve.
        float mouseSpeedPxPerSec = 520.0f;
        // Stick axis hysteresis: a direction engages above `on`, releases
        // below `off`, so a resting stick near the threshold cannot chatter.
        float axisOn = 0.40f;
        float axisOff = 0.25f;
        // Curved left-stick Y at/above which turbo (W) joins throttle-up.
        float turboAt = 0.92f;
    };

    struct FrameOutput
    {
        // Keys the game should see held down *now* (level state). The
        // runtime sends down/up only for bits that changed.
        uint32_t heldKeys = 0;
        // One-shot key taps for this frame (edge-triggered). The runtime
        // pulses each bit down+up.
        uint32_t tapKeys = 0;
        bool mouseLeftHeld = false;   // RT
        bool mouseRightHeld = false;  // LT (RMB = weapon cycle)
        bool middleTap = false;       // X: special weapon
        bool escapeTap = false;       // Start: pause
        int mouseDx = 0;              // right stick, whole pixels this frame
        int mouseDy = 0;
    };

    class Processor
    {
    public:
        // Release everything: the output is the all-clear state the runtime
        // diffs against what it sent, so Reset is safe on focus loss, UI
        // entry, disconnect, or disable.
        void Reset(FrameOutput& out) noexcept
        {
            out = FrameOutput{};
            prevButtons_ = 0;
            axisPos_[0] = axisNeg_[0] = axisPos_[1] = axisNeg_[1] = false;
            mouseAccX_ = 0.0f;
            mouseAccY_ = 0.0f;
        }

        void Step(const GamepadSnapshot& pad, const Config& cfg,
                  float dtSec, FrameOutput& out) noexcept
        {
            out = FrameOutput{};
            if (!cfg.enabled || !pad.connected)
            {
                Reset(out);
                return;
            }

            const float clampedDt = (dtSec > 0.0f && dtSec == dtSec)
                ? (dtSec > 0.1f ? 0.1f : dtSec)
                : 0.0f;

            uint32_t held = 0;
            uint32_t taps = 0;

            // 1. Left stick: throttle/strafe with hysteresis; near-full
            //    forward also holds turbo.
            float lx = 0.0f, ly = 0.0f;
            UiController::ApplyRadialDeadzone(
                UiController::NormalizeStickAxis(pad.leftX),
                UiController::NormalizeStickAxis(pad.leftY),
                cfg.deadzone, lx, ly);
            UpdateAxis(0, ly, cfg);   // Y: + = forward
            UpdateAxis(1, lx, cfg);   // X: + = right
            if (axisPos_[0]) held |= kKeyThrottleUp;
            if (axisNeg_[0]) held |= kKeyThrottleDown;
            if (ly >= cfg.turboAt) held |= kKeyTurbo;
            if (axisNeg_[1]) held |= kKeyStrafeLeft;
            if (axisPos_[1]) held |= kKeyStrafeRight;

            // 2. Right stick: relative mouse (steer + pitch). Stick up
            //    aims up (negative screen dy), matching the UI cursor.
            float rx = 0.0f, ry = 0.0f;
            UiController::ApplyRadialDeadzone(
                UiController::NormalizeStickAxis(pad.rightX),
                UiController::NormalizeStickAxis(pad.rightY),
                cfg.deadzone, rx, ry);
            const float speed = cfg.mouseSpeedPxPerSec > 0.0f ? cfg.mouseSpeedPxPerSec : 520.0f;
            mouseAccX_ += rx * speed * clampedDt;
            mouseAccY_ -= ry * speed * clampedDt;
            out.mouseDx = static_cast<int>(mouseAccX_);
            out.mouseDy = static_cast<int>(mouseAccY_);
            mouseAccX_ -= static_cast<float>(out.mouseDx);
            mouseAccY_ -= static_cast<float>(out.mouseDy);

            // 3. Level-held buttons.
            out.mouseLeftHeld = pad.rightTrigger >= UiController::kTriggerThreshold;
            out.mouseRightHeld = pad.leftTrigger >= UiController::kTriggerThreshold;
            if (pad.buttons & UiController::kBtnA) held |= kKeyJump;
            if (pad.buttons & UiController::kBtnB) held |= kKeyDeploy;
            if (pad.buttons & UiController::kBtnLeftShoulder) held |= kKeyZoomOut;
            if (pad.buttons & UiController::kBtnRightShoulder) held |= kKeyZoomIn;
            if (pad.buttons & UiController::kBtnDpadLeft) held |= kKeyTrackYawLeft;
            if (pad.buttons & UiController::kBtnDpadRight) held |= kKeyTrackYawRight;

            // 4. Edge-triggered taps (no hold-to-repeat: beacon/target taps
            //    must not spam while held).
            const uint16_t pressed = static_cast<uint16_t>(pad.buttons & ~prevButtons_);
            if (pressed & UiController::kBtnX) out.middleTap = true;
            if (pressed & UiController::kBtnY) taps |= kKeyLink;
            if (pressed & UiController::kBtnStart) out.escapeTap = true;
            if (pressed & UiController::kBtnBack) taps |= kKeyCenter;
            if (pressed & UiController::kBtnLeftThumb) taps |= kKeyCloak;
            if (pressed & UiController::kBtnRightThumb) taps |= kKeyZoomReset;
            if (pressed & UiController::kBtnDpadUp) taps |= kKeyFrontalTarget;
            if (pressed & UiController::kBtnDpadDown) taps |= kKeyBeacon;

            prevButtons_ = pad.buttons;
            out.heldKeys = held;
            out.tapKeys = taps;
        }

        // Seed the tap edge detector with the buttons held *right now*, so
        // a button held across a context switch (e.g. Start held through
        // the pause menu) does not re-fire its tap on mission re-entry.
        void SeedPrevButtons(uint16_t buttons) noexcept
        {
            prevButtons_ = buttons;
        }

    private:
        // index 0 = stick Y, 1 = stick X. Positive direction tracks `pos`.
        void UpdateAxis(int index, float value, const Config& cfg) noexcept
        {
            bool& pos = axisPos_[index];
            bool& neg = axisNeg_[index];
            if (value >= cfg.axisOn) { pos = true; neg = false; }
            else if (value <= -cfg.axisOn) { neg = true; pos = false; }
            else
            {
                if (value < cfg.axisOff) pos = false;
                if (value > -cfg.axisOff) neg = false;
            }
        }

        uint16_t prevButtons_ = 0;
        bool axisPos_[2] = { false, false };
        bool axisNeg_[2] = { false, false };
        float mouseAccX_ = 0.0f;
        float mouseAccY_ = 0.0f;
    };
} // namespace BZROpenShim::MissionController
