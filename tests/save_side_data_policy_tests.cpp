#include "save_side_data_policy.h"

#include <cstdio>
#include <cstring>
#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::SaveSideData;

namespace
{
    void TestFile()
    {
        const SaveId id = Identify("the save");
        const std::vector<ObjectiveText> texts = { { 0, "first", "Build a Recycler" }, { 3, "", "Second\nline" } };
        const std::string file = Encode(id, texts);

        SaveId readId;
        std::vector<ObjectiveText> read;
        Check(Decode(file, readId, read) && readId == id && read.size() == 2, "a file reads back");
        Check(read.size() == 2 && read[1].index == 3 && read[1].text == "Second\nline", "with its texts");
        Check(!(Identify("the save.") == id) && !(Identify("the sawe") == id), "another save does not match");

        bool anyShort = false;
        for (size_t length = 0; length < file.size(); ++length)
            anyShort = Decode(file.substr(0, length), readId, read) || !read.empty() || anyShort;
        Check(!anyShort, "a cut-off file is refused");
        Check(!Decode(file + "x", readId, read) && read.empty(), "a file with extra bytes is refused");
        Check(!Decode(Encode(id, { { 10, "a", "b" } }), readId, read), "a place past the panel is refused");
        Check(!Decode(Encode(id, { { 0, "sixteen letters!", "b" } }), readId, read), "an overlong name is refused");
        Check(!Decode(Encode(id, { { 0, "a", std::string(kMaxText + 1, 'x') } }), readId, read),
              "an overlong text is refused");
        Check(!Decode(Encode(id, std::vector<ObjectiveText>(11)), readId, read), "too many entries are refused");
    }

    void TestLookup()
    {
        const std::vector<ObjectiveText> texts = { { 1, "goal", "text" } };
        Check(std::strcmp(TextFor(texts, 1, "goal"), "text") == 0, "same place and name");
        Check(TextFor(texts, 0, "goal") == nullptr, "another place");
        Check(TextFor(texts, 1, "goal2") == nullptr, "another name");
        Check(TextFor(texts, 1, nullptr) == nullptr, "no name");
    }

    void TestSwitches()
    {
        int a = 0, b = 0;
        TeamSwitches switches;
        switches.Tick(&a, 100, 2, 1, 1, false);
        switches.Tick(&a, 100, 1, 1, 1, false);
        Check(switches.NewestFirst().size() == 1 && switches.NewestFirst()[0].originalTeam == 2,
              "the switch keeps the team the unit had");
        switches.Tick(&a, 100, 2, 1, 1, false); // after a save put it back
        Check(switches.NewestFirst().size() == 1, "the same grenade is one record");
        switches.Tick(&b, 100, 1, 3, 3, false);
        Check(switches.NewestFirst().size() == 2 && switches.NewestFirst()[0].switcher == &b, "newest first");
        switches.Tick(&b, 100, 3, 1, 3, true);
        switches.Tick(&a, 100, 1, 2, 1, true);
        Check(switches.NewestFirst().empty(), "an ended switch is forgotten");
        switches.Tick(&a, 100, 1, 1, 1, false);
        Check(switches.NewestFirst().empty(), "a unit already on that team is not a switch");
    }
}

int main()
{
    TestFile();
    TestLookup();
    TestSwitches();
    if (OpenShimTest::FailureCount() != 0)
    {
        std::fprintf(stderr, "save_side_data_policy_tests: %d check(s) failed\n", OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("save_side_data_policy_tests: all checks passed\n");
    return 0;
}
