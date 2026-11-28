// Pins the FPS overlay's rolling window, hitch rule, percentile, buckets and
// text (include/fps_overlay_policy.h).

#include "fps_overlay_policy.h"

#include "test_check.h"

#include <cmath>
#include <cstring>

using OpenShimTest::Check;
using namespace BZROpenShim::FpsOverlay;

namespace
{
    void Steady()
    {
        RollingFrames frames;
        for (int i = 0; i < 700; ++i) frames.Push(16.0);
        const Stats stats = frames.Compute();
        Check(stats.frames > 0, "frames recorded");
        Check(std::fabs(stats.windowMs - kWindowMs) <= 16.0, "window holds about ten seconds");
        Check(std::fabs(stats.avgFps - 62.5) < 0.01, "avg fps of steady 16 ms");
        Check(std::fabs(stats.lowFps - 62.5) < 0.01, "1% low of steady frames equals avg");
        Check(std::fabs(stats.worstMs - 16.0) < 0.01, "worst frame");
        Check(stats.hitches == 0, "steady frames have no hitches");
        Check(std::fabs(stats.recentFps - 62.5) < 0.01, "recent fps");
    }

    void HitchRule()
    {
        Check(!IsHitch(32.0, 10.0), "32 ms is under the 33 ms floor");
        Check(IsHitch(34.0, 10.0), "34 ms over 2x a 10 ms median");
        Check(!IsHitch(34.0, 20.0), "34 ms is under 2x a 20 ms median");
        Check(!IsHitch(66.0, 33.0), "exactly 2x is not a hitch");
        Check(IsHitch(67.0, 33.0), "over 2x and the floor");

        RollingFrames frames;
        for (int i = 0; i < 300; ++i) frames.Push(i % 100 == 99 ? 80.0 : 10.0);
        const Stats stats = frames.Compute();
        Check(stats.hitches == 3, "three 80 ms hitches counted");
        Check(std::fabs(stats.worstMs - 80.0) < 0.01, "worst is the hitch");
        Check(stats.lowFps >= 12.4 && stats.lowFps <= 100.1, "1% low is within observed bounds");
        Check(stats.hitchesPerMin > 0.0, "hitch rate reported");

        RollingFrames few;
        for (int i = 0; i < 10; ++i) few.Push(i == 5 ? 200.0 : 10.0);
        Check(few.Compute().hitches == 0, "too few frames never count hitches");
    }

    void Percentiles()
    {
        float values[100];
        for (int i = 0; i < 100; ++i) values[i] = static_cast<float>(i + 1);
        Check(Percentile(values, 100, 0.99) == 99.0, "nearest rank p99 of 1..100");
        Check(Percentile(values, 100, 0.50) == 50.0, "median of 1..100");
        Check(Percentile(values, 100, 1.0) == 100.0, "p100 is the max");
        Check(Percentile(values, 0, 0.99) == 0.0, "empty percentile");
        float one[1] = { 7.0f };
        Check(Percentile(one, 1, 0.99) == 7.0, "single sample");
    }

    void Window()
    {
        RollingFrames frames;
        for (int i = 0; i < 20; ++i) frames.Push(1000.0); // 20 s of 1 fps
        Stats stats = frames.Compute();
        Check(stats.frames == 10 || stats.frames == 11, "old frames roll off by time");
        for (int i = 0; i < 20000; ++i) frames.Push(1.0); // faster than the ring
        stats = frames.Compute();
        Check(stats.frames <= kRingCapacity, "ring never exceeds capacity");
        Check(std::fabs(stats.avgFps - 1000.0) < 0.5, "fast frames replace slow ones");

        RollingFrames bad;
        bad.Push(-1.0);
        bad.Push(0.0);
        bad.Push(1e9);
        Check(bad.Compute().frames == 0, "non-positive and absurd frames are ignored");
        bad.Push(10.0);
        bad.Reset();
        Check(bad.Compute().frames == 0, "reset empties the window");
    }

    void Buckets()
    {
        Check(HitchBucket(49.9) == 0, "<50");
        Check(HitchBucket(50.0) == 1, "50 is the second bucket");
        Check(HitchBucket(99.9) == 1, "<100");
        Check(HitchBucket(100.0) == 2, "<250");
        Check(HitchBucket(249.0) == 2, "<250 upper");
        Check(HitchBucket(250.0) == 3, ">=250");
        Check(FpsFromMs(0.0) == 0.0, "zero ms is zero fps");
        Check(std::fabs(FpsFromMs(25.0) - 40.0) < 1e-9, "25 ms is 40 fps");
    }

    void Text()
    {
        Stats stats;
        stats.frames = 100;
        stats.recentFps = 56.2;
        stats.avgFps = 54.4;
        stats.lowFps = 31.0;
        stats.worstMs = 44.0;
        stats.hitchesPerMin = 12.0;
        char text[96];
        FormatLine(text, sizeof(text), stats);
        Check(std::strcmp(text, "FPS 56  avg 54  1% low 31  worst 44 ms  hitches 12/min") == 0, "overlay line format");
        FormatLine(text, sizeof(text), Stats());
        Check(std::strcmp(text, "FPS --") == 0, "empty window text");

        PanelRect rect;
        Check(ComputePanel(1920, 1080, 400.0f, 16.0f, rect), "panel fits");
        Check(rect.x1 > 0 && rect.y1 > 0 && rect.x2 > rect.x1 && rect.y2 > rect.y1, "panel is a valid rect");
        Check(rect.x2 < 1920 && rect.x2 > 1920 - 40 && rect.x1 > 1920 / 2, "panel is in the top-right corner");
        Check(rect.textLeft > rect.x1 && rect.textTop >= rect.y1, "text sits inside the panel");
        Check(!ComputePanel(300, 200, 400.0f, 16.0f, rect), "too wide for the view");
        Check(!ComputePanel(0, 0, 40.0f, 16.0f, rect), "no viewport");
    }
}

int main()
{
    Steady();
    HitchRule();
    Percentiles();
    Window();
    Buckets();
    Text();
    return OpenShimTest::ExitCode();
}
