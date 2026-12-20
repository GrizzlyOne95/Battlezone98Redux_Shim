// mode_stress_plan_tests.cpp
// The mode-transition stress driver's plan-file parser (include/mode_stress_plan.h).
#include "mode_stress_plan.h"

#include <cstdio>
#include <string>

namespace
{
    using namespace BZROpenShim::ModeStress;

    int g_failures = 0;
    void check(bool ok, const char* text)
    {
        if (!ok)
        {
            std::fprintf(stderr, "FAIL: %s\n", text);
            ++g_failures;
        }
    }

    void TestFullPlan()
    {
        const ParseResult r = ParsePlan(
            "# default plan\r\n"
            "shell 5\r\n"
            "mission misn03cr.bzn 90 cr_campaign   # trailing comment\r\n"
            "\r\n"
            "  ia crsetup.bzn 60\r\n"
            "mp_host dm01.bzn 30\r\n"
            "mission bd01cr.bzn 45\r\n"
            "loop 2\r\n");
        check(r.ok, "the full plan parses");
        check(r.plan.loops == 2, "loop count is read");
        check(r.plan.steps.size() == 5, "five steps, comments and blanks skipped");
        if (r.plan.steps.size() != 5)
            return;
        check(r.plan.steps[0].kind == StepKind::Shell && r.plan.steps[0].seconds == 5, "shell step");
        check(r.plan.steps[1].kind == StepKind::Mission && r.plan.steps[1].arg == "misn03cr.bzn" &&
                  r.plan.steps[1].seconds == 90 && r.plan.steps[1].campaign == "cr_campaign" &&
                  r.plan.steps[1].line == 3,
              "mission step keeps bzn, seconds, campaign and line");
        check(r.plan.steps[2].kind == StepKind::InstantAction && r.plan.steps[2].arg == "crsetup.bzn",
              "ia step with leading spaces");
        check(r.plan.steps[3].kind == StepKind::MpHost && r.plan.steps[3].arg == "dm01.bzn" &&
                  r.plan.steps[3].seconds == 30,
              "mp_host step keeps the map and seconds");
        check(r.plan.steps[4].campaign.empty(), "campaign is optional");
        check(std::string(KindName(StepKind::InstantAction)) == "ia", "kind names match the plan words");
    }

    void TestUiStep()
    {
        const ParseResult r = ParsePlan("shell 3\nui campaign_reset 60   # confirmation dialog\nshell 3\n");
        check(r.ok, "a plan with a ui step parses");
        check(r.plan.steps.size() == 3, "ui is a step of its own");
        if (r.plan.steps.size() != 3)
            return;
        const Step& ui = r.plan.steps[1];
        check(ui.kind == StepKind::Ui && ui.arg == "campaign_reset" && ui.seconds == 60 && ui.line == 2 &&
                  ui.campaign.empty(),
              "ui step keeps the screen id, seconds and line");
        check(std::string(KindName(StepKind::Ui)) == "ui", "the ui kind name matches the plan word");
        check(ParsePlan("ui a234567890123456789012345678901 1").ok, "a 31-char screen id fits");
        check(ParsePlan("ui database 3600").ok, "the parser does not check the registry");
    }

    void TestQuickSaveSteps()
    {
        const ParseResult r = ParsePlan("mission a.bzn 30\nqsave 5\nqload 10\nqsave 1\nia b.bzn 20\nqload 3\nshell 2\n");
        check(r.ok, "a qsave/qload chain after mission and ia parses");
        check(r.plan.steps.size() == 7, "qsave and qload are steps of their own");
        if (r.plan.steps.size() != 7)
            return;
        check(r.plan.steps[1].kind == StepKind::QuickSave && r.plan.steps[1].seconds == 5 &&
                  r.plan.steps[1].arg.empty() && r.plan.steps[1].line == 2,
              "qsave step keeps seconds and line");
        check(r.plan.steps[2].kind == StepKind::QuickLoad && r.plan.steps[2].seconds == 10, "qload step");
        check(r.plan.steps[5].kind == StepKind::QuickLoad, "qload right after ia");
        check(std::string(KindName(StepKind::QuickSave)) == "qsave" &&
                  std::string(KindName(StepKind::QuickLoad)) == "qload",
              "the qsave/qload kind names match the plan words");
        check(ParsePlan("ia a.bzn 5\nqsave 3600\nloop 2\n").ok, "a chain with a loop parses");
    }

