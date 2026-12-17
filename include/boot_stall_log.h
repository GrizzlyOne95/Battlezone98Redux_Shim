#pragma once

namespace BZROpenShim
{
    // Writes logs\\openshim_boot_stall.log when no frame is drawn within 20 s
    // of start, and again at 60 s: where every thread of the game is (#1575).
    // Read-only; the watcher ends at the first frame.
    // OPENSHIM_DISABLE_BOOT_STALL_LOG=1 turns it off.
    void StartBootStallLog();

    // A menu screen is being built: the game got through its start.
    void NoteBootDone();
}
