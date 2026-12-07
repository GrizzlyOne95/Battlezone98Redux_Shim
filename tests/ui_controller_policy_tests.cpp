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
}

int main()
{
    TestDeadzoneAndCursorDelta();
    TestSpatialNeighborNavigation();
    TestButtonsRepeatScrollAndReset();
    std::printf("ui_controller_policy_tests: %d checks, %d failures\n", g_Checks, g_Failures);
    return g_Failures == 0 ? 0 : 1;
}
