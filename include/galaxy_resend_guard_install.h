#pragma once
// Install entry point for the Galaxy.dll resend guard. See
// src/patches/galaxy_resend_guard.cpp.

namespace BZROpenShim
{
    namespace GalaxyResend
    {
        // Installs once. Call after Galaxy.dll is mapped and before the game
        // starts Galaxy, i.e. next to the network optimizer's install.
        void InstallGalaxyResendGuardIfPossible();
    }
}
