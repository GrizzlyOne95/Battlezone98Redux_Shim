// remote_building_health.h
// BZR Open Shim - keep current health right on other players' buildings
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#pragma once

namespace BZROpenShim
{
    // Hooks the two places where a building update stores its health ratio.
    // Always on; OPENSHIM_DISABLE_REMOTE_BUILDING_HEALTH=1 forces it off. Any
    // byte mismatch leaves the engine untouched. Safe to call repeatedly.
    void InitializeRemoteBuildingHealth();
}