    void TestDisplaySteps()
    {
        const ParseResult r = ParsePlan(
            "display 2\n"                 // 1: main menu
            "mission a.bzn 30\n"          // 2
            "display 3   # in mission\n"  // 3: in the mission
            "qsave 5\n"                   // 4: still in it
            "display 1\n"                 // 5: in it
            "qload 5\n"                   // 6
            "shell 2\n"                   // 7
            "display 100\n"               // 8: main menu
            "mp_host dm01.bzn 30\n"       // 9
            "display 1\n");               // 10: after mp_host leaves
        check(r.ok, "a plan with display steps parses");
        check(r.plan.steps.size() == 10, "display is a step of its own");
        if (r.plan.steps.size() != 10)
            return;
        const Step& first = r.plan.steps[0];
        check(first.kind == StepKind::Display && first.cycles == 2 && first.seconds == 0 && first.arg.empty() &&
                  first.line == 1,
              "display keeps its cycle count and line");
        check(!first.inMission, "a first display step runs on the main menu");
        check(r.plan.steps[2].inMission && r.plan.steps[2].cycles == 3, "display after mission runs in it");
        check(r.plan.steps[3].inMission, "qsave after an in-mission display is in the mission");
        check(r.plan.steps[4].inMission, "display after qsave stays in the mission");
        check(r.plan.steps[5].inMission, "qload after an in-mission display");
        check(!r.plan.steps[7].inMission && r.plan.steps[7].cycles == 100, "display after shell is on the menu");
        check(!r.plan.steps[9].inMission, "display after mp_host is on the menu (mp_host leaves)");
        check(!r.plan.steps[1].inMission && !r.plan.steps[6].inMission && !r.plan.steps[8].inMission,
              "launch and shell steps are not in-mission");
        check(std::string(KindName(StepKind::Display)) == "display", "the display kind name matches the plan word");

        const ParseResult chain = ParsePlan("ia a.bzn 5\ndisplay 1\ndisplay 1\nqload 3\n");
        check(chain.ok && chain.plan.steps.size() == 4 && chain.plan.steps[1].inMission &&
                  chain.plan.steps[2].inMission && chain.plan.steps[3].inMission,
              "two display steps chain inside an ia mission");
        check(ParsePlan("display 1\nloop 3\n").ok, "a display-only plan with a loop parses");
    }

    void TestDefaults()
    {
        const ParseResult r = ParsePlan("ia a.bzn 1");
        check(r.ok && r.plan.loops == 1, "no loop line means one pass");
        check(ParsePlan("shell 0").ok, "a zero-second shell gap is allowed");
        check(ParsePlan("mission ABC.BZN 3600").ok, "upper-case extension and max seconds accepted");
        check(ParsePlan("mission a23456789ab.bzn 5").ok, "a 15-char name fits the engine buffer");
        check(ParsePlan("ia ostest_longmapname.bzn 5").ok, "a 22-char name fits the widened buffer");
        check(ParsePlan("mission a2345678901234567890123456789012345678901234567890123456789.bzn 5").ok,
              "a 63-char name fits the widened buffer");
    }

    void ExpectError(const char* text, int line, const char* what)
    {
        const ParseResult r = ParsePlan(text);
        check(!r.ok, what);
        check(r.errorLine == line, what);
        check(!r.error.empty(), what);
        check(r.plan.steps.empty(), what);
    }

    void TestLuaCheckStep()
    {
        const ParseResult r = ParsePlan("shell 3\nluacheck exuapi.bzn 120 CAPABILITIES  # EXU check\nqsave 5\nshell 3\n");
        check(r.ok, "a plan with a luacheck step parses");
        check(r.plan.steps.size() == 4, "luacheck is a step of its own");
        if (r.plan.steps.size() != 4)
            return;
        const Step& lc = r.plan.steps[1];
        check(lc.kind == StepKind::InstantAction && lc.arg == "exuapi.bzn" && lc.seconds == 120 &&
                  lc.checkTag == "CAPABILITIES" && lc.campaign.empty() && lc.line == 2,
              "luacheck is an Instant Action load that keeps the check tag");
        check(r.plan.steps[2].kind == StepKind::QuickSave, "qsave may follow a luacheck step");
        check(r.plan.steps[0].checkTag.empty() && r.plan.steps[3].checkTag.empty(), "other steps carry no tag");
        check(ParsePlan("luacheck a.bzn 5 a234567890123456789012345678901").ok, "a 31-char tag fits");
    }

