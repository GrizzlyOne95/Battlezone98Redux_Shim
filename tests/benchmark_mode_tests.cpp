#include "benchmark_mode.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace
{
    int g_Failures = 0;

    void Check(bool cond, const char* msg)
    {
        if (!cond)
        {
            std::printf("FAIL: %s\n", msg);
            ++g_Failures;
        }
    }

    bool Near(double a, double b, double eps = 1e-3) { return std::fabs(a - b) <= eps; }
}

int main()
{
    using namespace BZROpenShim::Benchmark;

    // 99 frames at 10 ms and one at 100 ms: 1.09 s, 100 frames.
    std::vector<float> ms(99, 10.0f);
    ms.push_back(100.0f);
    const Stats s = ComputeStats(ms);
    Check(s.frames == 100, "frame count");
    Check(Near(s.seconds, 1.09), "total seconds");
    Check(Near(s.averageFps, 100.0 / 1.09), "average fps");
    Check(Near(s.low1PercentFps, 10.0), "1% low is the slowest frame");

    const Stats empty = ComputeStats({});
    Check(empty.frames == 0 && empty.averageFps == 0.0, "empty input");

    double fps = 0, secs = 0;
    Check(TryParseResult(FormatDes(s, "test"), fps, secs), "own format parses");
    Check(Near(fps, s.averageFps) && Near(secs, s.seconds), "round trip values");

    const char* stock =
        "Battlezone Benchmark Test \n\nResolution: 1600 x  900 @ 32-bit colour\nFull Screen: No\n"
        "Detail Level: High\nShadow Level : 4\nTotal time : 202.042007 \nAverage frame rate : 227.160675 \n\n"
        "This benchmark was created by George Collins.\n";
    Check(TryParseResult(stock, fps, secs) && Near(fps, 227.160675) && Near(secs, 202.042007),
          "stock Redux bzbench.des parses");
    Check(!TryParseResult("Battlezone Benchmark Test \n\nTotal time : XX\n", fps, secs),
          "unfilled template does not parse");

    if (g_Failures == 0)
        std::printf("benchmark_mode_tests: all passed\n");
    return g_Failures == 0 ? 0 : 1;
}
