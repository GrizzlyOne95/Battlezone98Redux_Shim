// perf_telemetry.h
// BZR Open Shim - frame-hitch and address-space telemetry (diagnostic only)
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>

namespace BZROpenShim
{
    // Snapshot of the 32-bit process virtual address space and commit counters.
    // Populated by QueryVaSpaceSummary using stack storage and Win32 syscalls
    // only (zero heap allocation), so it is safe to call from an allocation
    // failure handler (#1525).
    struct VaSpaceSummary
    {
        uint64_t userSpaceBytes = 0;
        uint64_t freeBytes = 0;
        uint64_t largestFreeBytes = 0;
        uint64_t reservedBytes = 0;
        uint64_t committedBytes = 0;
        uint64_t imageBytes = 0;
        uint64_t mappedBytes = 0;
        uint64_t privateBytes = 0;
        uint64_t privateUsageBytes = 0;
        uint64_t workingSetBytes = 0;
        uint32_t regions = 0;
        uint32_t freeRegions = 0;
        uint32_t free1MiB = 0;
        uint32_t free16MiB = 0;
        uint32_t free64MiB = 0;
    };

    void QueryVaSpaceSummary(VaSpaceSummary& out);

    // True when recording is asked for: OPENSHIM_PERF_TELEMETRY (which wins
    // when set, either way), else [Diagnostics] PerfTelemetry = 1, else the
    // native CPU sampler being on (a sampled capture is only attributable to
    // hitches when the frame boundaries are recorded next to it).
    bool IsPerfTelemetryRequested();

    // Redirects the executable's import of Ogre::Root::renderOneFrame to time
    // every frame, and starts the address-space reporter thread. Dormant
    // unless requested. [Display] FpsOverlay = 1 alone also redirects the
    // import, to draw the on-screen FPS line, and then writes no file. Writes logs\openshim_frames_<label>_<pid>.bin and
    // logs\openshim_va_<label>_<pid>.csv, and summary lines to openshim.log.
    void InitializePerfTelemetry();

    // True when this run draws the FPS line ([Display] FpsOverlay, read once at start).
    bool IsFpsOverlayActive() noexcept;

    // Called from the SetRunning mission seam on every run-state change.
    // Cheap and safe when telemetry is off.
    void PerfTelemetryMissionRunStateChanged(int previous, int current);

    // Stops the reporter thread and flushes the frame file.
    void ShutdownPerfTelemetry();
}
