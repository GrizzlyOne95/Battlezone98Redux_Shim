// discord_ipc.h
// BZR Open Shim - Discord Rich Presence transport: the local IPC pipe client.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Speaks to Discord Desktop over \\.\pipe\discord-ipc-0 … -9 (the same pipe
// the archived discord-rpc library used; no SDK DLL is shipped). One worker
// thread owns the connection: handshake, rate-gated SET_ACTIVITY sends and
// ping replies. Callers publish snapshots from the game thread and never
// touch the pipe. Every failure (Discord closed, pipe busy, malformed
// reply) drops the connection and retries quietly after a backoff; nothing
// here can block or crash the game.

#pragma once

#include "discord_presence_policy.h"

#include <string>

namespace BZROpenShim::DiscordIpc
{
    // Starts the worker for a validated application id. False when the id
    // is not a Discord snowflake or a worker is already running.
    bool Start(const std::string& applicationId);

    // Replaces the pending activity and wakes the worker. Cheap: one mutex,
    // one string copy; safe from any thread, inert before Start.
    void Publish(const DiscordPresencePolicy::Snapshot& snapshot,
                 const DiscordPresencePolicy::Config& config);

    // Signals the worker, sends a final clear-activity best-effort, and
    // joins the thread. Safe to call when never started.
    void Shutdown();

    bool IsRunning();
}
