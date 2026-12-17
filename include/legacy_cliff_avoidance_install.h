#pragma once
// Installer for [SinglePlayer] LegacyCliffAvoidance (#1569).

namespace BZROpenShim
{
    namespace LegacyCliff
    {
        // Fail-closed: a byte-guard mismatch leaves the engine untouched.
        // Safe to call repeatedly.
        void InstallLegacyCliffAvoidanceIfPossible();
    }
}
