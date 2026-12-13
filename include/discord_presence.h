// discord_presence.h
// BZR Open Shim - Discord Rich Presence sampler ([Discord] in openshim.ini).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#pragma once

namespace BZROpenShim
{
    // Reads [Discord] config and, when enabled with a valid application id,
    // binds the engine rows the sampler reads and starts the IPC worker.
    // Inert (one log line) otherwise.
    void InitializeDiscordPresence();

    // Called from the SetRunning mission seam on every run-state change,
    // next to the other mission notifications. Cheap and safe when off.
    void DiscordPresenceNotifyMissionRunStateChanged(bool entered);

    // The render-frame tick (bzr_hooks.cpp): throttled sampling, snapshot
    // diffing and publishing. One branch when Discord presence is off.
    void DiscordPresenceRenderFrameTick();

    // Stops the IPC worker (best-effort activity clear, then join).
    void ShutdownDiscordPresence();
}
