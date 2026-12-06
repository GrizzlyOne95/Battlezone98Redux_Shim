#pragma once

#include <cstdint>

// The one inline detour on Producer::StartBuild (0x005AECB0, engine row
// ProducerStartBuild). Two features share it, so they never race to patch the
// same prologue:
//   - TechBuilding refuses an order whose prerequisites are unmet, before the
//     stock code charges scrap and pilots;
//   - TraceAIBuildLedger observes the result (read only).

namespace BZROpenShim
{
    namespace Hooks
    {
        // Called after the stock StartBuild with its caller and result.
        using ProducerStartBuildObserver = void (*)(void* producer, void* buildClass,
                                                    uintptr_t caller, unsigned result);

        // Installs the detour once; true while it is in place. Thread: the
        // patch thread or game thread under the code-patch lock.
        bool InstallProducerStartBuildHook();

        void SetProducerStartBuildObserver(ProducerStartBuildObserver observer);
    }
}
