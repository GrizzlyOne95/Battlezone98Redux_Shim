// remote_building_health_policy.h
// BZR Open Shim - current health of another machine's building (pure logic)
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#pragma once

#include <cmath>

namespace BZROpenShim
{
    // A building update carries only the health ratio. Returns the current
    // health that goes with it, ratio * max, as the stock craft update computes
    // it. A negative ratio (destroyed) gives a negative health, as on the
    // owner. Keeps `current` when the ratio or the maximum is not usable.
    inline float RemoteBuildingCurrentHealth(float current, float ratio, float maxHealth)
    {
        if (!std::isfinite(ratio) || !std::isfinite(maxHealth) || !(maxHealth > 0.0f))
            return current;
        const float health = ratio * maxHealth;
        return std::isfinite(health) ? health : current;
    }
}
