// ia_launch.h
// BZR Open Shim - start a map as Instant Action from native shell code.
//
// Replays the tail of the stock Instant Action launch (FUN_00789b00, guard row
// ModeStressIaLaunchSequence): queue the map name, select the
// "instant_action" campaign, set the shell run state, and ask the shell for
// the loading screen. Used by the mode stress driver and the Skirmish screen.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#pragma once

namespace BZROpenShim
{
    namespace IaLaunch
    {
        // Binds the engine rows once; false (and logs once) when any is
        // missing or the guarded stock bytes differ on this build.
        bool Available();

        // Game thread, from the shell (a menu screen is up). bzn: a map file
        // name of at most 15 characters, e.g. "multst01.bzn". Returns false
        // without side effects when unavailable or no shell wrapper is live;
        // `why` (optional) then names the reason.
        bool Launch(const char* bzn, const char** why = nullptr);

        // The pieces, for callers that run their own sequence (mode stress).
        bool WriteQueuedName(const char* bzn);
        bool SetCampaign(const char* campaign);
        bool CallLaunch(void* wrapper);
    }
}
