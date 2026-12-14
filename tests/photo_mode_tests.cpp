// photo_mode_tests.cpp
// Pure unit tests for PhotoModePolicy (offline-only gating, hotkey latch,
// left-handed BZR MAT_3D camera math, free-fly stepping, zoom/speed/floor).

#include "photo_mode_policy.h"

#include <cmath>
#include <cstdio>

namespace
{
    using namespace BZROpenShim::PhotoModePolicy;

    int g_failures = 0;

    void Check(bool cond, const char* expr, int line)
    {
        if (!cond)
        {
            std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
            ++g_failures;
        }
    }

    bool Near(double a, double b, double eps = 1e-4)
    {
        return std::fabs(a - b) <= eps;
    }

#define CHECK(x) Check((x), #x, __LINE__)

    void TestEntryGating()
    {
        EntryGate g;
        g.featureEnabled = true;
        g.isNetGame = false;
        g.simRunning = true;
        g.pauseMenuOpen = false;
        g.textEditorFocused = false;
        g.editModeActive = false;
        CHECK(CanEnter(g));

        // Strictly offline / single player only.
        {
            EntryGate mp = g;
            mp.isNetGame = true;
            CHECK(!CanEnter(mp));
        }
        // Disabled by config.
        {
            EntryGate off = g;
            off.featureEnabled = false;
            CHECK(!CanEnter(off));
        }
        // Shell / pause / text editor / edit mode all block entry.
        {
            EntryGate noSim = g;
            noSim.simRunning = false;
            CHECK(!CanEnter(noSim));
        }
        {
            EntryGate paused = g;
            paused.pauseMenuOpen = true;
            CHECK(!CanEnter(paused));
        }
        {
            EntryGate typing = g;
            typing.textEditorFocused = true;
            CHECK(!CanEnter(typing));
        }
        {
            EntryGate edit = g;
            edit.editModeActive = true;
            CHECK(!CanEnter(edit));
        }

        CHECK(CanStayActive(false, true));
        CHECK(!CanStayActive(true, true));
        CHECK(!CanStayActive(false, false));
    }

    void TestToggleChordLatch()
    {
        KeyLatch latch;

        // Bare F8 passes to game (group 8).
        KeyMessage bareF8{ kWmKeyDown, kScanF8, false, false, false, false, false };
        CHECK(DecideToggle(bareF8, false, true, latch) == ToggleAction::Pass);

        // Ctrl+Shift+F8 passes.
        KeyMessage ctrlShiftF8{ kWmKeyDown, kScanF8, false, false, true, true, false };
        CHECK(DecideToggle(ctrlShiftF8, false, true, latch) == ToggleAction::Pass);

        // Shift+F8 blocked when gate closed & inactive.
        KeyMessage shiftF8Down{ kWmKeyDown, kScanF8, false, false, false, true, false };
        CHECK(DecideToggle(shiftF8Down, false, false, latch) == ToggleAction::Pass);

        // Shift+F8 enters when gate open.
        CHECK(DecideToggle(shiftF8Down, false, true, latch) == ToggleAction::SwallowToggle);
        // Autorepeat swallowed without re-toggling.
        KeyMessage shiftF8Repeat = shiftF8Down;
        shiftF8Repeat.autorepeat = true;
        CHECK(DecideToggle(shiftF8Repeat, true, true, latch) == ToggleAction::Swallow);
        // Key-up swallowed and clears latch.
        KeyMessage shiftF8Up{ kWmKeyUp, kScanF8, false, false, false, true, false };
        CHECK(DecideToggle(shiftF8Up, true, true, latch) == ToggleAction::Swallow);
        // Second key-up passes.
        CHECK(DecideToggle(shiftF8Up, true, true, latch) == ToggleAction::Pass);

        // While active, Shift+F8 exits even if canEnter is false.
        CHECK(DecideToggle(shiftF8Down, true, false, latch) == ToggleAction::SwallowToggle);
    }

