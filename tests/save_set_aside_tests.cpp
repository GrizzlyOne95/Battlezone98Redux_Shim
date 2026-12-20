// Runs the save set-aside steps against a real directory: every way a save
// cycle can end, and what the next cycle and the load screen then find.
#include "save_set_aside.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include "test_check.h"

using OpenShimTest::Check;
namespace fs = std::filesystem;
namespace SetAside = BZROpenShim::SaveSetAside;

namespace
{
    void Write(const fs::path& path, const std::string& text)
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << text;
    }

    std::string Read(const fs::path& path)
    {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }

    bool Exists(const fs::path& path)
    {
        std::error_code error;
        return fs::exists(path, error);
    }

    // What SaveGame does to the slot: writes it in place.
    void EngineWrites(const fs::path& slot, const std::string& text) { Write(slot, text); }
}

int main()
{
    std::error_code error;
    const fs::path dir = fs::temp_directory_path() / "openshim_save_set_aside_tests";
    fs::remove_all(dir, error);
    fs::create_directories(dir, error);
    const fs::path slot = dir / "quick.sav";
    const fs::path prev = SetAside::PreviousPath(slot);
    Check(prev.filename() == "quick.sav.openshim.prev", "the set-aside name is the slot name plus .openshim.prev");

    // First save ever: nothing to set aside, nothing left behind.
    {
        const auto before = SetAside::BeforeSave(slot);
        Check(!before.setAside && before.recovery == SetAside::Recovery::NothingSetAside,
              "first save sets nothing aside");
        EngineWrites(slot, "save1");
        Check(SetAside::AfterSave(slot, true, before.setAside, error) == SetAside::Outcome::Kept,
              "first save is kept");
        Check(Read(slot) == "save1" && !Exists(prev), "first save leaves the slot and no .prev");
    }

    // A good save over a good save.
    {
        const auto before = SetAside::BeforeSave(slot);
        Check(before.setAside && Read(prev) == "save1" && !Exists(slot), "the old slot waits at .prev during the save");
        EngineWrites(slot, "save2");
        Check(SetAside::AfterSave(slot, true, before.setAside, error) == SetAside::Outcome::Kept, "second save is kept");
        Check(Read(slot) == "save2" && !Exists(prev), "a good save removes .prev");
    }

    // SaveGame faults or returns false after truncating the slot.
    {
        const auto before = SetAside::BeforeSave(slot);
        EngineWrites(slot, "trunc");
        Check(SetAside::AfterSave(slot, false, before.setAside, error) == SetAside::Outcome::RestoredPrevious && !error,
              "a failed save restores the previous slot");
        Check(Read(slot) == "save2" && !Exists(prev), "after a failed save the slot is the last good save");
    }

    // SaveGame fails before creating any file.
    {
        const auto before = SetAside::BeforeSave(slot);
        Check(SetAside::AfterSave(slot, false, before.setAside, error) == SetAside::Outcome::RestoredPrevious,
              "a save that wrote nothing restores the previous slot");
        Check(Read(slot) == "save2" && !Exists(prev), "the slot is back when no file was written");
    }

    // #1658: the process dies inside SaveGame after the file was created.
    // The next session finds a truncated slot beside a good .prev.
    {
        const auto before = SetAside::BeforeSave(slot);
        Check(before.setAside, "slot set aside before the interrupted save");
        EngineWrites(slot, "trunc");
        // no AfterSave: the process is gone.

        // The load screen asks first: it must be offered the good save.
        Check(SetAside::RecoverUnfinishedSave(slot) == SetAside::Recovery::Restored,
              "an unfinished cycle is recovered before the slot is offered");
        Check(Read(slot) == "save2" && !Exists(prev), "recovery puts the good save back over the truncated slot");
        Check(SetAside::RecoverUnfinishedSave(slot) == SetAside::Recovery::NothingSetAside,
              "recovery is idempotent");
    }

    // Same death, but the next thing that happens is another save.
    {
        auto before = SetAside::BeforeSave(slot);
        EngineWrites(slot, "trunc");
        // process dies; next session saves again and that save fails too.
        before = SetAside::BeforeSave(slot);
        Check(before.recovery == SetAside::Recovery::Restored && before.setAside,
              "the next save first puts the good copy back, then sets it aside");
        Check(Read(prev) == "save2", "the copy set aside is the good save, not the truncated one");
        EngineWrites(slot, "trunc2");
        Check(SetAside::AfterSave(slot, false, before.setAside, error) == SetAside::Outcome::RestoredPrevious,
              "a second failed save still restores the good copy");
        Check(Read(slot) == "save2" && !Exists(prev), "the good save survives two failed cycles");
    }

    // The process dies inside SaveGame before the file was created.
    {
        const auto before = SetAside::BeforeSave(slot);
        Check(before.setAside && !Exists(slot), "no slot while the interrupted save runs");
        Check(SetAside::RecoverUnfinishedSave(slot) == SetAside::Recovery::Restored && Read(slot) == "save2",
              "a missing slot is restored from .prev");
    }

    // A failed save with nothing set aside leaves whatever is there alone.
    {
        fs::remove(slot, error);
        const auto before = SetAside::BeforeSave(slot);
        Check(!before.setAside, "nothing to set aside without a slot");
        Check(SetAside::AfterSave(slot, false, before.setAside, error) == SetAside::Outcome::NothingToRestore,
              "a failed first save has nothing to restore");
        Check(!Exists(prev), "no .prev appears from a failed first save");
    }

    // A good save supersedes a stale .prev that an earlier cycle left.
    {
        Write(slot, "save3");
        Write(prev, "older");
        EngineWrites(slot, "save4");
        Check(SetAside::AfterSave(slot, true, false, error) == SetAside::Outcome::Kept && !Exists(prev) &&
                  Read(slot) == "save4",
              "a good save removes a stale .prev even when nothing was set aside this cycle");
    }

    fs::remove_all(dir, error);
    return OpenShimTest::ExitCode();
}
