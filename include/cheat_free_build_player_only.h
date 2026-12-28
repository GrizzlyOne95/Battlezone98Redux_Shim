// cheat_free_build_player_only.h
// BZR Open Shim - the bzfree cheat makes builds free for the player's team only
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#pragma once

namespace BZROpenShim
{
    // Redirects the cheat test inside BuildScrapCost and BuildPilotCost. Always
    // on (does nothing until the player types bzfree); fails closed.
    void InitializeCheatFreeBuildPlayerOnly();
}
