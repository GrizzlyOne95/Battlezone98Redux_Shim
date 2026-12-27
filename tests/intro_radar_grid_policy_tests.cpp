#include "../include/intro_radar_grid_policy.h"

#include <cstdio>
#include <memory>
#include <vector>
#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::IntroRadarGrid;

namespace
{
    // A radar tilted like the stock one: up on the dish is mostly "away".
    Radar Tilted(float yaw = 0)
    {
        const float tilt = 0.6f, c = std::cos(yaw), s = std::sin(yaw), st = std::sin(tilt), ct = std::cos(tilt);
        Radar r;
        r.range = 400; r.eye[0] = 1003; r.eye[1] = 20; r.eye[2] = -2007;
        const float axes[9] = { c, 0, -s, s * st, ct, c * st, s * ct, -st, c * ct };
        for (int i = 0; i < 9; ++i) r.axes[i] = axes[i];
        r.cellSize = 5; r.cellsPerMetre = .2f;
        r.centreX = 378; r.centreY = 750; r.radius = 191;
        r.halfWidth = 188; r.halfHeight = 117;
        return r;
    }

    float Out(const Radar& r, float x, float y)
    {
        const float u = (x - r.centreX) / r.halfWidth, v = (y - r.centreY) / r.halfHeight;
        return std::sqrt(u * u + v * v);
    }

    void TestClip()
    {
        const Radar r = Tilted();
        Point a{ r.centreX - 500, r.centreY, true }, b{ r.centreX + 500, r.centreY, true };
        Check(ClipToDish(r, a, b) && std::fabs(a.x - 190) < .01f && std::fabs(b.x - 566) < .01f, "a line across the dish is cut at both rims");
        a = { r.centreX, r.centreY, true }; b = { r.centreX, r.centreY + 10, true };
        Check(ClipToDish(r, a, b) && b.y == r.centreY + 10, "a line inside stays whole");
        a = { r.centreX - 500, r.centreY + 118, true }; b = { r.centreX + 500, r.centreY + 118, true };
        Check(!ClipToDish(r, a, b), "a line past the rim is dropped");
        a = b = { r.centreX + 300, r.centreY, true };
        Check(!ClipToDish(r, a, b), "a point outside is dropped");
    }

    void TestMesh()
    {
        const auto work = std::make_unique<Work>();
        for (const float yaw : { 0.f, .8f, 2.f, 3.9f, 5.5f })
        {
            const Radar r = Tilted(yaw);
            std::vector<Pixel> dots;
            size_t longest = 0;
            Check(Project(r, *work, [](int, int) { return 20.f; }), "mesh projected");
            DrawLines(r, *work, [&](const Pixel* p, int n) {
                longest = (std::max)(longest, static_cast<size_t>(n));
                for (int i = 0; i < n; ++i) dots.push_back(p[i]);
            });
            bool inside = true;
            for (const Pixel& p : dots) inside = inside && Out(r, float(p.x), float(p.y)) < 1.012f;
            Check(inside, "nothing outside the dish");
            Check(longest <= static_cast<size_t>(kMaxLines), "strips fit the buffer");
            bool full = true;
            for (int k = 0; k < 24; ++k)
            {
                const float t = k * 6.2831853f / 24, x = r.centreX + .97f * r.halfWidth * std::cos(t), y = r.centreY + .97f * r.halfHeight * std::sin(t);
                float best = 1e9f;
                for (const Pixel& p : dots) best = (std::min)(best, std::hypot(p.x - x, p.y - y));
                full = full && best < 9;
            }
            Check(full, "the mesh reaches the rim all the way round");
        }
    }

    void TestHills()
    {
        const auto work = std::make_unique<Work>();
        Radar r = Tilted();
        r.eye[0] = -3; r.eye[2] = 4;    // cells on both sides of zero
        const auto hills = [](int x, int z) { return 20.f + ((x + z) % 16 == 0 ? 300.f : 0.f) + (x < 0 ? 40.f : 0.f); };
        Check(Project(r, *work, hills), "hills projected");
        bool inside = true;
        int strips = 0;
        DrawLines(r, *work, [&](const Pixel* p, int n) {
            ++strips;
            inside = inside && n >= 2 && n <= kMaxLines;
            for (int i = 0; i < n; ++i) inside = inside && Out(r, float(p[i].x), float(p[i].y)) < 1.012f;
        });
        Check(strips > 50 && inside, "hills are cut at the rim too");
        const Point low = OnScreen(r, 0, 0, 100), high = OnScreen(r, 0, 50, 100);
        Check(low.ok && high.ok && high.y < low.y && low.y < r.centreY && high.x == low.x, "higher ground is higher on the dish, ground ahead is above the centre");
    }

    void TestLimits()
    {
        const auto work = std::make_unique<Work>();
        for (float range = 20; range < 6000; range *= 1.13f)
        {
            Radar r = Tilted(); r.range = range;
            Check(Project(r, *work, [](int, int) { return 0.f; }), "every radar range fits");
        }
        Radar r = Tilted(); r.range = 0;
        Check(!Project(r, *work, [](int, int) { return 0.f; }), "no range, no mesh");
        r = Tilted(); r.axes[4] = std::nanf("");
        Check(!Usable(r), "a broken view is refused");
        r = Tilted();
        Check(LineStep(r) == 2 && StockStart(r, 0) == 120 && StockStart(r, 2) == -482, "lines start where the stock grid's do");
    }
}

int main()
{
    TestClip();
    TestMesh();
    TestHills();
    TestLimits();
    if (OpenShimTest::FailureCount() != 0) return 1;
    std::printf("intro_radar_grid_policy_tests: all checks passed\n");
    return 0;
}
