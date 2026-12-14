#include "mission_controller_policy.h"
#include "mission_key_map_policy.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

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

    // ---- #1476: layouts, overrides, look sensitivity, invert, hints ----

    void TestDefaultLayoutMatchesFixedMapping()
    {
        const ButtonMap map = MakeLayoutMap(Layout::Default);
        Check(!map.swapSticks, "default layout keeps left stick drive, right stick aim");
        Check(map[PadInput::A] == Action::Jump && map[PadInput::B] == Action::Deploy &&
              map[PadInput::X] == Action::Special && map[PadInput::Y] == Action::Link,
              "default layout face buttons");
        Check(map[PadInput::LB] == Action::ZoomOut && map[PadInput::RB] == Action::ZoomIn &&
              map[PadInput::LT] == Action::WeaponCycle && map[PadInput::RT] == Action::Fire,
              "default layout shoulders and triggers");
        Check(map[PadInput::DpadUp] == Action::FrontalTarget && map[PadInput::DpadDown] == Action::Beacon &&
              map[PadInput::DpadLeft] == Action::TrackYawLeft && map[PadInput::DpadRight] == Action::TrackYawRight,
              "default layout D-pad");
        Check(map[PadInput::Start] == Action::Pause && map[PadInput::View] == Action::Center &&
              map[PadInput::L3] == Action::Cloak && map[PadInput::R3] == Action::ZoomReset,
              "default layout Start, View and stick clicks");

        // A default-constructed Config carries the same map, so a build
        // that never reads the new keys behaves as before.
        const Config cfg{};
        bool same = cfg.map.swapSticks == map.swapSticks;
        for (size_t i = 0; i < kPadInputCount; ++i)
            same = same && cfg.map.actions[i] == map.actions[i];
        Check(same, "Config defaults to the default layout");
        Check(cfg.lookSensitivity == 1.0f && !cfg.invertLook && !cfg.hintsEnabled,
              "Config defaults: 100% look, no invert, hints off");

        // Every preset keeps every action reachable.
        for (const Layout layout : { Layout::Default, Layout::Southpaw, Layout::BumperJumper })
        {
            const ButtonMap preset = MakeLayoutMap(layout);
            uint32_t seen = 0;
            for (size_t i = 0; i < kPadInputCount; ++i)
                seen |= 1u << static_cast<uint32_t>(preset.actions[i]);
            Check(seen == ((1u << kActionCount) - 1u) - 1u, "a preset maps every action exactly once");
        }
    }

    void TestParseLayout()
    {
        Check(ParseLayout("default") == Layout::Default && ParseLayout("") == Layout::Default &&
              ParseLayout("0") == Layout::Default, "default layout names");
        Check(ParseLayout("southpaw") == Layout::Southpaw && ParseLayout("Southpaw") == Layout::Southpaw &&
              ParseLayout("1") == Layout::Southpaw, "southpaw layout names");
        Check(ParseLayout("bumperjumper") == Layout::BumperJumper &&
              ParseLayout("Bumper Jumper") == Layout::BumperJumper &&
              ParseLayout("bumper_jumper") == Layout::BumperJumper && ParseLayout("2") == Layout::BumperJumper,
              "bumper jumper layout names");
        Check(ParseLayout("lefty") == Layout::Default && ParseLayout("southpaws") == Layout::Default &&
              ParseLayout("3") == Layout::Default, "unknown layout text falls back to default");
    }

    void TestSouthpawLayout()
    {
        Config cfg = EnabledCfg();
        cfg.map = MakeLayoutMap(Layout::Southpaw);
        Processor proc;
        FrameOutput out{};

        // Right stick forward now drives; it must not move the mouse.
        BU::GamepadSnapshot pad{};
        pad.connected = true;
        pad.rightY = 32767;
        proc.Step(pad, cfg, 0.10f, out);
        Check((out.heldKeys & kKeyThrottleUp) != 0 && (out.heldKeys & kKeyTurbo) != 0,
              "southpaw: right stick forward holds throttle and turbo");
        Check(out.mouseDx == 0 && out.mouseDy == 0, "southpaw: the drive stick does not aim");

        // Left stick now aims.
        pad.rightY = 0;
        pad.leftX = 32767;
        proc.Step(pad, cfg, 0.10f, out);
        Check(out.mouseDx == 52 && out.heldKeys == 0, "southpaw: left stick right aims right and drives nothing");

        // Stick clicks swap with the sticks.
        pad.leftX = 0;
        pad.buttons = BU::kBtnLeftThumb;
        proc.Step(pad, cfg, 0.016f, out);
        Check((out.tapKeys & kKeyZoomReset) != 0 && (out.tapKeys & kKeyCloak) == 0,
              "southpaw: L3 taps zoom reset");
        pad.buttons = BU::kBtnRightThumb;
        proc.Step(pad, cfg, 0.016f, out);
        Check((out.tapKeys & kKeyCloak) != 0, "southpaw: R3 taps cloak");
    }

    void TestBumperJumperLayout()
    {
        Config cfg = EnabledCfg();
        cfg.map = MakeLayoutMap(Layout::BumperJumper);
        Processor proc;
        FrameOutput out{};

        BU::GamepadSnapshot pad{};
        pad.connected = true;
        pad.buttons = BU::kBtnLeftShoulder;
        proc.Step(pad, cfg, 0.016f, out);
        Check((out.heldKeys & kKeyJump) != 0 && (out.heldKeys & kKeyZoomOut) == 0,
              "bumper jumper: LB holds jump");
        pad.buttons = BU::kBtnA;
        proc.Step(pad, cfg, 0.016f, out);
        Check((out.heldKeys & kKeyZoomOut) != 0 && (out.heldKeys & kKeyJump) == 0,
              "bumper jumper: A holds zoom out");
        pad.buttons = BU::kBtnRightShoulder | BU::kBtnB;
        proc.Step(pad, cfg, 0.016f, out);
        Check((out.heldKeys & kKeyZoomIn) != 0 && (out.heldKeys & kKeyDeploy) != 0,
              "bumper jumper: RB and B are unchanged");
    }

    void TestButtonOverrides()
    {
        ButtonMap map = MakeLayoutMap(Layout::Default);
        OverrideResult r = ApplyButtonOverrides(map, "");
        Check(r.applied == 0 && r.rejected == 0, "an empty override list changes nothing");

        r = ApplyButtonOverrides(map, " A:deploy , B = jump; lt:special;Back:none ,, D-pad_Up:beacon ");
        Check(r.applied == 5 && r.rejected == 0, "five overrides parse with loose spacing, case and separators");
        Check(map[PadInput::A] == Action::Deploy && map[PadInput::B] == Action::Jump,
              "overrides swap A and B");
        Check(map[PadInput::LT] == Action::Special, "a trigger can carry a tap action");
        Check(map[PadInput::View] == Action::None, "Back is View, and none unbinds it");
        Check(map[PadInput::DpadUp] == Action::Beacon, "D-pad_Up is accepted for up");
        Check(map[PadInput::RT] == Action::Fire && map[PadInput::Start] == Action::Pause,
              "inputs not named keep the layout's action");

        ButtonMap bad = MakeLayoutMap(Layout::Default);
        r = ApplyButtonOverrides(bad, "Q:jump, A:fly, jump, A, :fire, X:link");
        Check(r.applied == 1 && r.rejected == 5, "bad entries are counted and skipped, good ones still apply");
        Check(bad[PadInput::X] == Action::Link && bad[PadInput::A] == Action::Jump,
              "a rejected entry leaves its input alone");

        // A trigger mapped to a tap fires once per pull, and a trigger held
        // across a context switch (seeded) does not fire at all.
        Config cfg = EnabledCfg();
        cfg.map = map;
        Processor proc;
        FrameOutput out{};
        BU::GamepadSnapshot pad{};
        pad.connected = true;
        pad.leftTrigger = 255;
        proc.Step(pad, cfg, 0.016f, out);
        Check(out.middleTap && !out.mouseRightHeld, "LT remapped to special taps MMB, not RMB");
        proc.Step(pad, cfg, 0.016f, out);
        Check(!out.middleTap, "a held trigger tap does not repeat");
        Processor seeded;
        seeded.Reset(out);
        seeded.SeedPrev(pad);
        seeded.Step(pad, cfg, 0.016f, out);
        Check(!out.middleTap, "a trigger held across re-entry does not tap");

        // Unbound input: nothing at all.
        pad = BU::GamepadSnapshot{};
        pad.connected = true;
        pad.buttons = BU::kBtnBack;
        Processor quiet;
        quiet.Step(pad, cfg, 0.016f, out);
        Check(out.tapKeys == 0 && out.heldKeys == 0 && !out.middleTap && !out.escapeTap,
              "an input mapped to none sends nothing");

        // Fire can move to a face button and still be a level hold.
        ButtonMap faceFire = MakeLayoutMap(Layout::Default);
        ApplyButtonOverrides(faceFire, "x:fire");
        cfg.map = faceFire;
        pad.buttons = BU::kBtnX;
        Processor hold;
        hold.Step(pad, cfg, 0.016f, out);
        hold.Step(pad, cfg, 0.016f, out);
        Check(out.mouseLeftHeld && !out.middleTap, "fire on X holds LMB for as long as X is down");
    }

    void TestLookSensitivityAndInvert()
    {
        Check(LookSensitivityFromPercent(100) == 1.0f, "100% is the built-in look speed");
        Check(LookSensitivityFromPercent(0) == 0.1f && LookSensitivityFromPercent(-50) == 0.1f,
              "look sensitivity clamps up to 10%");
        Check(LookSensitivityFromPercent(100000) == 4.0f, "look sensitivity clamps down to 400%");

        Config cfg = EnabledCfg();
        BU::GamepadSnapshot pad{};
        pad.connected = true;
        pad.rightX = 32767;
        FrameOutput out{};

        cfg.lookSensitivity = LookSensitivityFromPercent(200);
        Processor fast;
        fast.Step(pad, cfg, 0.10f, out);
        Check(out.mouseDx == 104, "200% doubles the stick look speed");

        cfg.lookSensitivity = LookSensitivityFromPercent(50);
        Processor slow;
        slow.Step(pad, cfg, 0.10f, out);
        Check(out.mouseDx == 26, "50% halves the stick look speed");

        cfg.lookSensitivity = std::nanf("");
        Processor nan;
        nan.Step(pad, cfg, 0.10f, out);
        Check(out.mouseDx == 52, "a non-finite sensitivity falls back to 100%");

        cfg.lookSensitivity = 1.0f;
        cfg.invertLook = true;
        pad.rightX = 0;
        pad.rightY = 32767;
        Processor inverted;
        inverted.Step(pad, cfg, 0.10f, out);
        Check(out.mouseDy == 52, "invert look: stick up aims down (+52px)");
        pad.rightY = 0;
        pad.rightX = 32767;
        inverted.Step(pad, cfg, 0.10f, out);
        Check(out.mouseDx == 52, "invert look leaves the horizontal axis alone");
    }

    void TestHintsToggle()
    {
        Config cfg = EnabledCfg();
        cfg.hintsEnabled = true;
        Processor proc;
        FrameOutput out{};
        BU::GamepadSnapshot pad{};
        pad.connected = true;
        pad.buttons = BU::kBtnBack;

        int toggles = 0;
        bool centerOnPress = false;
        for (int frame = 0; frame < 120; ++frame)   // two seconds at 60 fps
        {
            proc.Step(pad, cfg, 1.0f / 60.0f, out);
            if (frame == 0)
                centerOnPress = (out.tapKeys & kKeyCenter) != 0;
            if (out.hintsToggle)
            {
                ++toggles;
                Check(frame >= 30 && frame <= 40, "the hint toggle fires about 0.6 s into the hold");
            }
        }
        Check(centerOnPress, "View still taps its own action on the press");
        Check(toggles == 1, "one long hold toggles the hints once");

        // Release and hold again: a second toggle.
        pad.buttons = 0;
        proc.Step(pad, cfg, 1.0f / 60.0f, out);
        pad.buttons = BU::kBtnBack;
        toggles = 0;
        for (int frame = 0; frame < 60; ++frame)
        {
            proc.Step(pad, cfg, 1.0f / 60.0f, out);
            toggles += out.hintsToggle ? 1 : 0;
        }
        Check(toggles == 1, "a second hold toggles again");

        // View mapped to a held action: holding it is play, not a toggle.
        Config fireCfg = cfg;
        ApplyButtonOverrides(fireCfg.map, "view:fire");
        Processor fireProc;
        toggles = 0;
        for (int frame = 0; frame < 60; ++frame)
        {
            fireProc.Step(pad, fireCfg, 1.0f / 60.0f, out);
            toggles += out.hintsToggle ? 1 : 0;
        }
        Check(toggles == 0, "View mapped to a held action never toggles the hints");
        Check(out.mouseLeftHeld, "View mapped to fire holds fire");

        // A short tap never toggles.
        Processor tap;
        toggles = 0;
        for (int frame = 0; frame < 20; ++frame)
        {
            tap.Step(pad, cfg, 1.0f / 60.0f, out);
            toggles += out.hintsToggle ? 1 : 0;
        }
        pad.buttons = 0;
        tap.Step(pad, cfg, 1.0f / 60.0f, out);
        Check(toggles == 0 && !out.hintsToggle, "a short View tap does not toggle the hints");

        // With the option off the hold does nothing.
        cfg.hintsEnabled = false;
        pad.buttons = BU::kBtnBack;
        Processor off;
        toggles = 0;
        for (int frame = 0; frame < 120; ++frame)
        {
            off.Step(pad, cfg, 1.0f / 60.0f, out);
            toggles += out.hintsToggle ? 1 : 0;
        }
        Check(toggles == 0, "hints off: holding View toggles nothing");

        // View held across a context switch must be released first.
        cfg.hintsEnabled = true;
        Processor seeded;
        seeded.Reset(out);
        seeded.SeedPrev(pad);
        toggles = 0;
        for (int frame = 0; frame < 120; ++frame)
        {
            seeded.Step(pad, cfg, 1.0f / 60.0f, out);
            toggles += out.hintsToggle ? 1 : 0;
        }
        Check(toggles == 0, "View held through re-entry does not toggle until released");
    }

    void TestHintLines()
    {
        char line[200] = {};
        const ButtonMap def = MakeLayoutMap(Layout::Default);

        size_t len = BuildHintLine(def, 0, line, sizeof(line));
        Check(len == std::strlen(line), "BuildHintLine returns the written length");
        Check(std::string(line) ==
                  "Pad 1/3: Left Stick Move - Right Stick Aim - RT Fire - LT Next weapon - "
                  "A Jump - B Deploy - X Special - Y Link",
              "default hints page 1");
        BuildHintLine(def, 1, line, sizeof(line));
        Check(std::string(line) ==
                  "Pad 2/3: LB Zoom out - RB Zoom in - D-pad Up Target - D-pad Down Beacon - "
                  "D-pad Left Track left - D-pad Right Track right",
              "default hints page 2");
        BuildHintLine(def, 2, line, sizeof(line));
        Check(std::string(line) ==
                  "Pad 3/3: Start Pause - View Center view - L3 Cloak - R3 Zoom reset - "
                  "Hold View Hide hints",
              "default hints page 3");

        const ButtonMap south = MakeLayoutMap(Layout::Southpaw);
        BuildHintLine(south, 0, line, sizeof(line));
        Check(std::strstr(line, "Right Stick Move - Left Stick Aim") != nullptr,
              "southpaw hints name the swapped sticks");

        ButtonMap custom = MakeLayoutMap(Layout::Default);
        ApplyButtonOverrides(custom, "start:none, view:none, a:fire");
        BuildHintLine(custom, 2, line, sizeof(line));
        Check(std::string(line) == "Pad 3/3: L3 Cloak - R3 Zoom reset - Hold View Hide hints",
              "inputs mapped to none are left out of the hints");
        BuildHintLine(custom, 0, line, sizeof(line));
        Check(std::strstr(line, "A Fire") != nullptr, "hints follow a custom override");

        // The widest possible page still fits the one-line notice.
        ButtonMap wide = MakeLayoutMap(Layout::Southpaw);
        for (size_t i = 0; i < kPadInputCount; ++i)
            wide.actions[i] = Action::TrackYawRight;
        bool fits = true;
        for (int page = 0; page < kHintPageCount; ++page)
            fits = fits && BuildHintLine(wide, page, line, sizeof(line)) <= kHintLineMax;
        Check(fits, "every hint page fits the notice line");

        // Truncation is safe and always terminated.
        char small[16];
        std::memset(small, 'x', sizeof(small));
        len = BuildHintLine(def, 0, small, sizeof(small));
        Check(len == sizeof(small) - 1 && small[sizeof(small) - 1] == '\0',
              "a small buffer is filled and terminated");
        Check(BuildHintLine(def, 0, nullptr, 0) == 0 && BuildHintLine(def, 0, small, 0) == 0,
              "no buffer writes nothing");
    }
}

