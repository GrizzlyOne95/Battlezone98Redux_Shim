#pragma once
// team_regen.h
// BZR Open Shim - [Gameplay] PilotRegen / ScrapRegen (single player only).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Ported from OpenShim-Extended (psycho37089/OpenShim-Extended). Both ship
// off. Pilots regenerate toward the team's pilot limit, one per
// PilotRegenSeconds per barracks; scrap regenerates toward the scrap cap, one
// per ScrapRegenSeconds per geyser that a recycler, factory or armory of the
// team stands on. Every team is served, so the AI's economy follows the same
// rule. See src/patches/team_regen.cpp.

namespace BZROpenShim
{
    namespace TeamRegen
    {
        // Frame tick (game thread); throttled to 4 Hz, no-op unless enabled
        // in single player.
        void Tick();
        // Re-read the [Gameplay] keys and reset the accumulators.
        void ReloadConfig();
    }
}
