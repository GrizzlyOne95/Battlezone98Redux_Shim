#pragma once
// Installer for the failed-mesh retry limiter. See failed_mesh_retry_policy.h.

namespace BZROpenShim
{
    namespace FailedMeshRetry
    {
        // Redirects the rel32 call inside the render-node sync FUN_00680BD0
        // that rebuilds a missing entity (-> FUN_0067F480) to a limiter that
        // retries a mesh that failed to load at most every 5 s. Fail-closed:
        // a byte-guard mismatch leaves the call untouched. Safe to call
        // repeatedly.
        void InstallFailedMeshRetryLimitIfPossible();

        // Forgets every failed name. Called at each mission run-state edge
        // (lifecycle_seams.cpp), so a new mission retries from scratch.
        void ResetMission();
    }
}