namespace
{
    const ResolvedMissionKey& KeyFor(const std::array<ResolvedMissionKey, kMissionKeyDefs.size()>& keys,
                                     uint32_t bit)
    {
        for (const auto& k : keys)
        {
            if (k.bit == bit)
                return k;
        }
        static const ResolvedMissionKey none{};
        return none;
    }

    void TestKeyNameTable()
    {
        KeyScancode k{};
        Check(TryScancodeForKeyName("Q", k) && k.scancode == 0x10 && !k.extended, "Q is scancode 0x10");
        Check(TryScancodeForKeyName("q", k) && k.scancode == 0x10, "key names match without case");
        Check(TryScancodeForKeyName("GreyPlus", k) && k.scancode == 0x4E && !k.extended,
              "GreyPlus is numpad plus, not an E0 key");
        Check(TryScancodeForKeyName("GreyMinus", k) && k.scancode == 0x4A && !k.extended,
              "GreyMinus is numpad minus, not an E0 key");
        Check(TryScancodeForKeyName("Insert", k) && k.scancode == 0x52 && !k.extended,
              "Insert is the keypad key 0x52");
        Check(TryScancodeForKeyName("GreyInsert", k) && k.scancode == 0x52 && k.extended,
              "GreyInsert is E0 0x52");
        Check(TryScancodeForKeyName("GreyLeftArrow", k) && k.scancode == 0x4B && k.extended,
              "GreyLeftArrow is E0 0x4B");
        Check(TryScancodeForKeyName("F12", k) && k.scancode == 0x58, "F12 is 0x58");
        Check(TryScancodeForKeyName("LeftBackSlash", k) && k.scancode == 0x56, "LeftBackSlash is 0x56");
        Check(!TryScancodeForKeyName("KeypadEnter", k), "KeypadEnter (engine code 0x55) is not guessed");
        Check(!TryScancodeForKeyName("RightCtrl", k), "RightCtrl is not guessed");
        Check(!TryScancodeForKeyName("GreySlash", k), "GreySlash is not guessed");
        Check(!TryScancodeForKeyName("", k), "an empty name is unknown");
    }

