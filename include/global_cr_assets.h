// global_cr_assets.h
// BZR Open Shim - opt-in: expose Campaign Reimagined's fixed visual, model,
// rig, collision, and audio assets (Option B) across all single-player content
// (and multiplayer only when MpGateLiftActive() is true), without leaking CR
// ODFs, missions, scripts, or text.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#pragma once

#include <string>

namespace BZROpenShim
{
    namespace Hooks
    {
        void InitializeGlobalCrAssetsConfig();
        void ReloadGlobalCrAssetsConfig();
        bool IsGlobalCrAssetsEnabled();
        // CR found, skirmish scripts on and the VFS hook installed: CR's
        // CRSkirmish.lua (aiCore) will run on an offline multst load.
        bool AreSkirmishScriptsServed();
        // The served CRSkirmish.lua knows AiMode = strategy (an older CR would
        // run it as units, which leaves the building to the plan).
        bool IsSkirmishStrategyServed();
        // Skirmish on and the VFS hook installed (with or without CR): the
        // per-faction build plans skirm_<av|sv|cv|bv>.aip, embedded in this
        // DLL, are served on single-player loads.
        bool AreSkirmishAipsServed();
        // The folder those plans are served from (empty when not served). It
        // also holds the skirmish debriefs skirmw.des / skirml.des, which
        // exist from the first rebuild so the index has them; Skirmish
        // rewrites them with the game's numbers right before the mission ends.
        std::string SkirmishServedDirNarrow();
    }
}
