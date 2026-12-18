#include "script_crash_guard_policy.h"

#include <cstdio>
#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::ScriptCrashGuardPolicy;

int main()
{
    const float route[] = { 0.0f, 0.0f, 100.0f, 0.0f };
    const float tiny[] = { 5.0f, 5.0f, 8.0f, 5.0f, 5.0f, 9.0f };
    const float returns[] = { 0.0f, 0.0f, 0.0f, 80.0f, 1.0f, 0.0f };
    Check(PatrolPathCanRestart(route, 2), "a two-point route is driven again");
    Check(PatrolPathCanRestart(returns, 3), "a route that ends where it began still has a lap to drive");
    Check(!PatrolPathCanRestart(tiny, 3), "a route with nowhere to go ends the order");
    Check(!PatrolPathCanRestart(route, 1), "one point is not a route");
    Check(!PatrolPathCanRestart(nullptr, 2), "no path ends the order");
    Check(!PatrolPathCanRestart(route, kMaxPathPoints + 1), "a nonsense count is refused");

    Check(JudgeSetAiControl(2, true, false, false, false) == AiControlCall::Pass, "script load may enable");
    Check(JudgeSetAiControl(2, false, false, false, false) == AiControlCall::Pass, "script load may disable");
    Check(JudgeSetAiControl(1, true, true, false, false) == AiControlCall::RefuseLateEnable, "late enable of a team with no AI");
    Check(JudgeSetAiControl(2, true, true, true, false) == AiControlCall::Pass, "a team with AI may be switched back on");
    Check(JudgeSetAiControl(2, false, true, true, false) == AiControlCall::Pass, "late disable is stock");
    Check(JudgeSetAiControl(16, false, false, false, false) == AiControlCall::RefuseTeam, "team 16 is out of range");
    Check(JudgeSetAiControl(-1, true, true, false, false) == AiControlCall::RefuseTeam, "negative team");

    Check(JudgeSetAiControl(1, true, true, false, true) == AiControlCall::Queue, "late enable waits for the AI tick");
    Check(JudgeSetAiControl(2, false, true, true, true) == AiControlCall::Queue, "late disable waits for the AI tick");
    Check(JudgeSetAiControl(2, true, false, false, true) == AiControlCall::Pass, "script load never waits");
    Check(JudgeSetAiControl(16, true, true, false, true) == AiControlCall::RefuseTeam, "team 16 never waits");

    Check(JudgeToggle(true, false, false) == ToggleAction::CreateTeam, "on with no record builds one");
    Check(JudgeToggle(true, true, true) == ToggleAction::StartPlanning, "on with a record resumes planning");
    Check(JudgeToggle(true, true, false) == ToggleAction::RefuseStaleRecord, "a record that missed updates is not reused");
    Check(JudgeToggle(false, true, true) == ToggleAction::StopPlanning, "off stops the planning only");
    Check(JudgeToggle(false, false, false) == ToggleAction::None, "off with no record has nothing to do");

    Check(ReportAiControl(false, 0, true, true, false, true), "a network game gets the stock answer");
    Check(ReportAiControl(true, 1, false, true, false, false), "a queued on reads as on");
    Check(!ReportAiControl(true, 0, false, true, true, true), "a queued off reads as off");
    Check(!ReportAiControl(true, -1, true, true, true, true), "a paused team reads as off");
    Check(!ReportAiControl(true, -1, false, true, false, true), "a flag with no record is not an AI team");
    Check(ReportAiControl(true, -1, false, false, false, true), "before the AI starts the flag is the answer");
    Check(ReportAiControl(true, -1, false, true, true, true), "a running AI team reads as on");

    std::printf("script crash guard policy tests: %d failure(s)\n", OpenShimTest::FailureCount());
    return OpenShimTest::ExitCode();
}
