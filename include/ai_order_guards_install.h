#pragma once
// Installer for the turret attack and Armory launch crash guards. See
// src/patches/ai_order_guards.cpp.

namespace BZROpenShim
{
    namespace AiOrderGuards
    {
        // Fail-closed: a byte-guard mismatch leaves that site stock. Safe to
        // call repeatedly.
        void InstallAiOrderGuardsIfPossible();
    }
}
