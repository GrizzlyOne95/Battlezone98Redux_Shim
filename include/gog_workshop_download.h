#pragma once

#include <cstdint>

namespace BZROpenShim
{
    namespace Hooks
    {
        // Hooks cWorkshopGoG's ensureItem (slot 1) and isReady (slot 3) vtable
        // entries to download missing Steam Workshop mods anonymously via
        // SteamCMD when [Mods] GogWorkshopAutoDownload = 1 (off by default).
        // Steam builds use cWorkshopSteam and are unaffected.
        void InstallGogWorkshopDownloadIfPossible();
        void ShutdownGogWorkshopDownload();

        // True while the GOG background worker has queued or is downloading itemId.
        bool IsGogWorkshopItemBusy(uint64_t itemId);
    }
}