    void TestDefaultsTable()
    {
        uint32_t seen = 0;
        bool unique = true;
        for (const MissionKeyDef& def : kMissionKeyDefs)
        {
            if (seen & def.bit)
                unique = false;
            seen |= def.bit;
            Check(def.defaultKey.scancode != 0, "every action has a default key");
        }
        Check(unique, "each action bit appears once");
        Check(seen == ((kKeyTrackYawRight << 1) - 1), "the table covers every action bit");

        const auto keys = ResolveMissionKeys(nullptr);
        bool allDefault = true;
        for (size_t i = 0; i < keys.size(); ++i)
        {
            allDefault = allDefault && keys[i].source == KeySource::Default &&
                         keys[i].key.scancode == kMissionKeyDefs[i].defaultKey.scancode &&
                         keys[i].key.extended == kMissionKeyDefs[i].defaultKey.extended;
        }
        Check(allDefault, "without a readable map every action keeps its stock key");
    }

    void TestStockLikeMap()
    {
        constexpr std::string_view kMap =
            "# test map in the stock format\r\n"
            "center_player {\r\n\t+ keyboard\tC\r\n\t+ program\tControlMode\r\n}\r\n"
            "turbo {\r\n\t+ keyboard W\r\n\t- program\tEditMode\r\n}\r\n"
            "throttle_up {\r\n\t+ keyboard Q\r\n\t- program\tEditMode\r\n}\r\n"
            "throttle_down {\r\n\t+ keyboard S\r\n}\r\n"
            "strafe_right {\r\n\t+ keyboard D\r\n}\r\n"
            "strafe_left {\r\n\t+ keyboard A\r\n}\r\n"
            "jump {\r\n\t+ keyboard E\r\n\t- keyboard\tLeftControl\r\n\t- program\tEditMode\r\n}\r\n"
            "weapon_link {\r\n\t+ keyboard\tL\r\n}\r\n"
            "eject {\r\n\t+ keyboard\tB\r\n\t+ keyboard\tLeftControl\r\n}\r\n"
            "cloak {\r\n\t+ keyboard\tG\r\n}\r\n"
            "deploy {\r\n\t+ keyboard\tK\r\n}\r\n"
            "frontal_target {\r\n\t+ keyboard\tT\r\n}\r\n"
            "drop_beacon {\r\n\t+ keyboard\tP\r\n}\r\n"
            "track_yaw_plus {\r\n\t+ keyboard\tGreyRightArrow\r\n}\r\n"
            "track_yaw_minus {\r\n\t+ keyboard\tGreyLeftArrow\r\n}\r\n"
            "zoom_factor_plus {\r\n\t+ keyboard\tGreyPlus\r\n}\r\n"
            "zoom_factor_plus {\r\n\t+ keyboard\tEqual\r\n}\r\n"
            "zoom_factor_minus {\r\n\t+ keyboard\tGreyMinus\r\n}\r\n"
            "zoom_factor_minus {\r\n\t+ keyboard\tMinus\r\n}\r\n"
            "zoom_factor_reset {\r\n\t+ keyboard\tGreyInsert\r\n}\r\n";
        const auto keys = ResolveMissionKeys(&kMap);
        bool matchesDefaults = true;
        for (size_t i = 0; i < keys.size(); ++i)
        {
            const bool expectMap = kMissionKeyDefs[i].command != nullptr;
            matchesDefaults = matchesDefaults &&
                              keys[i].source == (expectMap ? KeySource::InputMap : KeySource::Default) &&
                              keys[i].key.scancode == kMissionKeyDefs[i].defaultKey.scancode &&
                              keys[i].key.extended == kMissionKeyDefs[i].defaultKey.extended;
            if (!matchesDefaults)
            {
                std::fprintf(stderr, "  first mismatch: %s\n",
                             kMissionKeyDefs[i].command ? kMissionKeyDefs[i].command : "(center)");
                break;
            }
        }
        Check(matchesDefaults, "a stock-format map resolves to the same keys as the defaults");
        Check(KeyFor(keys, kKeyZoomIn).keyName == "GreyPlus", "the first of two zoom blocks wins");
        Check(KeyFor(keys, kKeyCenter).source == KeySource::Default, "center view stays on its fixed key");
    }

