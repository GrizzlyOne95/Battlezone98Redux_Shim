// save_set_aside.h
//
// SaveGame writes a save slot in place, so a save that faults, is refused, or
// is cut short by the process dying leaves a truncated file where the last
// good save was. PerformSave therefore moves the slot aside to
// "<slot>.openshim.prev" before the call and puts it back when the call
// fails.
//
// Two files say where a cycle stands (#1658):
//   <slot>.openshim.saving  a marker: SaveGame has been started on this slot
//                           and has not been seen to succeed
//   <slot>.openshim.prev    the slot as it was before that SaveGame
//
// BeforeSave writes the marker, then moves the slot aside. AfterSave, on
// success, removes the marker first and the set-aside copy second; on failure
// it puts the copy back and then removes the marker. So, found outside a save:
//   marker + .prev    the save never finished: .prev is the last good save
//                     and is put back over whatever the slot holds
//   .prev, no marker  the save succeeded and only the clean-up was cut short
//                     (or the delete was refused): the slot is the newer
//                     save. Nothing is ever deleted on that evidence alone;
//                     see RecoverUnfinishedSave.
// The old entry step restored .prev only when the slot was missing and then
// deleted it, which threw the good copy away exactly when a truncated slot
// existed.
//
// Header-only and engine-free so the Linux CTest lane runs it against a real
// directory (tests/save_set_aside_tests.cpp).
#pragma once

#include <filesystem>
#include <fstream>
#include <system_error>

namespace BZROpenShim::SaveSetAside
{
    inline std::filesystem::path WithSuffix(const std::filesystem::path& slot, const char* suffix)
    {
        std::filesystem::path path = slot;
        path += suffix;
        return path;
    }
    inline std::filesystem::path PreviousPath(const std::filesystem::path& slot)
    {
        return WithSuffix(slot, ".openshim.prev");
    }
    inline std::filesystem::path MarkerPath(const std::filesystem::path& slot)
    {
        return WithSuffix(slot, ".openshim.saving");
    }
    // Where a set-aside copy goes when it cannot be told which of it and the
    // slot is the good save. Kept for the player; OpenShim never reads it.
    inline std::filesystem::path KeptPath(const std::filesystem::path& slot)
    {
        return WithSuffix(slot, ".openshim.kept");
    }

    inline bool Exists(const std::filesystem::path& path)
    {
        std::error_code error;
        return std::filesystem::exists(path, error) && !error;
    }

    enum class Recovery
    {
        NothingSetAside,    // no set-aside copy to deal with
        Restored,           // unfinished save: the copy is back in the slot
        RestoreFailed,      // unfinished save, but the slot could not be replaced
        KeptBesideSlot,     // finished save with a leftover copy: slot untouched
    };

    // Deals with what an earlier cycle left behind. Safe to call whenever no
    // save is in progress: before a save, and before a slot is offered or
    // loaded. `beforeSave` says the set-aside name is about to be needed.
    inline Recovery RecoverUnfinishedSave(const std::filesystem::path& slot, bool beforeSave = false)
    {
        const std::filesystem::path previous = PreviousPath(slot);
        const std::filesystem::path marker = MarkerPath(slot);
        std::error_code error;
        if (!Exists(previous))
        {
            // A marker alone is a first save that never finished, or a slot
            // that could not be moved aside: there is nothing to put back.
            std::filesystem::remove(marker, error);
            return Recovery::NothingSetAside;
        }
        if (Exists(marker))
        {
            std::filesystem::remove(slot, error);
            error.clear();
            std::filesystem::rename(previous, slot, error);
            if (error)
                return Recovery::RestoreFailed;
            std::filesystem::remove(marker, error);
            return Recovery::Restored;
        }
        if (!Exists(slot))
        {
            // No slot at all: the copy is the only save there is.
            std::filesystem::rename(previous, slot, error);
            return error ? Recovery::RestoreFailed : Recovery::Restored;
        }
        // A copy beside a slot with no marker. By this header's own steps the
        // slot is the newer, finished save; a copy left by a build from
        // before the marker existed could instead be the good one beside a
        // truncated slot. Neither file is deleted. The slot stays as it is,
        // and when the name is needed the copy moves to ".openshim.kept".
        if (beforeSave)
        {
            std::filesystem::remove(KeptPath(slot), error);
            error.clear();
            std::filesystem::rename(previous, KeptPath(slot), error);
            if (error)
                return Recovery::RestoreFailed;
        }
        return Recovery::KeptBesideSlot;
    }

    struct SetAside
    {
        Recovery recovery = Recovery::NothingSetAside;
        bool setAside = false;  // the slot now sits at ".prev", under a marker
    };

    // Call right before SaveGame.
    inline SetAside BeforeSave(const std::filesystem::path& slot)
    {
        SetAside result;
        result.recovery = RecoverUnfinishedSave(slot, true);
        // The set-aside name is still taken, so this save is written in place
        // and the copy stays where it is.
        if (result.recovery == Recovery::RestoreFailed)
            return result;
        // Marker first: a set-aside copy without one would read as a save
        // that finished. No marker, no set-aside.
        {
            std::ofstream marker(MarkerPath(slot), std::ios::binary | std::ios::trunc);
            if (!marker.is_open())
                return result;
        }
        std::error_code error;
        std::filesystem::rename(slot, PreviousPath(slot), error);
        result.setAside = !error;   // an error here is normally "no slot yet"
        return result;
    }

    enum class Outcome
    {
        Kept,               // the new save stands
        RestoredPrevious,   // the save failed and the previous slot is back
        RestoreFailed,      // the save failed and ".prev" could not be put back
        NothingToRestore,   // the save failed and nothing had been set aside
    };

    // Call right after SaveGame. `saved` is true only for a call that
    // returned success without raising. `restoreError` carries the rename
    // error for RestoreFailed.
    inline Outcome AfterSave(const std::filesystem::path& slot, bool saved, bool setAside,
                             std::error_code& restoreError)
    {
        restoreError.clear();
        const std::filesystem::path previous = PreviousPath(slot);
        std::error_code ignored;
        if (saved)
        {
            // Marker first: from here the slot is the good save, whatever
            // happens to the copy. A copy this delete leaves behind is
            // handled as KeptBesideSlot, never restored over the slot.
            std::filesystem::remove(MarkerPath(slot), ignored);
            std::filesystem::remove(previous, ignored);
            return Outcome::Kept;
        }
        if (!setAside)
        {
            std::filesystem::remove(MarkerPath(slot), ignored);
            return Outcome::NothingToRestore;
        }
        std::filesystem::remove(slot, ignored);
        std::filesystem::rename(previous, slot, restoreError);
        if (restoreError)
            return Outcome::RestoreFailed;  // marker stays: the next recovery tries again
        std::filesystem::remove(MarkerPath(slot), ignored);
        return Outcome::RestoredPrevious;
    }
}
