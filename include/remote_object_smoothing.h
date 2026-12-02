// remote_object_smoothing.h
// BZR Open Shim - frame-rate-independent smoothing of remote objects (opt-in)
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>

namespace BZROpenShim
{
    // With [Network] RemoteSmoothingMs > 0, detours GameObject::Simulate
    // (GOG 0x004DEEC0) so a remote object's displayed transform approaches its
    // dead-reckoned state with a time constant instead of stock's fixed
    // per-frame factors. Client-local and display-only: physics, authority and
    // the wire format are unchanged. 0 (the default) installs nothing.
    void InitializeRemoteObjectSmoothing();

    // OpenShimHoldRemotePose: holds a remote object (by handle) of a network
    // game at `pos` (world x, y, z) and `rot` (the engine's row-major 3x3
    // MAT_3D rotation) through this frame and the next. Writes the pose now
    // and again after each Simulate while the hold lives. False when the
    // detour is not installed, this is not a network game, the handle does not
    // resolve, the object is not remote or is deleted, the rotation is not orthonormal, or the table is
    // full. Main thread only; there is no release call.
    bool HoldRemotePose(uint32_t handle, const double (&pos)[3], const float (&rot)[9]);

    // Mission-scoped: the reset seams drop every hold.
    void ResetRemotePoseHolds();
}
