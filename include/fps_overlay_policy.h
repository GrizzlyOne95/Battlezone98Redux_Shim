// fps_overlay_policy.h
// BZR Open Shim - FPS overlay and frame-hitch statistics: engine-independent math.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Everything the FPS overlay and the per-mission hitch summary decide lives
// here so the host tests exercise the code the shim runs: the rolling frame
// window, the percentile, the hitch rule, the hitch size buckets and the
// overlay text. No Windows dependency; Push() does not allocate or lock.
//
// Hitch rule (overlay): a frame is a hitch when it takes more than
// kHitchRatio (2x) the window's median frame time AND more than kHitchMinMs
// (33 ms, below 30 fps). The median keeps a slow scene from counting as one
// long run of hitches; the floor keeps a 3 ms -> 7 ms wobble at 300 fps out.
// Fewer than kMinFramesForHitches frames in the window never count.
// "1% low" is the fps of the 99th-percentile frame time (nearest rank) over
// the window.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace BZROpenShim::FpsOverlay
{
    constexpr double kWindowMs = 10000.0;
    // 10 s at 400 fps. Above that the oldest frames fall off the ring early,
    // so the window is shorter than kWindowMs, never wrong.
    constexpr size_t kRingCapacity = 4096;
    constexpr double kHitchRatio = 2.0;
    constexpr double kHitchMinMs = 33.0;
    constexpr size_t kMinFramesForHitches = 30;
    // Ignore a stall longer than this when rolling (alt-tab, debugger): it is
    // not gameplay and would hold the window's worst/1%-low for ten seconds.
    constexpr double kMaxFrameMs = 5000.0;

    inline bool IsHitch(double frameMs, double medianMs)
    {
        return frameMs > medianMs * kHitchRatio && frameMs > kHitchMinMs;
    }

    // Hitch size buckets for the mission summary: <50, <100, <250, >=250 ms.
    constexpr size_t kHitchBuckets = 4;
    inline size_t HitchBucket(double frameMs)
    {
        if (frameMs < 50.0) return 0;
        if (frameMs < 100.0) return 1;
        if (frameMs < 250.0) return 2;
        return 3;
    }

    inline double FpsFromMs(double ms)
    {
        return ms > 0.0 ? 1000.0 / ms : 0.0;
    }

    // Nearest-rank percentile (fraction in 0..1). Reorders `values`.
    inline double Percentile(float* values, size_t count, double fraction)
    {
        if (count == 0) return 0.0;
        const double scaled = std::ceil(fraction * static_cast<double>(count));
        size_t rank = scaled < 1.0 ? 1 : static_cast<size_t>(scaled);
        if (rank > count) rank = count;
        float* nth = values + (rank - 1);
        std::nth_element(values, nth, values + count);
        return static_cast<double>(*nth);
    }

    struct Stats
    {
        size_t frames = 0;
        double windowMs = 0.0;
        double recentFps = 0.0;  // frames since the previous Compute
        double avgFps = 0.0;
        double lowFps = 0.0;     // 1% low
        double worstMs = 0.0;
        double medianMs = 0.0;
        size_t hitches = 0;
        double hitchesPerMin = 0.0;
    };

    class RollingFrames
    {
    public:
        // Frame thread, per frame. Fixed storage, no allocation, no lock.
        void Push(double frameMs)
        {
            if (!(frameMs > 0.0) || frameMs > kMaxFrameMs) return;
            if (m_count == kRingCapacity) Pop();
            const float stored = static_cast<float>(frameMs);
            m_ring[(m_head + m_count) % kRingCapacity] = stored;
            ++m_count;
            m_sumMs += stored;
            m_recentMs += stored;
            ++m_recentFrames;
            while (m_sumMs > kWindowMs && m_count > 1) Pop();
        }

        // Every ~0.5 s: sorts a copy, so it is not for the per-frame path.
        // Also restarts the "recent fps" interval.
        Stats Compute()
        {
            Stats stats;
            stats.frames = m_count;
            stats.windowMs = m_sumMs;
            stats.recentFps = m_recentMs > 0.0 ? 1000.0 * static_cast<double>(m_recentFrames) / m_recentMs : 0.0;
            m_recentMs = 0.0;
            m_recentFrames = 0;
            if (m_count == 0) return stats;
            for (size_t i = 0; i < m_count; ++i)
            {
                const float value = m_ring[(m_head + i) % kRingCapacity];
                m_scratch[i] = value;
                stats.worstMs = (std::max)(stats.worstMs, static_cast<double>(value));
            }
            stats.avgFps = FpsFromMs(m_sumMs / static_cast<double>(m_count));
            stats.lowFps = FpsFromMs(Percentile(m_scratch, m_count, 0.99));
            stats.medianMs = Percentile(m_scratch, m_count, 0.50);
            if (m_count >= kMinFramesForHitches)
            {
                for (size_t i = 0; i < m_count; ++i)
                    if (IsHitch(m_ring[(m_head + i) % kRingCapacity], stats.medianMs)) ++stats.hitches;
                if (m_sumMs >= 1000.0)
                    stats.hitchesPerMin = static_cast<double>(stats.hitches) * 60000.0 / m_sumMs;
            }
            return stats;
        }

        void Reset()
        {
            m_head = m_count = 0;
            m_sumMs = m_recentMs = 0.0;
            m_recentFrames = 0;
        }

    private:
        void Pop()
        {
            m_sumMs -= m_ring[m_head];
            if (m_sumMs < 0.0) m_sumMs = 0.0;
            m_head = (m_head + 1) % kRingCapacity;
            --m_count;
        }

        float m_ring[kRingCapacity] = {};
        float m_scratch[kRingCapacity] = {};
        size_t m_head = 0;
        size_t m_count = 0;
        double m_sumMs = 0.0;
        double m_recentMs = 0.0;
        size_t m_recentFrames = 0;
    };

    // "FPS 56  avg 54  1% low 31  worst 44 ms  hitches 12/min"
    inline int FormatLine(char* out, size_t capacity, const Stats& stats)
    {
        if (!out || capacity == 0) return 0;
        if (stats.frames == 0)
            return std::snprintf(out, capacity, "FPS --");
        return std::snprintf(out, capacity, "FPS %d  avg %d  1%% low %d  worst %d ms  hitches %d/min",
                             static_cast<int>(std::lround(stats.recentFps)),
                             static_cast<int>(std::lround(stats.avgFps)),
                             static_cast<int>(std::lround(stats.lowFps)),
                             static_cast<int>(std::lround(stats.worstMs)),
                             static_cast<int>(std::lround(stats.hitchesPerMin)));
    }

    // First free row under the overlay panel, for HUD text that shares the top line.
    inline int PanelBottom(float textH)
    {
        return (std::max)(2, static_cast<int>(std::lround(textH * 0.35f))) + static_cast<int>(std::ceil(textH)) +
               2 * static_cast<int>(std::lround(textH * 0.15f));
    }

    // Top-left panel, a small margin in from the corner. False when the text
    // does not fit the viewport.
    struct PanelRect { int x1, y1, x2, y2, textLeft, textTop; };
    inline bool ComputePanel(int viewW, int viewH, float textW, float textH, PanelRect& out)
    {
        if (viewW <= 0 || viewH <= 0 || !(textW > 0.0f) || !(textH > 0.0f) ||
            !std::isfinite(textW) || !std::isfinite(textH) || textH > viewH || textW > viewW)
            return false;
        const int padX = static_cast<int>(std::lround(textH * 0.45f));
        const int padY = static_cast<int>(std::lround(textH * 0.15f));
        const int margin = (std::max)(2, static_cast<int>(std::lround(textH * 0.35f)));
        // Top-right: the stock command panel owns the top-left corner.
        const int panelW = static_cast<int>(std::ceil(textW)) + 2 * padX;
        out.x2 = viewW - 1 - margin;
        out.x1 = out.x2 - panelW + 1;
        out.y1 = margin;
        out.y2 = PanelBottom(textH) - 1;
        out.textLeft = out.x1 + padX;
        out.textTop = out.y1 + padY;
        return out.x1 >= 0 && out.y2 < viewH;
    }
}
