// Options > Controls rebinding (include/input_map_rebind_policy.h): the key goes
// to the command's keyboard block, never into a mouse block.
#include "input_map_rebind_policy.h"

#include <cstdio>
#include <string>
#include <vector>
#include "test_check.h"

namespace
{
    struct Line
    {
        size_t lineIndex;
        bool positive;
        std::string source;
    };
    struct Block
    {
        std::string command;
        size_t closeLineIndex;
        std::vector<Line> bindingLines;
        bool hasPositiveNonKeyboard;
    };
    using Lines = std::vector<std::string>;

    bool Apply(const std::vector<Block>& blocks, const char* command, Lines& lines, std::string& error)
    {
        return BZROpenShim::InputMapRebind::Apply(blocks, command, "V", lines, error);
    }

    // The stock weapon_fire layout: the mouse block first, the keyboard block second.
    void TestKeyboardBlockWinsOverAnEarlierMouseBlock()
    {
        Lines lines = { "weapon_fire {", "\t+ mouse\t\tLeftBtn", "\t- keyboard\tLeftShift", "}", "",
                        "weapon_fire {", "\t+ keyboard  Insert", "\t- program\tEditMode", "}" };
        const std::vector<Block> blocks = {
            { "weapon_fire", 3, { { 1, true, "mouse" }, { 2, false, "keyboard" } }, true },
            { "weapon_fire", 8, { { 6, true, "keyboard" }, { 7, false, "program" } }, false },
        };
        Lines expected = lines;
        expected[6] = "\t+ keyboard V";
        std::string error;
        CHECK(Apply(blocks, "weapon_fire", lines, error));
        CHECK(lines == expected);
    }

    void TestMouseOnlyCommandGetsItsOwnBlock()
    {
        Lines lines = { "weapon_special {", "\t+ mouse\t\tMiddleBtn", "}", "", "jump {", "\t+ keyboard E", "}" };
        const std::vector<Block> blocks = {
            { "weapon_special", 2, { { 1, true, "mouse" } }, true },
            { "jump", 6, { { 5, true, "keyboard" } }, false },
        };
        const Lines expected = { "weapon_special {", "\t+ mouse\t\tMiddleBtn", "}",
                                 "", "weapon_special {", "\t+ keyboard V", "\t- program EditMode", "}",
                                 "", "jump {", "\t+ keyboard E", "}" };
        std::string error;
        CHECK(Apply(blocks, "weapon_special", lines, error));
        CHECK(lines == expected);
    }

    // A map the old writer damaged has a mixed block first; the pure one still wins.
    void TestPureKeyboardBlockWinsOverAMixedOne()
    {
        Lines lines = { "a {", "\t+ keyboard Q", "\t+ mouse LeftBtn", "}", "a {", "\t+ Keyboard Insert", "}" };
        const std::vector<Block> blocks = {
            { "a", 3, { { 1, true, "keyboard" }, { 2, true, "mouse" } }, true },
            { "a", 6, { { 5, true, "Keyboard" } }, false },
        };
        std::string error;
        CHECK(Apply(blocks, "a", lines, error));
        CHECK(lines[1] == "\t+ keyboard Q");
        CHECK(lines[5] == "\t+ keyboard V");
    }

    // menu_next is Shift + left button in one block: the key replaces Shift.
    void TestMixedOnlyCommandKeepsItsShape()
    {
        Lines lines = { "menu_next {", "\t+ mouse\t\tLeftBtn", "\t+ keyboard\tLeftShift", "}" };
        const std::vector<Block> blocks = {
            { "menu_next", 3, { { 1, true, "mouse" }, { 2, true, "keyboard" } }, true },
        };
        std::string error;
        CHECK(Apply(blocks, "menu_next", lines, error));
        CHECK(lines.size() == 4 && lines[2] == "\t+ keyboard V");
    }

    void TestFailuresChangeNothing()
    {
        Lines lines = { "a {", "\t+ mouse LeftBtn" };
        const Lines before = lines;
        std::string error;
        CHECK(!Apply({ { "a", SIZE_MAX, { { 1, true, "mouse" } }, true } }, "a", lines, error));
        CHECK(!error.empty() && lines == before);
        error.clear();
        CHECK(!Apply({}, "a", lines, error));
        CHECK(!error.empty() && lines == before);
    }
}

int main()
{
    TestKeyboardBlockWinsOverAnEarlierMouseBlock();
    TestMouseOnlyCommandGetsItsOwnBlock();
    TestPureKeyboardBlockWinsOverAMixedOne();
    TestMixedOnlyCommandKeepsItsShape();
    TestFailuresChangeNothing();
    if (OpenShimTest::FailureCount() == 0)
        std::printf("input_map_rebind_policy_tests: all passed\n");
    return OpenShimTest::ExitCode();
}
