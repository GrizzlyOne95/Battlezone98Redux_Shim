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

    Check(JudgeSetAiControl(2, true, false, false) == AiControlCall::Pass, "script load may enable");
    Check(JudgeSetAiControl(2, false, false, false) == AiControlCall::Pass, "script load may disable");
    Check(JudgeSetAiControl(1, true, true, false) == AiControlCall::RefuseLateEnable, "late enable of a team with no AI");
    Check(JudgeSetAiControl(2, true, true, true) == AiControlCall::Pass, "a team with AI may be switched back on");
    Check(JudgeSetAiControl(2, false, true, true) == AiControlCall::Pass, "late disable is stock");
    Check(JudgeSetAiControl(16, false, false, false) == AiControlCall::RefuseTeam, "team 16 is out of range");
    Check(JudgeSetAiControl(-1, true, true, false) == AiControlCall::RefuseTeam, "negative team");

    std::printf("script crash guard policy tests: %d failure(s)\n", OpenShimTest::FailureCount());
    return OpenShimTest::ExitCode();
}
