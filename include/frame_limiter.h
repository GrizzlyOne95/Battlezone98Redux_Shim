// frame_limiter.h
// BZR Open Shim - optional frame-rate limit
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#pragma once

namespace BZROpenShim
{
    // [Graphics] FrameLimit = N (20 to 1000) holds the frame loop to N frames
    // per second on DX9 and DX11; 0 (the default) leaves the loop alone. The
    // wait happens on the frame thread after Ogre::Root::renderOneFrame
    // returns, so the frame is already presented and the next frame's input
    // is read after the wait, not before it. Applied live from the Options
    // screen. Rendering and timing only, so there is no multiplayer gate.
    void InitializeFrameLimiter();
    void ShutdownFrameLimiter();
}
