// save_side_data.h -- see src/patches/save_side_data.cpp.
#pragma once

#include <cstdint>

namespace BZROpenShim
{
    namespace Hooks
    {
        // The REL32 rows this file answers, and the detour for one of them (0
        // to leave the stock call). originalTarget is what the call reaches.
        bool IsSaveSideDataPatchName(const char* name);
        uint32_t PrepareSaveSideData(const char* name, uint32_t site, void* originalTarget);

        // Around every SaveGame call, ours (autosave.cpp) and the engine's.
        void BeforeNativeSave();
        void AfterNativeSave(const char* path, bool saved);

        // Swaps the TeamSwitcher Simulate slot once. Retried by the caller
        // until it returns true (done, or given up).
        bool InstallTeamSwitchTracking();

        // The mission ended: forget its switches and restored texts.
        void ResetSaveSideData();
    }
}
