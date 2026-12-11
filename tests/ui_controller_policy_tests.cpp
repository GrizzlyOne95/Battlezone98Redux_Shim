#include "ui_controller_policy.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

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

    bool Near(float a, float b, float eps = 1e-3f)
    {
        return std::fabs(a - b) <= eps;
    }

    void TestDeadzoneAndCursorDelta()
    {
        using namespace BZROpenShim::UiController;
        float ox = 1.0f, oy = 1.0f;
        ApplyRadialDeadzone(0.10f, -0.10f, 0.20f, ox, oy);
        Check(ox == 0.0f && oy == 0.0f, "inside radial deadzone yields zero");

        ApplyRadialDeadzone(1.0f, 0.0f, 0.20f, ox, oy);
        Check(Near(ox, 1.0f) && Near(oy, 0.0f), "full +X deflection yields 1.0");

        float dx = 0.0f, dy = 0.0f;
        // Full +Y on stick should move screen cursor UP (-Y).
        ComputeCursorDelta(0.0f, 1.0f, 0.1f, 900.0f, 0.20f, 1080, dx, dy);
        Check(Near(dx, 0.0f) && Near(dy, -90.0f), "1080p full +Y stick moves cursor -90px in 0.1s");

        // 2160p scales cursor speed 2x.
        ComputeCursorDelta(1.0f, 0.0f, 0.1f, 900.0f, 0.20f, 2160, dx, dy);
        Check(Near(dx, 180.0f) && Near(dy, 0.0f), "2160p scales cursor speed 2x");
    }

    void TestSpatialNeighborNavigation()
    {
        using namespace BZROpenShim::UiController;
        // 2 columns x 3 rows of buttons:
        // [0] (100,100)  [1] (400,100)
        // [2] (100,200)  [3] (400,200)
        // [4] (100,300)  [5] (400,300)
        const WidgetRect grid[] = {
            { 100.0f, 100.0f, 200.0f, 40.0f },
            { 400.0f, 100.0f, 200.0f, 40.0f },
            { 100.0f, 200.0f, 200.0f, 40.0f },
            { 400.0f, 200.0f, 200.0f, 40.0f },
            { 100.0f, 300.0f, 200.0f, 40.0f },
            { 400.0f, 300.0f, 200.0f, 40.0f },
        };
        constexpr size_t n = sizeof(grid) / sizeof(grid[0]);

        Check(FindClosestWidget(grid, n, 150.0f, 120.0f) == 0, "point inside widget 0 selects 0");
        Check(FindClosestWidget(grid, n, 50.0f, 120.0f) == 0, "point left of widget 0 selects nearest 0");

        Check(FindBestNeighbor(grid, n, grid[0].CenterX(), grid[0].CenterY(), 0, Direction::Down) == 2,
              "Down from 0 goes to 2");
        Check(FindBestNeighbor(grid, n, grid[0].CenterX(), grid[0].CenterY(), 0, Direction::Right) == 1,
              "Right from 0 goes to 1");
        Check(FindBestNeighbor(grid, n, grid[0].CenterX(), grid[0].CenterY(), 0, Direction::Up) == -1,
              "Up from top row returns -1");
        Check(FindBestNeighbor(grid, n, grid[0].CenterX(), grid[0].CenterY(), 0, Direction::Left) == -1,
              "Left from left col returns -1");
        Check(FindBestNeighbor(grid, n, grid[3].CenterX(), grid[3].CenterY(), 3, Direction::Left) == 2,
              "Left from 3 goes to 2");
        Check(FindBestNeighbor(grid, n, grid[3].CenterX(), grid[3].CenterY(), 3, Direction::Up) == 1,
              "Up from 3 goes to 1");
        Check(FindBestNeighbor(grid, n, grid[3].CenterX(), grid[3].CenterY(), 3, Direction::Down) == 5,
              "Down from 3 goes to 5");
    }

    void TestButtonsRepeatScrollAndReset()
    {
        using namespace BZROpenShim::UiController;
        Config cfg{};
        cfg.enabled = true;
        cfg.cursorSpeedPxPerSec = 900.0f;
        cfg.deadzone = 0.20f;
        cfg.scrollNotchesPerSec = 10.0f;
        cfg.repeatInitialDelaySec = 0.30f;
        cfg.repeatIntervalSec = 0.10f;

        Processor proc;
        proc.SyncExternalCursor(640.0f, 360.0f, true);
        Check(proc.ActiveSource() == InputSource::MouseKeyboard, "physical mouse sets MouseKeyboard source");

        GamepadSnapshot pad{};
        pad.connected = true;
        pad.buttons = kBtnA | kBtnDpadDown | kBtnB | kBtnLeftShoulder;
        FrameOutput out{};
        proc.Step(pad, cfg, 0.016f, 1280, 720, out);
        Check(out.leftMouseDown && !out.leftMouseUp, "A press fires leftMouseDown");
        Check(out.dpadStepped && out.dpadDirection == Direction::Down, "D-pad down fires on initial press");
        Check(out.escapePressed, "B press fires escapePressed");
        Check(out.pagePrevPressed, "LB press fires pagePrevPressed");
        Check(out.activeSource == InputSource::Controller, "controller input switches activeSource");
        Check(proc.IsLeftMouseHeld(), "left mouse held while A is down");

        // Holding buttons next frame: no duplicate edges, no repeat yet.
        proc.Step(pad, cfg, 0.10f, 1280, 720, out);
        Check(!out.leftMouseDown && !out.leftMouseUp, "holding A does not re-fire press/release");
        Check(!out.escapePressed && !out.pagePrevPressed, "holding B/LB does not re-fire");
        Check(!out.dpadStepped, "D-pad does not repeat before initial delay");

        // Advance past repeat initial delay -> D-pad repeats.
        proc.Step(pad, cfg, 0.08f, 1280, 720, out);
        proc.Step(pad, cfg, 0.08f, 1280, 720, out);
        proc.Step(pad, cfg, 0.08f, 1280, 720, out);
        Check(out.dpadStepped && out.dpadDirection == Direction::Down, "D-pad repeats after initial delay");

        // Focus loss / Reset while A is still held must release left mouse button.
        proc.Reset(out);
        Check(out.leftMouseUp, "Reset releases held left mouse button");
        Check(!proc.IsLeftMouseHeld(), "left mouse no longer held after Reset");

        // Right stick scroll and LT fast scroll.
        GamepadSnapshot scrollPad{};
        scrollPad.connected = true;
        scrollPad.rightY = 32767;
        scrollPad.leftTrigger = 200;
        proc.Step(scrollPad, cfg, 0.10f, 1280, 720, out);
        // 10 notches/s * 0.10s = 1 notch (+120) + LT initial fire (+360) = +480.
        Check(out.wheelDelta == 480, "Right stick +Y and LT emit combined wheel delta");

        // Clamping at viewport bounds.
        GamepadSnapshot clampPad{};
        clampPad.connected = true;
        clampPad.leftX = 32767;
        proc.SetCursorPosition(1275.0f, 10.0f);
        proc.Step(clampPad, cfg, 0.10f, 1280, 720, out);
        Check(out.cursorMoved && Near(out.cursorX, 1279.0f), "cursor clamps to right viewport edge");
    }

    void TestBackButtonAndKindHelpers()
    {
        using namespace BZROpenShim::UiController;
        Config cfg{};
        cfg.enabled = true;

        Processor proc;
        GamepadSnapshot pad{};
        pad.connected = true;
        pad.buttons = kBtnBack | kBtnY;
        FrameOutput out{};
        proc.Step(pad, cfg, 0.016f, 1280, 720, out);
        Check(out.backPressed, "View/Back edge sets backPressed (legend toggle)");
        Check(out.filterPressed, "Y edge sets filterPressed (text-field focus)");
        proc.Step(pad, cfg, 0.016f, 1280, 720, out);
        Check(!out.backPressed && !out.filterPressed, "held Back/Y do not re-fire");

        // dpadFocusEnabled = false suppresses stepping entirely.
        cfg.dpadFocusEnabled = false;
        pad.buttons = kBtnDpadDown;
        proc.Step(pad, cfg, 0.016f, 1280, 720, out);
        Check(!out.dpadStepped, "dpadFocusEnabled=false suppresses D-pad stepping");

        // Context re-entry: a button held across the switch (seeded after
        // Reset) must not re-fire as a fresh edge.
        cfg.dpadFocusEnabled = true;
        Processor reentered;
        GamepadSnapshot held{};
        held.connected = true;
        held.buttons = kBtnA;
        FrameOutput rout{};
        reentered.Reset(rout);
        reentered.SeedPrevButtons(held.buttons);
        reentered.Step(held, cfg, 0.016f, 1280, 720, rout);
        Check(!rout.leftMouseDown && !reentered.IsLeftMouseHeld(),
              "seeded held A does not click on UI re-entry");
        held.buttons = 0;
        reentered.Step(held, cfg, 0.016f, 1280, 720, rout);
        Check(!rout.leftMouseUp, "seeded A release does not emit a phantom up");

        // Kind-aware lookup: nearest editbox, containing wins over near.
        const WidgetRect widgets[] = {
            { 100.0f, 100.0f, 200.0f, 40.0f, WidgetKind::Other },
            { 500.0f, 100.0f, 300.0f, 40.0f, WidgetKind::Editbox },
            { 500.0f, 300.0f, 300.0f, 40.0f, WidgetKind::Slider },
        };
        constexpr size_t n = sizeof(widgets) / sizeof(widgets[0]);
        Check(FindNearestOfKind(widgets, n, 520.0f, 310.0f, WidgetKind::Editbox) == 1,
              "nearest editbox found from slider area");
        Check(FindNearestOfKind(widgets, n, 650.0f, 390.0f, WidgetKind::Slider) == 2,
              "nearest slider found below the editbox");
        Check(FindNearestOfKind(widgets, n, 100.0f, 100.0f, WidgetKind::ComboBox) == -1,
              "no combo box returns -1");

        // Slider step: 1/8 track per press, clamped inside the track.
        float sx = 0.0f, sy = 0.0f;
        SliderStepPoint(widgets[2], 650.0f, Direction::Right, sx, sy);
        Check(Near(sx, 687.5f) && Near(sy, 320.0f), "slider right step moves 1/8 width");
        SliderStepPoint(widgets[2], 760.0f, Direction::Right, sx, sy);
        Check(Near(sx, 781.25f), "slider step clamps to track end");
        SliderStepPoint(widgets[2], sx, Direction::Left, sx, sy);
        Check(Near(sx, 743.75f), "slider left step reverses");
    }

    void TestFilterPadDuringCapture()
    {
        using namespace BZROpenShim::UiController;
        GamepadSnapshot pad{};
        pad.connected = true;
        pad.buttons = static_cast<uint16_t>(kBtnLeftShoulder | kBtnRightShoulder | kBtnStart |
                                            kBtnA | kBtnX | kBtnY | kBtnBack | kBtnDpadDown | kBtnB);
        pad.leftTrigger = 255;
        pad.rightTrigger = 255;
        pad.leftX = 12000;
        pad.rightY = -9000;
        const GamepadSnapshot filtered = FilterPadDuringCapture(pad);
        Check(filtered.buttons == kBtnB, "capture keeps only B of the buttons");
        Check(filtered.leftTrigger == 0 && filtered.rightTrigger == 0, "capture clears both triggers");
        Check(filtered.connected && filtered.leftX == 12000 && filtered.rightY == -9000,
              "capture leaves the sticks and the connection alone");

        GamepadSnapshot noB = pad;
        noB.buttons = static_cast<uint16_t>(kBtnRightShoulder | kBtnStart);
        Check(FilterPadDuringCapture(noB).buttons == 0, "capture without B passes no button");

        // Through the processor: RB, LB and Start post nothing during capture,
        // B still posts Escape (the cancel).
        Config cfg{};
        cfg.enabled = true;
        Processor proc{};
        FrameOutput out{};
        GamepadSnapshot shoulders{};
        shoulders.connected = true;
        shoulders.buttons = static_cast<uint16_t>(kBtnLeftShoulder | kBtnRightShoulder | kBtnStart);
        proc.Step(FilterPadDuringCapture(shoulders), cfg, 0.016f, 1280, 720, out);
        Check(!out.pagePrevPressed && !out.pageNextPressed && !out.enterPressed,
              "LB/RB/Start post no PageUp/PageDown/Enter during capture");
        GamepadSnapshot cancel = shoulders;
        cancel.buttons = static_cast<uint16_t>(cancel.buttons | kBtnB);
        proc.Step(FilterPadDuringCapture(cancel), cfg, 0.016f, 1280, 720, out);
        Check(out.escapePressed && !out.pageNextPressed, "B still posts Escape during capture");

        // A held when capture starts is released (no stuck synthetic click).
        Processor clicker{};
        GamepadSnapshot a{};
        a.connected = true;
        a.buttons = kBtnA;
        clicker.Step(a, cfg, 0.016f, 1280, 720, out);
        Check(out.leftMouseDown && clicker.IsLeftMouseHeld(), "A press before capture clicks");
        clicker.Step(FilterPadDuringCapture(a), cfg, 0.016f, 1280, 720, out);
        Check(out.leftMouseUp && !clicker.IsLeftMouseHeld(), "capture start releases the held A click");
    }
}

int main()
{
    TestFilterPadDuringCapture();
    TestDeadzoneAndCursorDelta();
    TestSpatialNeighborNavigation();
    TestButtonsRepeatScrollAndReset();
    TestBackButtonAndKindHelpers();
    std::printf("ui_controller_policy_tests: %d checks, %d failures\n", g_Checks, g_Failures);
    return g_Failures == 0 ? 0 : 1;
}
