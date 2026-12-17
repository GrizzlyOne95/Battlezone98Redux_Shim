#pragma once
// Installer for the WeaponMine heightScale fix (#1570).

namespace BZROpenShim
{
    namespace WeaponMineHeight
    {
        // Fail-closed: a byte-guard mismatch leaves the engine untouched.
        // Safe to call repeatedly.
        void InstallWeaponMineHeightIfPossible();
    }
}
