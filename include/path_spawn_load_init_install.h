#pragma once
// Installer for the PathSpawn load-state fix (#1738). See
// src/patches/path_spawn_load_init.cpp.

namespace BZROpenShim
{
    namespace PathSpawnLoad
    {
        // Fail-closed: a byte-guard mismatch leaves the engine stock. Safe to
        // call repeatedly.
        void InstallPathSpawnLoadInitIfPossible();
    }
}
