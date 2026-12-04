// music_restore_buffer_guard.h
// BZR Open Shim - bound DirectSound RestoreBuffer retries (#1068).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#pragma once

namespace BZROpenShim
{
    // Replaces stock CSound::RestoreBuffer (0x004394A0) with a bounded retry
    // loop so a permanently lost DirectSound buffer (e.g. unplugged USB audio
    // device) cannot spin forever while holding the music stream lock.
    // Default ON; OPENSHIM_DISABLE_MUSIC_RESTORE_GUARD=1 leaves stock intact.
    void InitializeMusicRestoreBufferGuard();
} // namespace BZROpenShim