    void TestRebindsAndUnbound()
    {
        constexpr std::string_view kMap =
            "throttle_up { # rebound\n  + keyboard Z\n}\n"
            "throttle_down {\n  +keyboard   X   # trailing comment\n}\n"
            "deploy {\n  + keyboard K\n  + keyboard LeftShift\n}\n"
            "weapon_link {\n  + mouse MiddleBtn\n}\n"
            "cloak {\n  + keyboard KeypadEnter\n}\n"
            "jump {\n  + keyboard E\n  + keyboard LeftShift\n}\n"
            "jump {\n  + keyboard Space\n}\n"
            "zoom_factor_reset {\n  + keyboard GreyHome\n}";
        const auto keys = ResolveMissionKeys(&kMap);
        Check(KeyFor(keys, kKeyThrottleUp).source == KeySource::InputMap &&
                  KeyFor(keys, kKeyThrottleUp).key.scancode == 0x2C,
              "a rebind to Z is followed");
        Check(KeyFor(keys, kKeyThrottleDown).key.scancode == 0x2D, "loose spacing and a trailing comment parse");
        Check(KeyFor(keys, kKeyDeploy).source == KeySource::Unbound && KeyFor(keys, kKeyDeploy).key.scancode == 0,
              "a chord-only action is left unbound, not sent as the stock key");
        Check(KeyFor(keys, kKeyLink).source == KeySource::Unbound, "a mouse-only action is left unbound");
        Check(KeyFor(keys, kKeyCloak).source == KeySource::Unbound &&
                  KeyFor(keys, kKeyCloak).keyName == "KeypadEnter",
              "an unknown key name leaves the action unbound and names the key");
        Check(KeyFor(keys, kKeyJump).source == KeySource::InputMap && KeyFor(keys, kKeyJump).key.scancode == 0x39,
              "a later single-key block is used when the first is a chord");
        Check(KeyFor(keys, kKeyZoomReset).key.scancode == 0x47 && KeyFor(keys, kKeyZoomReset).key.extended,
              "a block without a trailing newline still closes; GreyHome is E0 0x47");
        Check(KeyFor(keys, kKeyTurbo).source == KeySource::Default && KeyFor(keys, kKeyTurbo).key.scancode == 0x11,
              "an action missing from the map keeps its stock key");
    }

