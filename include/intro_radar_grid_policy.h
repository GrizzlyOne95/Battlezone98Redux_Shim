// intro_radar_grid_policy.h
// BZR Open Shim - the terrain mesh on the 1998 intro dash's radar dish
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// The stock radar draws the terrain only out to the radar's range: a tilted
// circle, which leaves the far part of the dish empty. This draws the same
// mesh (same lines, same projection, so contacts still sit on it) as far as
// the dish goes and cuts it at the dish's edge.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace BZROpenShim::IntroRadarGrid
{
    // How far past the range the mesh is looked up. The dish's far edge is at
    // about 1.6 ranges on flat ground; hills can bring more of it into view.
    constexpr float kReach = 1.9f;
    constexpr float kDishFill = 0.985f;    // stop just inside the rim
    constexpr float kProjection = 5.0f;    // the stock projection's eye distance, in ranges
    constexpr int kMaxLines = 256;         // the stock step keeps 2 * range under 128 lines

    struct Radar
    {
        float range = 0;                   // metres
        float eye[3] = {};                 // the craft
        float axes[9] = {};                // rows: right, up, away
        float cellSize = 0, cellsPerMetre = 0;
        float centreX = 0, centreY = 0, radius = 0;    // the stock projection, in pixels
        float halfWidth = 0, halfHeight = 0;           // the dish's opening
    };

    struct Point { float x = 0, y = 0; bool ok = false; };
    struct Pixel { int x, y; };

    inline bool Usable(const Radar& r) noexcept
    {
        for (const float v : r.axes) if (!std::isfinite(v)) return false;
        for (const float v : r.eye) if (!(std::fabs(v) < 1.0e6f)) return false;
        return r.range > 1 && r.range < 20000 && r.cellSize > .1f && r.cellSize < 1000 &&
            r.cellsPerMetre > .001f && r.cellsPerMetre < 10 && r.radius > 0 && r.halfWidth > 0 && r.halfHeight > 0;
    }

    // Every how many cells a line runs: the stock rule, so the lines stay where they were.
    inline int LineStep(const Radar& r) noexcept
    {
        const int half = static_cast<int>(r.range * r.cellsPerMetre);
        int step = 2;
        while (step * 128 < half * 2 + step) step <<= 1;
        return step;
    }

    // The cell of the stock grid's first line. axis: 0 = x, 2 = z.
    inline int StockStart(const Radar& r, int axis) noexcept
    {
        return (static_cast<int>(r.eye[axis] * r.cellsPerMetre) - static_cast<int>(r.range * r.cellsPerMetre)) & ~(LineStep(r) - 1);
    }

    inline Point OnScreen(const Radar& r, float dx, float dy, float dz) noexcept
    {
        const float x = dx * r.axes[0] + dy * r.axes[1] + dz * r.axes[2];
        const float y = dx * r.axes[3] + dy * r.axes[4] + dz * r.axes[5];
        const float away = dx * r.axes[6] + dy * r.axes[7] + dz * r.axes[8];
        const float depth = r.range * kProjection + away;
        if (!(depth > r.range)) return {};
        const float scale = r.radius * kProjection / depth;
        return { r.centreX + x * scale, r.centreY - y * scale, true };
    }

    // Cuts a line to the dish. False when none of it is inside.
    inline bool ClipToDish(const Radar& r, Point& a, Point& b) noexcept
    {
        const float ax = (a.x - r.centreX) / r.halfWidth, ay = (a.y - r.centreY) / r.halfHeight;
        const float dx = (b.x - a.x) / r.halfWidth, dy = (b.y - a.y) / r.halfHeight;
        const float A = dx * dx + dy * dy, B = ax * dx + ay * dy, C = ax * ax + ay * ay - 1;
        const float bx = ax + dx, by = ay + dy;
        if (C <= 0 && bx * bx + by * by <= 1) return true;                                        // all inside
        if ((ax > 1 && bx > 1) || (ax < -1 && bx < -1) || (ay > 1 && by > 1) || (ay < -1 && by < -1)) return false;    // all to one side
        if (A < 1.0e-12f) return C <= 0;
        const float disc = B * B - A * C;
        if (!(disc > 0)) return false;
        const float root = std::sqrt(disc), t0 = (std::max)((-B - root) / A, 0.0f), t1 = (std::min)((-B + root) / A, 1.0f);
        if (!(t0 < t1)) return false;
        const Point p = a;
        const float px = b.x - a.x, py = b.y - a.y;
        if (t0 > 0) a = { p.x + px * t0, p.y + py * t0, true };
        if (t1 < 1) b = { p.x + px * t1, p.y + py * t1, true };
        return true;
    }

    // Room for the whole mesh and one strip. Too big for the stack: the caller keeps one.
    struct Work
    {
        int columns = 0, rows = 0;
        Point points[kMaxLines * kMaxLines];
        Pixel strip[kMaxLines + 1];
    };

    // height(cellX, cellZ) -> metres.
    template <class Height>
    bool Project(const Radar& r, Work& work, Height&& height)
    {
        if (!Usable(r)) return false;
        const int step = LineStep(r), reach = static_cast<int>(r.range * r.cellsPerMetre * kReach);
        const int eyeX = static_cast<int>(r.eye[0] * r.cellsPerMetre), eyeZ = static_cast<int>(r.eye[2] * r.cellsPerMetre);
        const int x0 = (eyeX - reach) & ~(step - 1), z0 = (eyeZ - reach) & ~(step - 1);
        const int columns = (((eyeX + reach) & ~(step - 1)) - x0) / step + 1, rows = (((eyeZ + reach) & ~(step - 1)) - z0) / step + 1;
        if (columns < 2 || rows < 2 || columns > kMaxLines || rows > kMaxLines) return false;

        for (int j = 0; j < rows; ++j)
            for (int i = 0; i < columns; ++i)
            {
                const int cx = x0 + i * step, cz = z0 + j * step;
                work.points[j * columns + i] = OnScreen(r, cx * r.cellSize - r.eye[0], height(cx, cz) - r.eye[1], cz * r.cellSize - r.eye[2]);
            }
        work.columns = columns; work.rows = rows;
        return true;
    }

    // draw(const Pixel*, int count) gets each run of joined lines.
    template <class Draw>
    void DrawLines(const Radar& r, Work& work, Draw&& draw)
    {
        const int columns = work.columns, rows = work.rows;
        int count = 0;
        const auto flush = [&] { if (count > 1) draw(static_cast<const Pixel*>(work.strip), count); count = 0; };
        const auto pixel = [](const Point& p) { return Pixel{ static_cast<int>(std::lround(p.x)), static_cast<int>(std::lround(p.y)) }; };
        const auto line = [&](int first, int stride, int length)
        {
            for (int k = 0; k + 1 < length; ++k)
            {
                Point a = work.points[first + k * stride], b = work.points[first + (k + 1) * stride];
                const float endX = b.x, endY = b.y;
                if (!a.ok || !b.ok || !ClipToDish(r, a, b)) { flush(); continue; }
                if (count == 0) work.strip[count++] = pixel(a);
                work.strip[count++] = pixel(b);
                if (b.x != endX || b.y != endY) flush();    // it left the dish
            }
            flush();
        };
        for (int j = 0; j < rows; ++j) line(j * columns, 1, columns);
        for (int i = 0; i < columns; ++i) line(i, columns, rows);
    }
}
