// german_text_fixes.h: see src/patches/german_text_fixes.cpp.
#pragma once

namespace BZROpenShim::Hooks
{
    // Patch thread, before the menus are built. Does nothing unless the game
    // runs in German.
    void InstallGermanTextFixes();
}
