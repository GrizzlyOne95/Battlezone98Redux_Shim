// music_refill_catchup.h
// BZR Open Shim - refill the music ring from the play cursor
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#pragma once

namespace BZROpenShim
{
    // The stock music decoder thread refills one 3/16 s chunk per DirectSound
    // notification and never looks at the play cursor, so late, merged, early,
    // duplicate or spurious notifications all leave the stream playing the
    // wrong audio. Unless [Fixes] MusicRefillCatchUp = 0 (or
    // OPENSHIM_DISABLE_MUSIC_REFILL_CATCHUP=1) each wake refills exactly the
    // chunks playback has finished (include/music_refill_policy.h), the
    // decoder also wakes on a 25 ms timer, and a wake with no stream no longer
    // ends the decoder thread. [Diagnostics] TraceMusicRefill = 1 logs every
    // wake. Client-local audio only, so it also runs in network games.
    void InitializeMusicRefillCatchUp();
}
