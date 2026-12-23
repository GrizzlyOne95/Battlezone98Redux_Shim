#pragma once

// Is the currently queued/loaded map a co-op map (its INI `customtags`
// naming "coop"/"co-op", see coop_map_policy.h)? The INI is read through
// the engine file system (PathBlock::ReadFile), so Workshop folders and
// archives resolve as they do for the game. Results are cached per map
// name; call from the UI thread (the queued-name buffer has no lock).

#include <cstddef>

namespace BZROpenShim
{
    namespace CoopMap
    {
        enum class Read
        {
            NotCoop,
            Coop,    // INI read; customtags names co-op
            Unknown, // no map name, no resolver, or the INI could not be read
        };

        // Reads the queued map's INI and classifies it. When mapOut is
        // non-null (capacity mapOutSize including the NUL), the queued map
        // name (with extension, as queued) is copied there when known.
        Read ReadCurrentMap(char* mapOut, size_t mapOutSize);

        // True only for a confirmed co-op map (Read::Coop).
        bool IsCurrentMapCoop();

        // True when the queued/loaded map's script runs BZP
        // (CoopMapPolicy::IsBzpMapScript). BZP has its own unit keys and nav
        // builds, so OpenShim's RTS keys and Build at Nav stay out of it.
        bool IsCurrentMapBzp();
    }
}
