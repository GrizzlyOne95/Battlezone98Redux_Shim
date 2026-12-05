// redux_compatibility.h
// Guarded compatibility patches for confirmed Redux 2.2.301 defects.

#pragma once

#include "hook_engine.h"

#include <string>
#include <vector>

namespace BZROpenShim
{
    struct ReduxCompatibilityGate
    {
        bool steam = false;
        bool supportedHash = false;
        bool settledBytes = false;
        uint32_t moduleBase = 0;
        uint32_t imageSize = 0;
        uint64_t fileSize = 0;
        std::string sha256;
    };

    bool IsReduxCompatibilityPatchName(const char* name);
    // True once ApplyReduxCompatibilityPatches has written the named site.
    bool ReduxCompatibilityPatchApplied(const char* name);
    ReduxCompatibilityGate PrepareReduxCompatibilityGate(bool steam);

    // Applies the locale call site on its own, the two ASCII BZN comma-decimal
    // reader sites as one guarded group, and the two TRN producer sites as
    // another. Returns the number of patch sites written.
    int ApplyReduxCompatibilityPatches(
        std::vector<HookEngine::PatchDef>& patches,
        const ReduxCompatibilityGate& gate);
}