    void TestBz2SchemeMap()
    {
        // [Gameplay] Bz2ControlScheme: C deploys and K links weapons.
        constexpr std::string_view kMap =
            "deploy {\n\t+ keyboard\tC\n}\n"
            "weapon_link {\n\t+ keyboard\tK\n}\n";
        const auto keys = ResolveMissionKeys(&kMap);
        Check(KeyFor(keys, kKeyDeploy).key.scancode == 0x2E, "BZ2 scheme: B on the pad deploys with C");
        Check(KeyFor(keys, kKeyLink).key.scancode == 0x25, "BZ2 scheme: Y on the pad links with K");
    }
}

int main()
{
    TestKeyNameTable();
    TestDefaultsTable();
    TestStockLikeMap();
    TestRebindsAndUnbound();
    TestBz2SchemeMap();
    TestStickDriveAndHysteresis();
    TestButtonsAndTaps();
    TestRightStickMouse();
    TestDefaultLayoutMatchesFixedMapping();
    TestParseLayout();
    TestSouthpawLayout();
    TestBumperJumperLayout();
    TestButtonOverrides();
    TestLookSensitivityAndInvert();
    TestHintsToggle();
    TestHintLines();
    std::printf("mission_controller_policy_tests: %d checks, %d failures\n", g_Checks, g_Failures);
    return g_Failures == 0 ? 0 : 1;
}
