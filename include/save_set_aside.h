// save_set_aside.h
//
// SaveGame writes a save slot in place, so a save that faults, is refused, or
// is cut short by the process dying leaves a truncated file where the last
// good save was. PerformSave therefore moves the slot aside to
// "<slot>.openshim.prev" before the call and puts it back when the call
// fails.
//
// The invariant these functions keep: "<slot>.openshim.prev" exists only
// between BeforeSave and AfterSave. A ".prev" found at any other time means a
// save cycle did not finish, so it is the last good save and the slot beside
// it (if any) is the suspect one. It is put back over the slot; it is never
// deleted while it is the only good copy (#1658: the old entry step restored
// it only when the slot was missing and then deleted it, which threw the good
// copy away exactly when a truncated slot existed).
//
// Header-only and engine-free so the Linux CTest lane runs it against a real
// directory (tests/save_set_aside_tests.cpp).
#pragma once

#include <filesystem>
#include <system_error>

namespace BZROpenShim::SaveSetAside
{
    inline std::filesystem::path PreviousPath(const std::filesystem::path& slot)
    {
        std::filesystem::path previous = slot;
        previous += ".openshim.prev";
        return previous;
    }

    enum class Recovery
    {
        NothingSetAside,    // no ".prev": the last cycle finished, or never ran
        Restored,           // ".prev" put back over the slot
        RestoreFailed,      // ".prev" is still there; the slot could not be replaced
    };

    // Finishes a save cycle that did not finish. Safe to call whenever no
    // save is in progress: before a save, and before a slot is offered or
    // loaded.
    inline Recovery RecoverUnfinishedSave(const std::filesystem::path& slot)
    {
        const std::filesystem::path previous = PreviousPath(slot);
        std::error_code error;
        if (!std::filesystem::exists(previous, error) || error)
            return Recovery::NothingSetAside;
        std::filesystem::remove(slot, error);
        error.clear();
        std::filesystem::rename(previous, slot, error);
        return error ? Recovery::RestoreFailed : Recovery::Restored;
    }

    struct SetAside
    {
        Recovery recovery = Recovery::NothingSetAside;
        bool setAside = false;  // the slot now sits at ".prev"
    };

    // Call right before SaveGame.
    inline SetAside BeforeSave(const std::filesystem::path& slot)
    {
        SetAside result;
        result.recovery = RecoverUnfinishedSave(slot);
        // The good copy could not be put back, so it stays where it is and
        // this save is written in place beside it.
        if (result.recovery == Recovery::RestoreFailed)
            return result;
        std::error_code error;
        std::filesystem::rename(slot, PreviousPath(slot), error);
        result.setAside = !error;   // an error here is normally "no slot yet"
        return result;
    }

    enum class Outcome
    {
        Kept,               // the new save stands; no ".prev" is left behind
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
        if (saved)
        {
            // A good new save supersedes any older copy, including one an
            // earlier cycle could not put back.
            std::error_code ignored;
            std::filesystem::remove(previous, ignored);
            return Outcome::Kept;
        }
        if (!setAside)
            return Outcome::NothingToRestore;
        std::error_code ignored;
        std::filesystem::remove(slot, ignored);
        std::filesystem::rename(previous, slot, restoreError);
        return restoreError ? Outcome::RestoreFailed : Outcome::RestoredPrevious;
    }
}
