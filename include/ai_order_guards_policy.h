// ai_order_guards_policy.h
// BZR Open Shim - the pure rules behind src/patches/ai_order_guards.cpp.
#pragma once

#include <cstdint>

namespace BZROpenShim::AiOrderGuards
{
    // AiCommand 10 to 14: the Armory's launch orders (repair and ammo pods,
    // weapons, the Daywrecker). All five end in the launch state.
    inline constexpr bool IsArmoryLaunchOrder(uint32_t command)
    {
        return command >= 10 && command <= 14;
    }

    // The launch state aims at the second point of the order's path, without
    // looking whether there is one.
    inline constexpr bool HasLaunchPoint(bool hasPath, int32_t pointCount)
    {
        return hasPath && pointCount >= 2;
    }
}
