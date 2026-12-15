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
        // Frame tick (game thread); 4 Hz, no-op unless active with units
        // waiting for a pod.
        void Tick();
    }
}
