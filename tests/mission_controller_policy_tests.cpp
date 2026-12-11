#include "mission_controller_policy.h"
#include "mission_key_map_policy.h"

#include <cmath>
#include <cstdio>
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
    std::printf("mission_controller_policy_tests: %d checks, %d failures\n", g_Checks, g_Failures);
    return g_Failures == 0 ? 0 : 1;
}
