#pragma once

namespace BZROpenShim
{
    // Installs the exact-build Ogre light-list observer/reorder hook when the
    // feature or its trace is requested. Safe to call repeatedly while Ogre is
    // loading; unknown builds fail closed.
    void InstallEnhancedLightSelectionIfPossible();

    // Returns the normalized world-space vector pointing *toward* the primary
    // directional sun light last observed by Ogre's light-list population.
    // Returns false when no directional light has been observed yet.
    bool TryGetPrimarySunWorldDirection(float outDirToSun[3]);
}