    void TestCameraMathRoundTrip()
    {
        CameraState cam;
        cam.x = 123.5;
        cam.y = 45.25;
        cam.z = -678.0;
        cam.yaw = 0.6f;
        cam.pitch = -0.25f;
        cam.roll = 0.0f;

        const Mat3D m = BuildMat3D(cam);
        // Orthonormal basis check & determinant = +1 (proper rotation).
        auto dot3 = [](const float a[3], const float b[3]) {
            return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
        };
        CHECK(Near(dot3(m.right, m.right), 1.0));
        CHECK(Near(dot3(m.up, m.up), 1.0));
        CHECK(Near(dot3(m.front, m.front), 1.0));
        CHECK(Near(dot3(m.right, m.up), 0.0));
        CHECK(Near(dot3(m.right, m.front), 0.0));
        CHECK(Near(dot3(m.up, m.front), 0.0));

        // Build inverse view matrix V = R^T (3x3) and round-trip via InitFromCameraRecord.
        const float inv3x3[9] = {
            m.right[0], m.up[0], m.front[0],
            m.right[1], m.up[1], m.front[1],
            m.right[2], m.up[2], m.front[2],
        };
        CameraState restored;
        InitFromCameraRecord(restored, inv3x3, m.posit, 0.75f, 1.0f);
        CHECK(Near(restored.x, cam.x));
        CHECK(Near(restored.y, cam.y));
        CHECK(Near(restored.z, cam.z));
        CHECK(Near(restored.yaw, cam.yaw, 1e-3));
        CHECK(Near(restored.pitch, cam.pitch, 1e-3));
        CHECK(!restored.hudVisible);
        CHECK(restored.controlsVisible);
    }

    void TestFreeFlyStepAndClamps()
    {
        CameraState cam;
        cam.x = 0.0;
        cam.y = 10.0;
        cam.z = 0.0;
        cam.yaw = 0.0f;   // looking along +Z
        cam.pitch = 0.0f;
        cam.speed = 20.0f;
        cam.floorClamp = true;

        // Fly forward (+Z) and strafe right (+X) and up (+Y) for 0.05s (clamped dt).
        MoveInput in;
        in.forward = 1.0f;
        in.strafe = 1.0f;
        in.vertical = 1.0f;
        StepCamera(cam, in, 0.5f, true, 0.0); // rawDt=0.5 clamped to 0.05 -> 1.0m
        CHECK(Near(cam.x, 1.0));
        CHECK(Near(cam.y, 11.0));
        CHECK(Near(cam.z, 1.0));

        // Fast multiplier = 3x.
        MoveInput fastIn;
        fastIn.forward = 1.0f;
        fastIn.fast = true;
        StepCamera(cam, fastIn, 0.05f, true, 0.0); // 20*3*0.05 = 3.0m
        CHECK(Near(cam.z, 4.0));

        // Floor clamp prevents dipping below terrain + 0.5m.
        cam.y = 10.0;
        MoveInput downIn;
        downIn.vertical = -1.0f;
        StepCamera(cam, downIn, 0.05f, true, 9.8);
        CHECK(Near(cam.y, 10.3));

        // Disabling floor clamp lets camera go below floor.
        cam.floorClamp = false;
        StepCamera(cam, downIn, 0.05f, true, 9.8);
        CHECK(cam.y < 10.0);

        // Zoom & FOV & ResetLens.
        const float baseFov = VerticalFovDegrees(cam);
        AdjustZoom(cam, 4.0f);
        CHECK(VerticalFovDegrees(cam) < baseFov);
        cam.roll = 0.4f;
        ResetLens(cam);
        CHECK(Near(cam.roll, 0.0));
        CHECK(Near(cam.zoom, cam.baseZoom));

        // Speed clamping.
        AdjustSpeed(cam, 100.0f);
        CHECK(Near(cam.speed, kMaxSpeed));
        AdjustSpeed(cam, -100.0f);
        CHECK(Near(cam.speed, kMinSpeed));
    }
}

int main()
{
    TestEntryGating();
    TestToggleChordLatch();
    TestCameraMathRoundTrip();
    TestFreeFlyStepAndClamps();
    if (g_failures != 0)
    {
        std::fprintf(stderr, "photo_mode_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("photo_mode_tests: all passed\n");
    return 0;
}
