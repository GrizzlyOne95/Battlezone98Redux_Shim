#pragma once
// service_pod_wait.h
// BZR Open Shim - [Fixes] PodWaitFix (see src/patches/service_pod_wait.cpp).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

namespace BZROpenShim
{
    namespace ServicePodWait
    {
        // Frame tick (game thread): runs Run() inline only when the scene
        // mutation drain is not installed.
        void Tick();

        // Hooks::RunDeferredSceneMutations (frameStarted), outside the
        // render-queue walk: 4 Hz on game time, no-op unless active with
        // units waiting for a pod.
        void Run() noexcept;
    }
}
