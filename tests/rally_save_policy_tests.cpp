// Tests for rally points kept across a save and load.
#include "rally_save_policy.h"
#include "test_check.h"

#include <cstdio>

using OpenShimTest::Check;
using namespace BZROpenShim;
using namespace BZROpenShim::RallySave;

namespace
{
    SavedRally MakeRally(const char* odf, float x, float z, float rallyX)
    {
        SavedRally rally;
        std::snprintf(rally.odf, kOdfSize, "%s", odf);
        rally.producer[0] = x;
        rally.producer[2] = z;
        rally.rally[0] = rallyX;
        return rally;
    }

    Candidate MakeCandidate(void* object, const char* odf, float x, float z)
    {
        Candidate candidate;
        candidate.object = object;
        std::snprintf(candidate.odf, kOdfSize, "%s", odf);
        candidate.position[0] = x;
        candidate.position[2] = z;
        return candidate;
    }

    void TestFile()
    {
        const SaveSideData::SaveId id{ 1234, 0x1122334455667788ull };
        const std::vector<SavedRally> written = { MakeRally("avrecy", 10, 20, 30), MakeRally("avmuf", -5, 6, 7) };
        const std::string file = Encode(id, written);
        SaveSideData::SaveId readId;
        std::vector<SavedRally> read;
        Check(Decode(file, readId, read) && readId == id && read.size() == 2, "a written file reads back");
        Check(read.size() == 2 && std::strcmp(read[1].odf, "avmuf") == 0 && read[1].producer[0] == -5.0f &&
                  read[1].rally[0] == 7.0f,
              "with its values");
        Check(!Decode(file.substr(0, file.size() - 1), readId, read) && read.empty(), "a cut file is refused");
        Check(!Decode(file + "x", readId, read) && read.empty(), "a file with extra bytes is refused");
        Check(!Decode("", readId, read), "an empty file is refused");

        std::vector<SavedRally> bad = { MakeRally("avmuf", 1, 2, NAN) };
        Check(!Decode(Encode(id, bad), readId, read), "a position that is not a number is refused");
        bad = { MakeRally("", 1, 2, 3) };
        Check(!Decode(Encode(id, bad), readId, read), "a rally without a producer name is refused");
        bad = { MakeRally("avmuf", 1, 2, 3) };
        std::memset(bad[0].odf, 'a', kOdfSize);
        Check(!Decode(Encode(id, bad), readId, read), "a name without an end is refused");
    }

    void TestMatch()
    {
        int a = 0, b = 0, c = 0;
        const std::vector<Candidate> world = { MakeCandidate(&a, "avmuf", 100, 100), MakeCandidate(&b, "AVMUF", 140, 100),
                                               MakeCandidate(&c, "avrecy", 101, 100) };
        Check(FindProducer(MakeRally("avmuf", 100, 100, 0), world) == &a, "the factory that stood there");
        Check(FindProducer(MakeRally("avmuf", 139, 101, 0), world) == &b, "the nearer of two, whatever the case");
        Check(FindProducer(MakeRally("avrecy", 100, 100, 0), world) == &c, "never another kind of producer");
        Check(FindProducer(MakeRally("avmuf", 120, 100, 0), world) == nullptr, "none when all are too far away");
        Check(FindProducer(MakeRally("avmuf", 100, 100, 0), {}) == nullptr, "none in an empty world");
    }

    void TestRestore()
    {
        const auto yes = [](const SavedRally&) { return true; };
        const auto no = [](const SavedRally&) { return false; };

        Restore restore;
        Check(!restore.Waiting() && !restore.Due(1000), "nothing to do without a save");

        restore.Load({ MakeRally("avrecy", 0, 0, 1), MakeRally("avmuf", 0, 0, 2) });
        Check(restore.Waiting() && restore.Due(1000), "due on the first playable tick");
        Check(restore.Try(no) == 0, "no producer yet");
        Check(!restore.Due(1100), "not every tick");
        Check(restore.Due(1300) && restore.Try(yes) == 2, "both set on a later try");
        Check(!restore.Due(1600), "then nothing is missing");

        restore.OnTableCleared();
        Check(restore.Due(1900) && restore.Try(yes) == 2, "set again after the mission start cleared them");

        Check(!restore.Due(1000 + Restore::kWindowMs + 1) && !restore.Waiting(), "over after the window");
        restore.OnTableCleared();
        Check(!restore.Due(1000 + Restore::kWindowMs + 500), "a later clear stays cleared");

        restore.Load({ MakeRally("avrecy", 0, 0, 1) });
        restore.Drop();
        Check(!restore.Waiting(), "the player's own rally ends it");

        restore.Load({ MakeRally("avrecy", 0, 0, 1) });
        restore.Load({});
        Check(!restore.Waiting(), "the next mission does not inherit it");
    }
}

int main()
{
    TestFile();
    TestMatch();
    TestRestore();
    return OpenShimTest::ExitCode();
}