    void TestErrors()
    {
        ExpectError("", 0, "an empty plan is refused");
        ExpectError("# only comments\n\n", 0, "a comment-only plan is refused");
        ExpectError("shell 5\nfly away 3\n", 2, "an unknown kind is refused with its line");
        ExpectError("mission misn03cr 90\n", 1, "a bzn without .bzn is refused");
        ExpectError("mission a23456789012345678901234567890123456789012345678901234567890.bzn 5\n", 1,
                    "a 64-char name overflows the widened buffer");
        ExpectError("mission ../x.bzn 5\n", 1, "path characters are refused");
        ExpectError("ia a.bzn 0\n", 1, "zero seconds is refused for a load");
        ExpectError("ia a.bzn 3601\n", 1, "over an hour is refused");
        ExpectError("ia a.bzn 5 extra\n", 1, "ia takes no campaign");
        ExpectError("ia a.bzn -5\n", 1, "negative seconds are refused");
        ExpectError("ia a.bzn 5x\n", 1, "trailing junk in seconds is refused");
        ExpectError("mission a.bzn 5 bad/id\n", 1, "a campaign id with a slash is refused");
        ExpectError("mp_host dm01 5\n", 1, "mp_host needs a .bzn map");
        ExpectError("mp_host dm01.bzn 0\n", 1, "mp_host refuses zero seconds");
        ExpectError("mp_host dm01.bzn\n", 1, "mp_host needs seconds");
        ExpectError("mp_host dm01.bzn 5 cr_campaign\n", 1, "mp_host takes no campaign");
        ExpectError("mp_join 127.0.0.1:17770 5\n", 1, "the old mp_join kind is gone");
        ExpectError("ui campaign_reset\n", 1, "ui needs seconds");
        ExpectError("ui 30\n", 1, "ui needs a screen id");
        ExpectError("ui campaign_reset 0\n", 1, "ui refuses zero seconds");
        ExpectError("ui campaign_reset 3601\n", 1, "ui refuses over an hour");
        ExpectError("ui campaign_reset 30 extra\n", 1, "ui takes two arguments");
        ExpectError("ui ../reset 30\n", 1, "ui refuses path characters in the screen id");
        ExpectError("ui a2345678901234567890123456789012 30\n", 1, "ui refuses a 32-char screen id");
        ExpectError("qsave 5\n", 1, "qsave cannot be the first step");
        ExpectError("qload 5\nmission a.bzn 5\n", 1, "qload cannot be the first step");
        ExpectError("shell 1\nqsave 5\n", 2, "qsave cannot follow shell");
        ExpectError("shell 1\nui campaign_reset 30\nqload 5\n", 3, "qload cannot follow ui");
        ExpectError("mp_host dm01.bzn 30\nqsave 5\n", 2, "qsave cannot follow mp_host");
        ExpectError("mp_host dm01.bzn 30\nqload 5\n", 2, "qload cannot follow mp_host");
        ExpectError("mission a.bzn 5\nqsave\n", 2, "qsave needs seconds");
        ExpectError("mission a.bzn 5\nqload 0\n", 2, "qload refuses zero seconds");
        ExpectError("mission a.bzn 5\nqsave 3601\n", 2, "qsave refuses over an hour");
        ExpectError("mission a.bzn 5\nqsave 5 extra\n", 2, "qsave takes one argument");
        ExpectError("luacheck a.bzn 5\n", 1, "luacheck needs a tag");
        ExpectError("luacheck a.bzn 5 TAG extra\n", 1, "luacheck takes three arguments");
        ExpectError("luacheck a 5 TAG\n", 1, "luacheck needs a .bzn map");
        ExpectError("luacheck a.bzn 0 TAG\n", 1, "luacheck refuses zero seconds");
        ExpectError("luacheck a.bzn 5 bad]tag\n", 1, "luacheck refuses a tag that would break the [tag] match");
        ExpectError("luacheck a.bzn 5 a2345678901234567890123456789012\n", 1, "luacheck refuses a 32-char tag");
        ExpectError("display\n", 1, "display needs a cycle count");
        ExpectError("display 0\n", 1, "display refuses zero cycles");
        ExpectError("display 101\n", 1, "display refuses over 100 cycles");
        ExpectError("display 2 extra\n", 1, "display takes one argument");
        ExpectError("display -1\n", 1, "display refuses a negative count");
        ExpectError("display 2x\n", 1, "display refuses trailing junk");
        ExpectError("display 1\nqsave 5\n", 2, "qsave cannot follow a main-menu display");
        ExpectError("shell 1\ndisplay 1\nqload 5\n", 3, "qload cannot follow a display after shell");
        ExpectError("mp_host dm01.bzn 30\ndisplay 1\nqsave 5\n", 3, "qsave cannot follow a display after mp_host");
        ExpectError("shell\n", 1, "shell needs seconds");
        ExpectError("shell 1\nloop 2\nloop 3\n", 3, "loop twice is refused");
        ExpectError("shell 1\nloop 0\n", 2, "loop 0 is refused");
        ExpectError("shell 1\nloop 101\n", 2, "loop over 100 is refused");

        std::string many;
        for (int i = 0; i < 65; ++i)
            many += "shell 1\n";
        ExpectError(many.c_str(), 65, "more than 64 steps is refused");
    }
}

int main()
{
    TestFullPlan();
    TestUiStep();
    TestQuickSaveSteps();
    TestLuaCheckStep();
    TestDisplaySteps();
    TestDefaults();
    TestErrors();
    if (g_failures == 0)
    {
        std::printf("mode_stress_plan_tests: all checks passed\n");
        return 0;
    }
    std::printf("mode_stress_plan_tests: %d failure(s)\n", g_failures);
    return 1;
}
