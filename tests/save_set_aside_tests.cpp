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
    const fs::path marker = SetAside::MarkerPath(slot);
    const fs::path kept = SetAside::KeptPath(slot);
    Check(prev.filename() == "quick.sav.openshim.prev", "the set-aside name is the slot name plus .openshim.prev");
    Check(marker.filename() == "quick.sav.openshim.saving", "the marker name is the slot name plus .openshim.saving");
    const auto clean = [&] { return !Exists(prev) && !Exists(marker) && !Exists(kept); };

    // First save ever: nothing to set aside, nothing left behind.
    {
        const auto before = SetAside::BeforeSave(slot);
        Check(!before.setAside && before.recovery == SetAside::Recovery::NothingSetAside,
              "first save sets nothing aside");
        Check(Exists(marker), "the marker is up while the first save runs");
        EngineWrites(slot, "save1");
        Check(SetAside::AfterSave(slot, true, before.setAside, error) == SetAside::Outcome::Kept,
              "first save is kept");
        Check(Read(slot) == "save1" && clean(), "first save leaves the slot and nothing else");
    }

    // A good save over a good save.
    {
        const auto before = SetAside::BeforeSave(slot);
        Check(before.setAside && Read(prev) == "save1" && !Exists(slot) && Exists(marker),
              "the old slot waits at .prev under a marker during the save");
        EngineWrites(slot, "save2");
        Check(SetAside::AfterSave(slot, true, before.setAside, error) == SetAside::Outcome::Kept, "second save is kept");
        Check(Read(slot) == "save2" && clean(), "a good save removes .prev and the marker");
    }

    // SaveGame faults or returns false after truncating the slot.
    {
        const auto before = SetAside::BeforeSave(slot);
        EngineWrites(slot, "trunc");
        Check(SetAside::AfterSave(slot, false, before.setAside, error) == SetAside::Outcome::RestoredPrevious && !error,
              "a failed save restores the previous slot");
        Check(Read(slot) == "save2" && clean(), "after a failed save the slot is the last good save");
    }

    // SaveGame fails before creating any file.
    {
        const auto before = SetAside::BeforeSave(slot);
        Check(SetAside::AfterSave(slot, false, before.setAside, error) == SetAside::Outcome::RestoredPrevious,
              "a save that wrote nothing restores the previous slot");
        Check(Read(slot) == "save2" && clean(), "the slot is back when no file was written");
    }

    // #1658: the process dies inside SaveGame after the file was created.
    // The next session finds a truncated slot beside a good .prev and a marker.
    {
        const auto before = SetAside::BeforeSave(slot);
        Check(before.setAside, "slot set aside before the interrupted save");
        EngineWrites(slot, "trunc");
        // no AfterSave: the process is gone.

        // The load screen asks first: it must be offered the good save.
        Check(SetAside::RecoverUnfinishedSave(slot) == SetAside::Recovery::Restored,
              "an unfinished cycle is recovered before the slot is offered");
        Check(Read(slot) == "save2" && clean(), "recovery puts the good save back over the truncated slot");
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
        Check(Read(slot) == "save2" && clean(), "the good save survives two failed cycles");
    }

    // The process dies inside SaveGame before the file was created.
    {
        const auto before = SetAside::BeforeSave(slot);
        Check(before.setAside && !Exists(slot), "no slot while the interrupted save runs");
        Check(SetAside::RecoverUnfinishedSave(slot) == SetAside::Recovery::Restored && Read(slot) == "save2" && clean(),
              "a missing slot is restored from .prev");
    }

    // The save succeeded and the process died (or the delete was refused)
    // before .prev was removed: marker gone, older copy still beside the new
    // slot. The newer save must survive the load screen and the next save.
    {
        const auto before = SetAside::BeforeSave(slot);
        EngineWrites(slot, "save3");
        fs::remove(marker, error);              // AfterSave got this far, then stopped
        Check(Read(prev) == "save2" && !Exists(marker), "a finished save can leave its set-aside copy behind");

        Check(SetAside::RecoverUnfinishedSave(slot) == SetAside::Recovery::KeptBesideSlot,
              "a copy beside a finished slot is not restored over it");
        Check(Read(slot) == "save3" && Read(prev) == "save2", "the load screen is offered the newer save; nothing deleted");

        const auto next = SetAside::BeforeSave(slot);
        Check(next.recovery == SetAside::Recovery::KeptBesideSlot && next.setAside,
              "the next save moves the old copy out of the way and sets the newer slot aside");
        Check(Read(kept) == "save2" && Read(prev) == "save3", "the old copy is kept, the newer save is the one set aside");
        EngineWrites(slot, "trunc");
        Check(SetAside::AfterSave(slot, false, next.setAside, error) == SetAside::Outcome::RestoredPrevious &&
                  Read(slot) == "save3",
              "a failed save after that restores the newer save");
        (void)before;
        fs::remove(kept, error);
        Check(clean(), "only the kept copy was left, and the test removed it");
    }

    // A copy with no slot and no marker (left by an older build that died
    // before the engine created the file) is the only save there is.
    {
        fs::rename(slot, prev, error);
        Check(SetAside::RecoverUnfinishedSave(slot) == SetAside::Recovery::Restored && Read(slot) == "save3" && clean(),
              "a lone set-aside copy becomes the slot");
    }

    // A failed save with nothing set aside leaves whatever is there alone.
    {
        fs::remove(slot, error);
        const auto before = SetAside::BeforeSave(slot);
        Check(!before.setAside, "nothing to set aside without a slot");
        Check(SetAside::AfterSave(slot, false, before.setAside, error) == SetAside::Outcome::NothingToRestore,
              "a failed first save has nothing to restore");
        Check(clean(), "nothing is left behind by a failed first save");
    }

    // A first save that died inside SaveGame: a marker and a truncated slot,
    // nothing to put back. The marker goes; the slot is left for the player.
    {
        const auto before = SetAside::BeforeSave(slot);
        EngineWrites(slot, "trunc");
        (void)before;
        Check(SetAside::RecoverUnfinishedSave(slot) == SetAside::Recovery::NothingSetAside && clean() &&
                  Read(slot) == "trunc",
              "a lone marker is cleared and the slot is left alone");
    }

    // A good save clears a stale copy and marker that an earlier cycle left.
    {
        Write(slot, "save4");
        Write(prev, "older");
        Write(marker, "");
        EngineWrites(slot, "save5");
        Check(SetAside::AfterSave(slot, true, false, error) == SetAside::Outcome::Kept && clean() &&
                  Read(slot) == "save5",
              "a good save removes a stale .prev and marker even when nothing was set aside this cycle");
    }

    fs::remove_all(dir, error);
    return OpenShimTest::ExitCode();
}
