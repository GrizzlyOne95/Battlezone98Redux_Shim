// music_rate_match.h
// BZR Open Shim - convert the soundtrack to the output device's mix rate
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#pragma once

namespace BZROpenShim
{
    // [Fixes] MusicRateMatch = 1 (default OFF until live-tested): the music
    // stream is resampled in the shim to the default output device's mix rate,
    // so DirectSound never has to resample it. This is the software version of
    // the player workaround "set Windows output to 48 kHz" for the music
    // stutter (issues #1059, #1069). Client-local audio only.
    void InitializeMusicRateMatch();
}
