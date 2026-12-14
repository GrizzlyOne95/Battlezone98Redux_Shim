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
//
// That table is Layout::Default. #1476 makes it data: a ButtonMap gives each
// of the sixteen digital pad inputs one Action, a Layout picks a preset map
// (Southpaw swaps the sticks and their clicks, Bumper Jumper swaps A and LB),
// and ApplyButtonOverrides() lays a player's own "A:jump, LB:zoomout" list on
// top. Look sensitivity, a pad-only invert, the in-mission hint lines and the
// hold-View hint toggle live here too, so all of it is host-testable.

#include "ui_controller_policy.h"

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string_view>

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

    // The sixteen digital pad inputs a ButtonMap covers. The triggers count
    // as buttons once past UiController::kTriggerThreshold.
    enum class PadInput : uint8_t
    {
        A, B, X, Y, LB, RB, LT, RT,
        DpadUp, DpadDown, DpadLeft, DpadRight,
        Start, View, L3, R3,
    };
    inline constexpr size_t kPadInputCount = 16;

    // What one pad input does. Hold actions follow the button level; tap
    // actions fire once on the press edge (no hold-to-repeat).
    enum class Action : uint8_t
    {
        None,
        // Hold actions.
        Fire,            // LMB
        WeaponCycle,     // RMB
        Jump, Deploy, ZoomIn, ZoomOut, TrackYawLeft, TrackYawRight,
        // Tap actions.
        Special,         // MMB
        Link, Cloak, Center, FrontalTarget, Beacon, ZoomReset,
        Pause,           // Esc
    };
    inline constexpr size_t kActionCount = static_cast<size_t>(Action::Pause) + 1;

    constexpr bool ActionIsHold(Action action) noexcept
    {
        return action >= Action::Fire && action <= Action::TrackYawRight;
    }

    // Key bit an action presses; 0 for the mouse/Esc actions and None.
    constexpr uint32_t ActionKeyBit(Action action) noexcept
    {
        switch (action)
        {
        case Action::Jump: return kKeyJump;
        case Action::Deploy: return kKeyDeploy;
        case Action::ZoomIn: return kKeyZoomIn;
        case Action::ZoomOut: return kKeyZoomOut;
        case Action::TrackYawLeft: return kKeyTrackYawLeft;
        case Action::TrackYawRight: return kKeyTrackYawRight;
        case Action::Link: return kKeyLink;
        case Action::Cloak: return kKeyCloak;
        case Action::Center: return kKeyCenter;
        case Action::FrontalTarget: return kKeyFrontalTarget;
        case Action::Beacon: return kKeyBeacon;
        case Action::ZoomReset: return kKeyZoomReset;
        default: return 0;
        }
    }

    enum class Layout : uint8_t { Default = 0, Southpaw = 1, BumperJumper = 2 };

    struct ButtonMap
    {
        Action actions[kPadInputCount] = {};
        // Southpaw: the right stick drives and the left stick aims.
        bool swapSticks = false;

        constexpr Action& operator[](PadInput input) noexcept
        {
            return actions[static_cast<size_t>(input)];
        }
        constexpr Action operator[](PadInput input) const noexcept
        {
            return actions[static_cast<size_t>(input)];
        }
    };

    constexpr ButtonMap MakeLayoutMap(Layout layout) noexcept
    {
        ButtonMap map{};
        map[PadInput::A] = Action::Jump;
        map[PadInput::B] = Action::Deploy;
        map[PadInput::X] = Action::Special;
        map[PadInput::Y] = Action::Link;
        map[PadInput::LB] = Action::ZoomOut;
        map[PadInput::RB] = Action::ZoomIn;
        map[PadInput::LT] = Action::WeaponCycle;
        map[PadInput::RT] = Action::Fire;
        map[PadInput::DpadUp] = Action::FrontalTarget;
        map[PadInput::DpadDown] = Action::Beacon;
        map[PadInput::DpadLeft] = Action::TrackYawLeft;
        map[PadInput::DpadRight] = Action::TrackYawRight;
        map[PadInput::Start] = Action::Pause;
        map[PadInput::View] = Action::Center;
        map[PadInput::L3] = Action::Cloak;
        map[PadInput::R3] = Action::ZoomReset;
        if (layout == Layout::Southpaw)
        {
            map.swapSticks = true;
            map[PadInput::L3] = Action::ZoomReset;
            map[PadInput::R3] = Action::Cloak;
        }
        else if (layout == Layout::BumperJumper)
        {
            map[PadInput::A] = Action::ZoomOut;
            map[PadInput::LB] = Action::Jump;
        }
        return map;
    }

    namespace Detail
    {
        constexpr char LowerAscii(char c) noexcept
        {
            return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        }

        // Case-insensitive compare that also skips '-', '_' and spaces in
        // `text`, so "Bumper Jumper", "bumper_jumper" and "bumperjumper" match.
        constexpr bool TokenEquals(std::string_view text, std::string_view token) noexcept
        {
            size_t t = 0;
            for (const char raw : text)
            {
                if (raw == '-' || raw == '_' || raw == ' ' || raw == '\t')
                    continue;
                if (t >= token.size() || LowerAscii(raw) != token[t])
                    return false;
                ++t;
            }
            return t == token.size();
        }

        struct InputName { PadInput input; std::string_view token; const char* label; };
        inline constexpr InputName kInputNames[] = {
            { PadInput::A, "a", "A" }, { PadInput::B, "b", "B" },
            { PadInput::X, "x", "X" }, { PadInput::Y, "y", "Y" },
            { PadInput::LB, "lb", "LB" }, { PadInput::RB, "rb", "RB" },
            { PadInput::LT, "lt", "LT" }, { PadInput::RT, "rt", "RT" },
            { PadInput::DpadUp, "up", "D-pad Up" }, { PadInput::DpadDown, "down", "D-pad Down" },
            { PadInput::DpadLeft, "left", "D-pad Left" }, { PadInput::DpadRight, "right", "D-pad Right" },
            { PadInput::Start, "start", "Start" }, { PadInput::View, "view", "View" },
            { PadInput::L3, "l3", "L3" }, { PadInput::R3, "r3", "R3" },
        };

        // Other spellings ApplyButtonOverrides accepts for an input.
        inline constexpr InputName kInputAliases[] = {
            { PadInput::View, "back", "" }, { PadInput::View, "select", "" },
            { PadInput::DpadUp, "dpadup", "" }, { PadInput::DpadDown, "dpaddown", "" },
            { PadInput::DpadLeft, "dpadleft", "" }, { PadInput::DpadRight, "dpadright", "" },
            { PadInput::L3, "ls", "" }, { PadInput::R3, "rs", "" },
        };

        struct ActionName { Action action; std::string_view token; const char* label; };
        inline constexpr ActionName kActionNames[] = {
            { Action::None, "none", "" },
            { Action::Fire, "fire", "Fire" },
            { Action::WeaponCycle, "weapon", "Next weapon" },
            { Action::Jump, "jump", "Jump" },
            { Action::Deploy, "deploy", "Deploy" },
            { Action::ZoomIn, "zoomin", "Zoom in" },
            { Action::ZoomOut, "zoomout", "Zoom out" },
            { Action::TrackYawLeft, "trackleft", "Track left" },
            { Action::TrackYawRight, "trackright", "Track right" },
            { Action::Special, "special", "Special" },
            { Action::Link, "link", "Link" },
            { Action::Cloak, "cloak", "Cloak" },
            { Action::Center, "center", "Center view" },
            { Action::FrontalTarget, "target", "Target" },
            { Action::Beacon, "beacon", "Beacon" },
            { Action::ZoomReset, "zoomreset", "Zoom reset" },
            { Action::Pause, "pause", "Pause" },
        };
    }

    static_assert(sizeof(Detail::kInputNames) / sizeof(Detail::kInputNames[0]) == kPadInputCount,
                  "one name per PadInput, in enum order");
    static_assert(sizeof(Detail::kActionNames) / sizeof(Detail::kActionNames[0]) == kActionCount,
                  "one name per Action, in enum order");
    static_assert(Detail::kInputNames[kPadInputCount - 1].input == PadInput::R3 &&
                  Detail::kActionNames[kActionCount - 1].action == Action::Pause,
                  "name tables are indexed by enum value");

    constexpr const char* PadInputLabel(PadInput input) noexcept
    {
        return Detail::kInputNames[static_cast<size_t>(input)].label;
    }

    constexpr const char* ActionLabel(Action action) noexcept
    {
        return Detail::kActionNames[static_cast<size_t>(action)].label;
    }

    // [General] ControllerLayout text -> Layout. Unknown text is Default, so
    // a typo never leaves the pad without a map.
    constexpr Layout ParseLayout(std::string_view text) noexcept
    {
        if (Detail::TokenEquals(text, "southpaw") || Detail::TokenEquals(text, "1"))
            return Layout::Southpaw;
        if (Detail::TokenEquals(text, "bumperjumper") || Detail::TokenEquals(text, "2"))
            return Layout::BumperJumper;
        return Layout::Default;
    }

    struct OverrideResult
    {
        int applied = 0;
        int rejected = 0;   // entries that named no known input or action
    };

    // [General] ControllerButtons: "input:action" entries split by ',' or
    // ';', e.g. "A:jump, LB:zoomout, X:none". '=' works in place of ':'.
    // Inputs: a b x y lb rb lt rt up down left right start view l3 r3 (also
    // back/select, dpadup..dpadright, ls/rs). Actions: none fire weapon jump deploy zoomin zoomout trackleft
    // trackright special link cloak center target beacon zoomreset pause.
    // A bad entry is counted and skipped; the rest still apply.
    constexpr OverrideResult ApplyButtonOverrides(ButtonMap& map, std::string_view spec) noexcept
    {
        OverrideResult result{};
        size_t pos = 0;
        while (pos <= spec.size())
        {
            size_t end = pos;
            while (end < spec.size() && spec[end] != ',' && spec[end] != ';')
                ++end;
            const std::string_view entry = spec.substr(pos, end - pos);
            pos = end + 1;

            bool blank = true;
            for (const char c : entry)
                blank = blank && (c == ' ' || c == '\t');
            if (blank)
                continue;

            size_t sep = 0;
            while (sep < entry.size() && entry[sep] != ':' && entry[sep] != '=')
                ++sep;
            if (sep >= entry.size())
            {
                ++result.rejected;
                continue;
            }
            const std::string_view inputText = entry.substr(0, sep);
            const std::string_view actionText = entry.substr(sep + 1);

            bool haveInput = false;
            PadInput input = PadInput::A;
            for (const Detail::InputName& name : Detail::kInputNames)
            {
                if (Detail::TokenEquals(inputText, name.token))
                {
                    input = name.input;
                    haveInput = true;
                }
            }
            for (const Detail::InputName& alias : Detail::kInputAliases)
            {
                if (!haveInput && Detail::TokenEquals(inputText, alias.token))
                {
                    input = alias.input;
                    haveInput = true;
                }
            }

            bool haveAction = false;
            Action action = Action::None;
            for (const Detail::ActionName& name : Detail::kActionNames)
            {
                if (Detail::TokenEquals(actionText, name.token))
                {
                    action = name.action;
                    haveAction = true;
                }
            }

            if (!haveInput || !haveAction)
            {
                ++result.rejected;
                continue;
            }
            map[input] = action;
            ++result.applied;
        }
        return result;
    }

    // Bit i is set while PadInput i is down.
    constexpr uint32_t DigitalInputMask(const GamepadSnapshot& pad) noexcept
    {
        constexpr uint16_t kButtonFor[kPadInputCount] = {
            UiController::kBtnA, UiController::kBtnB, UiController::kBtnX, UiController::kBtnY,
            UiController::kBtnLeftShoulder, UiController::kBtnRightShoulder, 0, 0,
            UiController::kBtnDpadUp, UiController::kBtnDpadDown,
            UiController::kBtnDpadLeft, UiController::kBtnDpadRight,
            UiController::kBtnStart, UiController::kBtnBack,
            UiController::kBtnLeftThumb, UiController::kBtnRightThumb,
        };
        uint32_t mask = 0;
        for (size_t i = 0; i < kPadInputCount; ++i)
        {
            if (kButtonFor[i] && (pad.buttons & kButtonFor[i]))
                mask |= 1u << i;
        }
        if (pad.leftTrigger >= UiController::kTriggerThreshold)
            mask |= 1u << static_cast<size_t>(PadInput::LT);
        if (pad.rightTrigger >= UiController::kTriggerThreshold)
            mask |= 1u << static_cast<size_t>(PadInput::RT);
        return mask;
    }

    // [General] ControllerLookSensitivity is a percentage of the built-in
    // stick look speed; anything outside 10-400 is clamped.
    constexpr float LookSensitivityFromPercent(int percent) noexcept
    {
        const int clamped = percent < 10 ? 10 : (percent > 400 ? 400 : percent);
        return static_cast<float>(clamped) / 100.0f;
    }

    // In-mission hints: how long View must be held to toggle them, and how
    // many seconds the lines stay up after a mission starts.
    inline constexpr float kHintsHoldSeconds = 0.6f;
    inline constexpr float kHintsAutoShowSeconds = 12.0f;
    inline constexpr float kHintsPageSeconds = 4.0f;
    inline constexpr int kHintPageCount = 3;
    // The HUD notice is one centred line; the menu legend it reuses is about
    // 150 characters, so every hint page stays inside that.
    inline constexpr size_t kHintLineMax = 150;

    // Writes hint page `page` (0-based, < kHintPageCount) for `map` into
    // `buffer` as one line: sticks, triggers and face buttons, then
    // shoulders and D-pad, then Start/View/stick clicks. Inputs mapped to
    // None are left out. Returns the length written (0 when `capacity` is 0).
    inline size_t BuildHintLine(const ButtonMap& map, int page, char* buffer, size_t capacity) noexcept
    {
        if (!buffer || capacity == 0)
            return 0;
        size_t len = 0;
        const auto append = [&](const char* text) noexcept
        {
            while (*text && len + 1 < capacity)
                buffer[len++] = *text++;
            buffer[len] = '\0';
        };
        bool first = true;
        const auto item = [&](const char* name, const char* what) noexcept
        {
            if (!what || !*what)
                return;
            if (!first)
                append(" - ");
            first = false;
            append(name);
            append(" ");
            append(what);
        };
        const auto inputs = [&](std::initializer_list<PadInput> list) noexcept
        {
            for (const PadInput input : list)
                item(PadInputLabel(input), ActionLabel(map[input]));
        };

        buffer[0] = '\0';
        const char digit[2] = { static_cast<char>('1' + (page < 0 ? 0 : page % kHintPageCount)), '\0' };
        static_assert(kHintPageCount == 3, "the page header below says /3");
        append("Pad ");
        append(digit);
        append("/3: ");
        switch (page < 0 ? 0 : page % kHintPageCount)
        {
        case 0:
            item(map.swapSticks ? "Right Stick" : "Left Stick", "Move");
            item(map.swapSticks ? "Left Stick" : "Right Stick", "Aim");
            inputs({ PadInput::RT, PadInput::LT, PadInput::A, PadInput::B, PadInput::X, PadInput::Y });
            break;
        case 1:
            inputs({ PadInput::LB, PadInput::RB, PadInput::DpadUp, PadInput::DpadDown,
                     PadInput::DpadLeft, PadInput::DpadRight });
            break;
        default:
            inputs({ PadInput::Start, PadInput::View, PadInput::L3, PadInput::R3 });
            item("Hold View", "Hide hints");
            break;
        }
        return len;
    }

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
        // What each button does, and which stick drives (#1476).
        ButtonMap map = MakeLayoutMap(Layout::Default);
        // Multiplier on mouseSpeedPxPerSec (LookSensitivityFromPercent).
        float lookSensitivity = 1.0f;
        // Pad-only vertical invert, on top of the stock Reverse Mouse choice
        // (which acts on every mouse delta, the synthesized ones included).
        bool invertLook = false;
        // Holding View for kHintsHoldSeconds raises FrameOutput::hintsToggle.
        bool hintsEnabled = false;
    };

    struct FrameOutput
    {
        // Keys the game should see held down *now* (level state). The
        // runtime sends down/up only for bits that changed.
        uint32_t heldKeys = 0;
        // One-shot key taps for this frame (edge-triggered). The runtime
        // pulses each bit down+up.
        uint32_t tapKeys = 0;
        bool mouseLeftHeld = false;   // Action::Fire (RT by default)
        bool mouseRightHeld = false;  // Action::WeaponCycle (LT; RMB)
        bool middleTap = false;       // Action::Special (X)
        bool escapeTap = false;       // Action::Pause (Start)
        int mouseDx = 0;              // aim stick, whole pixels this frame
        int mouseDy = 0;
        // One frame, once per hold: View was held for kHintsHoldSeconds
        // while Config::hintsEnabled. The runtime shows or hides the hints.
        bool hintsToggle = false;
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
            prevDown_ = 0;
            axisPos_[0] = axisNeg_[0] = axisPos_[1] = axisNeg_[1] = false;
            mouseAccX_ = 0.0f;
            mouseAccY_ = 0.0f;
            viewHeldSec_ = 0.0f;
            viewHoldFired_ = false;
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

            // 1. Drive stick (left; right on a swapped map): throttle/strafe
            //    with hysteresis; near-full forward also holds turbo.
            const bool swap = cfg.map.swapSticks;
            float lx = 0.0f, ly = 0.0f;
            UiController::ApplyRadialDeadzone(
                UiController::NormalizeStickAxis(swap ? pad.rightX : pad.leftX),
                UiController::NormalizeStickAxis(swap ? pad.rightY : pad.leftY),
                cfg.deadzone, lx, ly);
            UpdateAxis(0, ly, cfg);   // Y: + = forward
            UpdateAxis(1, lx, cfg);   // X: + = right
            if (axisPos_[0]) held |= kKeyThrottleUp;
            if (axisNeg_[0]) held |= kKeyThrottleDown;
            if (ly >= cfg.turboAt) held |= kKeyTurbo;
            if (axisNeg_[1]) held |= kKeyStrafeLeft;
            if (axisPos_[1]) held |= kKeyStrafeRight;

            // 2. Aim stick: relative mouse (steer + pitch). Stick up aims
            //    up (negative screen dy), matching the UI cursor, unless
            //    the pad-only invert is on.
            float rx = 0.0f, ry = 0.0f;
            UiController::ApplyRadialDeadzone(
                UiController::NormalizeStickAxis(swap ? pad.leftX : pad.rightX),
                UiController::NormalizeStickAxis(swap ? pad.leftY : pad.rightY),
                cfg.deadzone, rx, ry);
            const float baseSpeed = cfg.mouseSpeedPxPerSec > 0.0f ? cfg.mouseSpeedPxPerSec : 520.0f;
            const float sensitivity =
                (cfg.lookSensitivity > 0.0f && cfg.lookSensitivity == cfg.lookSensitivity)
                    ? (cfg.lookSensitivity < 0.1f ? 0.1f
                       : (cfg.lookSensitivity > 4.0f ? 4.0f : cfg.lookSensitivity))
                    : 1.0f;
            const float speed = baseSpeed * sensitivity;
            mouseAccX_ += rx * speed * clampedDt;
            mouseAccY_ += (cfg.invertLook ? ry : -ry) * speed * clampedDt;
            out.mouseDx = static_cast<int>(mouseAccX_);
            out.mouseDy = static_cast<int>(mouseAccY_);
            mouseAccX_ -= static_cast<float>(out.mouseDx);
            mouseAccY_ -= static_cast<float>(out.mouseDy);

            // 3. Buttons through the map: hold actions follow the level,
            //    tap actions fire on the press edge only (no hold-to-repeat:
            //    beacon/target taps must not spam while held).
            const uint32_t down = DigitalInputMask(pad);
            const uint32_t pressed = down & ~prevDown_;
            for (size_t i = 0; i < kPadInputCount; ++i)
            {
                const uint32_t bit = 1u << i;
                const Action action = cfg.map.actions[i];
                if (ActionIsHold(action))
                {
                    if (!(down & bit))
                        continue;
                    if (action == Action::Fire) out.mouseLeftHeld = true;
                    else if (action == Action::WeaponCycle) out.mouseRightHeld = true;
                    else held |= ActionKeyBit(action);
                }
                else if (pressed & bit)
                {
                    if (action == Action::Special) out.middleTap = true;
                    else if (action == Action::Pause) out.escapeTap = true;
                    else taps |= ActionKeyBit(action);
                }
            }

            // 4. Holding View toggles the hint lines, once per hold. Not when
            //    View is mapped to a held action (view:fire): holding it is
            //    then ordinary play.
            const bool viewDown = (down & (1u << static_cast<size_t>(PadInput::View))) != 0;
            if (cfg.hintsEnabled && viewDown && !ActionIsHold(cfg.map[PadInput::View]))
            {
                viewHeldSec_ += clampedDt;
                if (!viewHoldFired_ && viewHeldSec_ >= kHintsHoldSeconds)
                {
                    viewHoldFired_ = true;
                    out.hintsToggle = true;
                }
            }
            else
            {
                viewHeldSec_ = 0.0f;
                viewHoldFired_ = false;
            }

            prevDown_ = down;
            out.heldKeys = held;
            out.tapKeys = taps;
        }

        // Seed the tap edge detector with the buttons held *right now*, so
        // a button held across a context switch (e.g. Start held through
        // the pause menu) does not re-fire its tap on mission re-entry.
        void SeedPrevButtons(uint16_t buttons) noexcept
        {
            GamepadSnapshot pad{};
            pad.buttons = buttons;
            SeedPrev(pad);
        }

        // Same, with the triggers: a remapped trigger can carry a tap action.
        // A View button held across the switch must be released before it
        // can toggle the hints.
        void SeedPrev(const GamepadSnapshot& pad) noexcept
        {
            prevDown_ = DigitalInputMask(pad);
            viewHeldSec_ = 0.0f;
            viewHoldFired_ = (prevDown_ & (1u << static_cast<size_t>(PadInput::View))) != 0;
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

        uint32_t prevDown_ = 0;   // DigitalInputMask of the last frame
        bool axisPos_[2] = { false, false };
        bool axisNeg_[2] = { false, false };
        float mouseAccX_ = 0.0f;
        float mouseAccY_ = 0.0f;
        float viewHeldSec_ = 0.0f;
        bool viewHoldFired_ = false;
    };
} // namespace BZROpenShim::MissionController
