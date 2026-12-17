#include "legacy_cliff_avoidance.h"

#include <cmath>
#include "test_check.h"

namespace
{
    using namespace BZROpenShim::LegacyCliff;

    bool Near(float a, float b) { return std::fabs(a - b) < 0.001f; }

    void TestDominantDirection()
    {
        CHECK(DominantDirection(1.0f, 5.0f) == 0);
        CHECK(DominantDirection(5.0f, 1.0f) == 1);
        CHECK(DominantDirection(1.0f, -5.0f) == 2);
        CHECK(DominantDirection(-5.0f, 1.0f) == 3);
        CHECK(DominantDirection(5.0f, 5.0f) == 0); // ties go to z
    }

    // Clockwise from +z, written out: every other test depends on this order.
    void TestNeighbourOrder()
    {
        const int want[8][2] = { { 0, 1 }, { 1, 1 }, { 1, 0 }, { 1, -1 }, { 0, -1 }, { -1, -1 }, { -1, 0 }, { -1, 1 } };
        for (int i = 0; i < 8; ++i)
        {
            int x = 9;
            int z = 9;
            NeighbourOffset(i, x, z);
            CHECK(x == want[i][0] && z == want[i][1]);
            // Facing +z, only cell i blocked: only bit i set.
            const uint32_t mask = BlockedMask(0, 50, 60, [&](int cx, int cz)
                                              { return cx == 50 + want[i][0] && cz == 60 + want[i][1]; });
            CHECK(mask == (1u << i));
        }
        // Facing +x, the cell ahead is bit 0 and the one to the right (-z) is bit 2.
        CHECK(BlockedMask(1, 50, 60, [](int cx, int cz) { return cx == 51 && cz == 60; }) == 0x01);
        CHECK(BlockedMask(1, 50, 60, [](int cx, int cz) { return cx == 50 && cz == 59; }) == 0x04);
        CHECK(BlockedMask(3, 50, 60, [](int cx, int cz) { return cx == 50 && cz == 61; }) == 0x04);
    }

    void TestDiagonalPush()
    {
        // Only the right rear corner (+x, -z): pushed to -x, +z with 1960 / d^2.
        const Push p = ComputePush(0x08, 0, 40.0f, 5.0f, 5.0f, 0, 0, 0.0f, 1.0f);
        const float each = 9.8f * 0.70710678f;
        CHECK(!p.replace);
        CHECK(Near(p.x, -each) && Near(p.z, each));
    }

    void TestSteepThreshold()
    {
        const int flat[4] = { 100, 100, 100, 100 };
        const int edge[4] = { 100, 171, 171, 100 };
        const int steep[4] = { 100, 172, 172, 100 };
        const int closing[4] = { 100, 60, 130, 180 }; // only the last edge is steep
        CHECK(!IsSteep(flat));
        CHECK(!IsSteep(edge));
        CHECK(IsSteep(steep));
        CHECK(IsSteep(closing));
    }

    void TestOpenGround()
    {
        const Push p = ComputePush(0, 0, 40.0f, 5.0f, 5.0f, 0, 0, 1.0f, 1.0f);
        CHECK(p.x == 0.0f && p.z == 0.0f && !p.replace);
    }

    // A canyon one cell wide, walls on both sides and nothing ahead: the unit is
    // centred and sent on. This is where the stock rule jams a large unit.
    void TestNarrowCanyonSendsOn()
    {
        const uint32_t walls = 0x0E | 0xE0;
        const Push p = ComputePush(walls, 0, 40.0f, 8.0f, 5.0f, 0, 0, 0.0f, 1.0f);
        CHECK(p.replace);
        CHECK(Near(p.x, -3.0f));
        CHECK(Near(p.z, 20.0f));
    }

    void TestSingleCellPush()
    {
        // Only the cell straight to the right (+x), 10 m away: 1960 / 10^2 away from it.
        const Push p = ComputePush(0x04, 0, 40.0f, 5.0f, 5.0f, 0, 0, 0.0f, 1.0f);
        CHECK(!p.replace);
        CHECK(Near(p.x, -19.6f));
        CHECK(Near(p.z, 0.0f));
        // The same wall seen while heading +x is straight ahead.
        const Push q = ComputePush(0x01, 1, 5.0f, 5.0f, 5.0f, 0, 0, 1.0f, 0.0f);
        CHECK(Near(q.x, 0.0f) && Near(q.z, 0.0f)); // beyond the range
    }

    void TestWallAheadSlidesAlongVelocity()
    {
        // Wall across the front (ahead and both front corners), heading to +x.
        Push p = ComputePush(0x83, 0, 40.0f, 7.0f, 5.0f, 0, 0, 1.0f, 1.0f);
        CHECK(p.replace);
        CHECK(Near(p.x, 20.0f - 2.0f)); // push right, plus back to the cell centre
        CHECK(Near(p.z, 0.0f));
        p = ComputePush(0x83, 0, 40.0f, 5.0f, 5.0f, 0, 0, -1.0f, 1.0f);
        CHECK(Near(p.x, -20.0f));
        // Close to the goal it is added instead of replacing the force.
        p = ComputePush(0x83, 0, 14.0f, 7.0f, 5.0f, 0, 0, 1.0f, 1.0f);
        CHECK(!p.replace);
        CHECK(Near(p.x, 20.0f));
    }

    // The same wall, turned to each of the four directions, must push the same
    // way relative to the unit.
    void TestRotation()
    {
        const float headX[4] = { 1.0f, 0.0f, -1.0f, 0.0f };
        const float headZ[4] = { 0.0f, -1.0f, 0.0f, 1.0f };
        for (int d = 0; d < 4; ++d)
        {
            int ox = 0;
            int oz = 0;
            NeighbourOffset(d * 2 + 2, ox, oz);
            const Push p = ComputePush(0x83, d, 40.0f, 5.0f, 5.0f, 0, 0, headX[d], headZ[d]);
            CHECK(Near(p.x, 20.0f * static_cast<float>(ox)));
            CHECK(Near(p.z, 20.0f * static_cast<float>(oz)));
        }
    }

    void TestSideWallPatterns()
    {
        // Right front corner and right side, rest clear: slide left, not centred.
        Push p = ComputePush(0x06, 0, 40.0f, 7.0f, 5.0f, 0, 0, 0.0f, 1.0f);
        CHECK(!p.replace);
        CHECK(Near(p.x, -20.0f) && Near(p.z, 0.0f));
        // Left front corner and left side: slide right.
        p = ComputePush(0xC0, 0, 40.0f, 7.0f, 5.0f, 0, 0, 0.0f, 1.0f);
        CHECK(!p.replace);
        CHECK(Near(p.x, 20.0f) && Near(p.z, 0.0f));
        // Both front corners, gap ahead: keep going, centred on the gap.
        p = ComputePush(0x82, 0, 40.0f, 7.0f, 5.0f, 0, 0, 0.0f, 1.0f);
        CHECK(p.replace);
        CHECK(Near(p.x, -2.0f) && Near(p.z, 20.0f));
    }
}

int main()
{
    TestDominantDirection();
    TestNeighbourOrder();
    TestDiagonalPush();
    TestSteepThreshold();
    TestOpenGround();
    TestNarrowCanyonSendsOn();
    TestSingleCellPush();
    TestWallAheadSlidesAlongVelocity();
    TestRotation();
    TestSideWallPatterns();
    return OpenShimTest::ExitCode();
}
