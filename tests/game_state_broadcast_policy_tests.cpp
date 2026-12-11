#include "game_state_broadcast_policy.h"

#include <cstdio>
#include <cstdlib>

namespace
{
    int g_Failures = 0;

    void Check(bool condition, const char* label)
    {
        if (!condition)
        {
            std::fprintf(stderr, "FAIL: %s\n", label);
            ++g_Failures;
        }
    }
}

int main()
{
    using namespace BZROpenShim::GameStateBroadcastPolicy;

    // Plans.
    const Plan single = ChoosePlan(true, false, 0);
    Check(single.view == View::AllTeams && single.delayMs == 0, "single player: all teams, no delay");
    const Plan singleFull = ChoosePlan(true, true, 600);
    Check(singleFull.view == View::AllTeams && singleFull.delayMs == 0,
          "single player ignores the multiplayer full view and delay");
    const Plan mpOwn = ChoosePlan(false, false, 120);
    Check(mpOwn.view == View::OwnTeam && mpOwn.delayMs == 0, "multiplayer: own team, live");
    const Plan mpFull = ChoosePlan(false, true, 120);
    Check(mpFull.view == View::AllTeams && mpFull.delayMs == 120000, "multiplayer full view: all teams, delayed");
    Check(ChoosePlan(false, true, 0).delayMs == kMinMultiplayerDelaySec * 1000u,
          "multiplayer full view: a zero delay is raised to the floor");
    Check(ChoosePlan(false, true, 5).delayMs == kMinMultiplayerDelaySec * 1000u,
          "multiplayer full view: a short delay is raised to the floor");
    Check(ChoosePlan(false, true, 100000).delayMs == kMaxMultiplayerDelaySec * 1000u,
          "multiplayer full view: a long delay is capped");
    Check(mpOwn != mpFull && single != mpOwn && single == ChoosePlan(true, true, 30), "plan comparison");

    // Delay clamp and parsing.
    Check(ClampMultiplayerDelaySec(-5) == kMinMultiplayerDelaySec, "clamp: negative");
    Check(ClampMultiplayerDelaySec(30) == 30, "clamp: floor kept");
    Check(ClampMultiplayerDelaySec(45) == 45, "clamp: in range kept");
    Check(ClampMultiplayerDelaySec(601) == kMaxMultiplayerDelaySec, "clamp: ceiling");
    long long seconds = -1;
    Check(ParseDelaySeconds(" 45 ", seconds) && seconds == 45, "parse: spaces around a number");
    Check(ParseDelaySeconds("0", seconds) && seconds == 0, "parse: zero reads (the clamp raises it)");
    Check(!ParseDelaySeconds("", seconds), "parse: empty refused");
    Check(!ParseDelaySeconds("   ", seconds), "parse: blank refused");
    Check(!ParseDelaySeconds("30s", seconds), "parse: trailing text refused");
    Check(!ParseDelaySeconds("abc", seconds), "parse: not a number refused");

    // Object filter.
    Check(IncludeObject(View::AllTeams, 3, 1), "all teams: another team sent");
    Check(IncludeObject(View::AllTeams, 0, -1), "all teams: neutral sent without a local team");
    Check(IncludeObject(View::OwnTeam, 2, 2), "own team: own object sent");
    Check(!IncludeObject(View::OwnTeam, 3, 2), "own team: enemy object withheld");
    Check(!IncludeObject(View::OwnTeam, 0, 2), "own team: neutral object withheld");
    Check(!IncludeObject(View::OwnTeam, 0, 0), "own team: team 0 is never a local team");
    Check(!IncludeObject(View::OwnTeam, -2147483647 - 1, -2147483647 - 1), "own team: unknown local team sends nothing");
    Check(!IncludeObject(View::OwnTeam, 16, 16), "own team: out-of-range local team sends nothing");

    // Delay timing.
    Check(!DueForSend(1000, 30999, 30000), "due: not before the delay");
    Check(DueForSend(1000, 31000, 30000), "due: at the delay");
    Check(DueForSend(1000, 1000, 0), "due: no delay sends at once");
    Check(!DueForSend(5000, 1000, 0), "due: a clock that went back holds the frame");
    Check(DelayedSampleIntervalMs(30000) == 100, "interval: 30 s keeps 10 Hz");
    Check(DelayedSampleIntervalMs(600000) == 2000, "interval: 600 s samples every 2 s");
    Check(600000 / DelayedSampleIntervalMs(600000) <= kMaxDelayedFrames, "interval: frame budget held at the ceiling");

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "game_state_broadcast_policy_tests: %d failure(s)\n", g_Failures);
        return EXIT_FAILURE;
    }
    std::printf("game_state_broadcast_policy_tests: all checks passed\n");
    return EXIT_SUCCESS;
}
