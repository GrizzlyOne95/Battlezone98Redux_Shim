#pragma once
// Cliff avoidance as the 1.4 engine did it: the pure part of
// [SinglePlayer] LegacyCliffAvoidance (#1569). No engine access here.

#include <cmath>
#include <cstdint>

namespace BZROpenShim
{
    namespace LegacyCliff
    {
        constexpr float kCellSize = 10.0f;     // metres
        constexpr int kSteepEdge = 71;         // height units of 0.1 m across one cell edge
        constexpr float kWallPush = 20.0f;
        constexpr float kCellPush = 1960.0f;
        constexpr float kCentringRange = 15.0f;

        struct Push
        {
            float x = 0.0f;
            float z = 0.0f;
            bool replace = false; // true: the result is the whole force, not an addition
        };

        // 0 = +z, 1 = +x, 2 = -z, 3 = -x: the axis that points most towards the goal.
        inline int DominantDirection(float dx, float dz)
        {
            if (std::fabs(dx) <= std::fabs(dz))
                return dz > 0.0f ? 0 : 2;
            return dx > 0.0f ? 1 : 3;
        }

        // The eight cells around a unit, clockwise from +z.
        inline void NeighbourOffset(int octant, int& x, int& z)
        {
            static const int kX[8] = { 0, 1, 1, 1, 0, -1, -1, -1 };
            static const int kZ[8] = { 1, 1, 0, -1, -1, -1, 0, 1 };
            x = kX[octant & 7];
            z = kZ[octant & 7];
        }

        // Bit i = the neighbour i eighths of a turn clockwise from the dominant
        // direction is blocked. isBlocked(cellX, cellZ) answers for one cell.
        template <typename IsBlockedFn>
        uint32_t BlockedMask(int dominant, int cellX, int cellZ, IsBlockedFn isBlocked)
        {
            uint32_t mask = 0;
            for (int i = 0; i < 8; ++i)
            {
                int ox = 0;
                int oz = 0;
                NeighbourOffset(dominant * 2 + i, ox, oz);
                if (isBlocked(cellX + ox, cellZ + oz))
                    mask |= 1u << i;
            }
            return mask;
        }

        // Height differences along the four edges of a cell. Corners in ring order.
        inline bool IsSteep(const int (&corner)[4])
        {
            for (int i = 0; i < 4; ++i)
            {
                const int rise = corner[i] - corner[(i + 1) & 3];
                if (rise > kSteepEdge || rise < -kSteepEdge)
                    return true;
            }
            return false;
        }

        // side: which way to slide along a wall. 0 ahead, 1 right, 3 left of the
        // dominant direction, -1 = follow the unit's own velocity.
        struct WallPattern
        {
            uint32_t set;
            uint32_t clear;
            int side;
            bool centre;
        };

        inline int SideFromVelocity(int dominant, float velocityX, float velocityZ)
        {
            int side = (dominant == 0 || dominant == 2) ? (velocityX <= 0.0f ? 3 : 1) : (velocityZ <= 0.0f ? 1 : 3);
            if (dominant >= 2)
                side = (side + 2) & 3;
            return side;
        }

        // blocked: see BlockedMask. cellX/cellZ is the unit's own cell.
        inline Push ComputePush(uint32_t blocked, int dominant, float range, float unitX, float unitZ, int cellX,
                                int cellZ, float velocityX, float velocityZ)
        {
            static const WallPattern kPatterns[] = {
                { 0x83, 0x04, -1, true }, { 0x81, 0x46, -1, true }, { 0x03, 0xC4, -1, true },
                { 0x82, 0x01, 0, true },  { 0x06, 0xC1, 3, false }, { 0xC0, 0x07, 1, false },
                { 0x80, 0x03, 0, true },  { 0x02, 0x81, 0, true },
            };

            Push out;
            if (blocked == 0)
                return out;

            for (const WallPattern& p : kPatterns)
            {
                if ((blocked & p.set) != p.set || (blocked & p.clear) != 0)
                    continue;
                const int side = p.side < 0 ? SideFromVelocity(dominant, velocityX, velocityZ) : p.side;
                int ox = 0;
                int oz = 0;
                NeighbourOffset(((dominant + side) & 3) * 2, ox, oz);
                out.x = kWallPush * static_cast<float>(ox);
                out.z = kWallPush * static_cast<float>(oz);
                if (p.centre && range >= kCentringRange)
                {
                    out.replace = true;
                    out.x += (static_cast<float>(cellX) + 0.5f) * kCellSize - unitX;
                    out.z += (static_cast<float>(cellZ) + 0.5f) * kCellSize - unitZ;
                }
                return out;
            }

            for (int i = 0; i < 8; ++i)
            {
                if ((blocked & (1u << i)) == 0)
                    continue;
                int ox = 0;
                int oz = 0;
                NeighbourOffset(dominant * 2 + i, ox, oz);
                const float dx = unitX - (static_cast<float>(cellX + ox) + 0.5f) * kCellSize;
                const float dz = unitZ - (static_cast<float>(cellZ + oz) + 0.5f) * kCellSize;
                // Never zero: a neighbour's centre is at least half a cell away.
                const float distanceSq = dx * dx + dz * dz;
                if (distanceSq > range * range)
                    continue;
                const float scale = kCellPush / (distanceSq * std::sqrt(distanceSq));
                out.x += dx * scale;
                out.z += dz * scale;
            }
            return out;
        }
    }
}
