#pragma once
// audio_output.h
// BZR Open Shim - [Audio] MasterVolume and [Audio] MonoAudio (#1479).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// One volume over everything the game plays, and a mono downmix for players
// who hear with one ear or use a single speaker. Both sit on the DirectSound
// interfaces the game already uses, so no game code is patched. Nothing is
// touched while both options are at their defaults (100 and off).

namespace BZROpenShim
{
    // Reads the two options and, when either is away from its default,
    // attaches to DirectSound. Safe to call before the game has made a sound.
    void InitializeAudioOutput();

    namespace AudioOutput
    {
        // Re-reads both options after a live Options change; main thread.
        // Attaches on the first change away from the defaults.
        void ReloadConfig();
    }

    // Makes every hook a plain pass-through. The interface tables keep
    // pointing at the hooks: the game may still be inside one.
    void ShutdownAudioOutput();
}
