// redux_compatibility.h
// Guarded compatibility patches for confirmed Redux 2.2.301 defects.

#pragma once

#include "hook_engine.h"

#include <vector>

namespace BZROpenShim
{
    struct ReduxCompatibilityGate
    {
        // engine_addresses rows (language initializer, setlocale IAT) bound.
        bool bound = false;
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
