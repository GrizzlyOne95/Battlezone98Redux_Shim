#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

// Battlezone benchmark (stock DemoMission on demo01.bzn, or CR's crbench.bzn).
//
// Stock demo01 times itself and writes addon\bzbench.des, which the Mission
// Completed screen shows. crbench is a Lua port that cannot count rendered
// frames, so while crbench runs OpenShim counts them and keeps the same file
// current; the mission ends with SucceedMission(..., "bzbench.des").
namespace BZROpenShim::Benchmark
{
    // Per rendered frame (bzr_hooks render tick).
    void RenderTick();

    // Options > General > Run Benchmark. Launches crbench.bzn when a mod
    // ships it, otherwise the stock demo01.bzn. Fills status for the UI.
    bool StartFromShell(std::string& status);

    struct Stats
    {
        double seconds = 0.0;
        double averageFps = 0.0;
        double low1PercentFps = 0.0;  // average fps over the slowest 1% of frames
        std::size_t frames = 0;
    };

    // frameMs: each rendered frame's duration in milliseconds.
    inline Stats ComputeStats(const std::vector<float>& frameMs)
    {
        Stats s;
        s.frames = frameMs.size();
        double totalMs = 0.0;
        for (float ms : frameMs)
            totalMs += ms;
        if (s.frames == 0 || totalMs <= 0.0)
            return s;
        s.seconds = totalMs / 1000.0;
        s.averageFps = static_cast<double>(s.frames) / s.seconds;
        std::vector<float> sorted(frameMs);
        const std::size_t worst = std::max<std::size_t>(1, s.frames / 100);
        std::partial_sort(sorted.begin(), sorted.begin() + worst, sorted.end(),
                          [](float a, float b) { return a > b; });
        double worstMs = 0.0;
        for (std::size_t i = 0; i < worst; ++i)
            worstMs += sorted[i];
        s.low1PercentFps = worstMs > 0.0 ? 1000.0 * static_cast<double>(worst) / worstMs : 0.0;
        return s;
    }

    // Same first lines and "Total time" / "Average frame rate" labels as the
    // stock writer, so TryParseResult reads both.
    inline std::string FormatDes(const Stats& s, const char* mapLabel)
    {
        char buf[512];
        std::snprintf(buf, sizeof(buf),
                      "Battlezone Benchmark Test \n\n"
                      "Map : %s\n"
                      "Total time : %f \n"
                      "Average frame rate : %f \n"
                      "1%% low frame rate : %f \n"
                      "Frames : %zu \n\n"
                      "Timed by OpenShim. This benchmark was created by George Collins.\n",
                      mapLabel ? mapLabel : "", s.seconds, s.averageFps, s.low1PercentFps, s.frames);
        return buf;
    }

    // Reads "Average frame rate" / "Total time" from a bzbench.des text.
    inline bool TryParseResult(std::string_view text, double& fps, double& seconds)
    {
        const auto valueAfter = [&](std::string_view label, double& out) {
            const std::size_t at = text.find(label);
            if (at == std::string_view::npos)
                return false;
            const std::size_t colon = text.find(':', at + label.size());
            if (colon == std::string_view::npos)
                return false;
            const std::string rest(text.substr(colon + 1, 32));
            char* end = nullptr;
            out = std::strtod(rest.c_str(), &end);
            return end != rest.c_str();
        };
        return valueAfter("Average frame rate", fps) && valueAfter("Total time", seconds);
    }
}
