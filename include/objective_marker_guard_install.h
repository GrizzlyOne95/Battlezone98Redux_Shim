#pragma once
// Installer for the objective marker list guard.

namespace BZROpenShim
{
    namespace ObjectiveMarker
    {
        // Fail-closed: a guard mismatch leaves the engine untouched.
        // Safe to call repeatedly.
        void InstallObjectiveMarkerGuardIfPossible();
    }
}
