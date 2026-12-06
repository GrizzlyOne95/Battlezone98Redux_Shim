#include "deferred_modable_policy.h"
#include "modable_rebuild_phases.h"

#include <cstdio>
#include <cstring>

#include "test_check.h"

namespace
{
    using namespace BZROpenShim::DeferredModablePolicy;

    // Mirrors the store hook: record the mode being replaced, then the gate.
    GateResult Shell(State& s, int before, int target)
    {
        s.storeTarget = target;
        s.storeBefore = before;
        return DecideShellGate(s, target);
    }

    void TestShellRules()
    {
        State s;
        s.held = kModeMain;
        GateResult r = Shell(s, kModeMain, kModeIa);
        CHECK(r.skip && r.reason == GateReason::ShellDeferred && s.pending);
        r = Shell(s, kModeIa, kModeMain);
        CHECK(r.skip && r.reason == GateReason::ShellSkipped && !s.pending);

        // Unpaired store/gate: unknown before, stock rebuild.
        State u;
        u.held = kModeMain;
        r = DecideShellGate(u, kModeIa);
        CHECK(!r.skip && u.held == kModeIa);

        // Coming back from mission content without a deferred enter rebuilds.
        State m;
        m.held = kModeMain;
        r = Shell(m, kModeMission, kModeList);
        CHECK(!r.skip && m.held == kModeList && !m.pending);
    }

    void TestCampaignEnterDefersOutsideTheMount()
    {
        State s;
        s.held = kModeMain;
        GateResult r = DecideCampaignGate(s);
        CHECK(r.skip && r.reason == GateReason::CampaignEnter);
        CHECK(s.pendingMission && s.held == kModeMain);
    }

    void TestCampaignBackSkipsWhenEnterWasDeferred()
    {
        State s;
        s.held = kModeMain;
        s.pending = true;  // main -> list had deferred
        DecideCampaignGate(s);
        GateResult r = Shell(s, kModeMission, kModeList);
        CHECK(r.skip && r.reason == GateReason::CampaignBack);
        CHECK(!s.pendingMission && s.held == kModeMain && s.pending);
        r = Shell(s, kModeList, kModeMain);
        CHECK(r.skip && !s.pending);
    }

    void TestCampaignBackRebuildsWhenGroupIsNotMain()
    {
        State s;
        s.held = kModeIa;
        DecideCampaignGate(s);
        GateResult r = Shell(s, kModeMission, kModeList);
        CHECK(!r.skip && !s.pendingMission && s.held == kModeList);
    }

    void TestMountForcesTheDeferredRebuildBeforeRunning()
    {
        State s;
        s.held = kModeMain;
        s.pending = true;
        DecideCampaignGate(s);
        CHECK(BeginMissionMount(s));  // rebuild now, before the mount runs
        CHECK(!s.pendingMission && s.inMissionMount && s.held == kModeMission && !s.pending);
        FinishMissionMount(s);
        CHECK(!s.inMissionMount && !s.pending);  // Flush is then a no-op
    }

    void TestMountPathChangeRebuildsAgainAsStock()
    {
        State s;
        s.held = kModeMain;
        DecideCampaignGate(s);
        CHECK(BeginMissionMount(s));
        GateResult r = DecideCampaignGate(s);  // different path inside the mount
        CHECK(!r.skip && s.held == kModeMission && !s.pendingMission);
        FinishMissionMount(s);
    }

    void TestMountWithoutDeferredEnterIsUnchanged()
    {
        State s;
        s.held = kModeMain;
        s.pending = true;
        CHECK(!BeginMissionMount(s));
        FinishMissionMount(s);
        CHECK(s.pending && s.held == kModeMain);  // Flush decides, as before
    }

    void TestMissionRestartDoesNotRebuildTwice()
    {
        State s;
        s.held = kModeMission;
        CHECK(!BeginMissionMount(s));
        FinishMissionMount(s);
        CHECK(s.held == kModeMission && !s.pending);
    }

    void TestBackThenEnterAnotherCampaign()
    {
        State s;
        s.held = kModeMain;
        DecideCampaignGate(s);
        Shell(s, kModeMission, kModeList);
        DecideCampaignGate(s);
        CHECK(s.pendingMission && s.held == kModeMain);
        CHECK(BeginMissionMount(s));
    }

    void TestUnpairedShellGateClearsDeferredEnter()
    {
        State s;
        s.held = kModeMain;
        DecideCampaignGate(s);
        GateResult r = DecideShellGate(s, kModeList);  // no store seen
        CHECK(!r.skip && !s.pendingMission && s.held == kModeList);
        CHECK(!BeginMissionMount(s));
    }

    void TestBackWithGroupNotMainClearsDeferredEnter()
    {
        State s;
        s.held = kModeIa;
        DecideCampaignGate(s);
        Shell(s, kModeMission, kModeList);
        CHECK(!s.pendingMission);
        CHECK(!BeginMissionMount(s));
    }

    void TestRebuildPhasesSplitInit()
    {
        RebuildPhases ph;
        ph.listened = true;
        ph.preMs = 2;
        ph.clearMs = 30;
        ph.initStart = 100;
        ph.OnScriptingStarted(140);
        ph.OnScriptStart(140, "a.material");
        ph.OnScriptEnd(150, false);
        ph.OnScriptStart(150, "B.PROGRAM");
        ph.OnScriptEnd(155, false);
        ph.OnScriptStart(155, "font.fontdef");
        ph.OnScriptEnd(175, false);
        ph.OnScriptStart(175, "skip.material");
        ph.OnScriptEnd(400, true);  // skipped: not a parse
        ph.OnScriptingEnded(400);
        ph.initEnd = 420;
        ph.postMs = 4;
        ph.created = 7;
        ph.removed = 5;
        CHECK(ph.scripts == 3);
        CHECK(ph.materialMs == 15 && ph.otherMs == 20);
        CHECK(ph.slowestMs == 20 && std::strcmp(ph.slowest, "font.fontdef") == 0);
        CHECK(ph.InitMs() == 320);
        char out[320];
        ph.Format(out, sizeof(out));
        CHECK(std::strcmp(out, " (pre 2, clear 30 [5 removed], init 320 = list 40 + parse 260 [3 scripts: material 15, "
                               "other 20; slowest font.fontdef 20] + declare 20 [7 created], post 4 ms)") == 0);
    }

    void TestRebuildPhasesWithoutScriptingEvents()
    {
        RebuildPhases ph;
        ph.preMs = 1;
        ph.clearMs = 2;
        ph.initStart = 10;
        ph.initEnd = 60;
        ph.postMs = 3;
        char out[320];
        ph.Format(out, sizeof(out));
        CHECK(std::strcmp(out, " (pre 1, clear 2, init 50, post 3 ms)") == 0);
        ph.listened = true;
        ph.Format(out, sizeof(out));
        CHECK(std::strcmp(out, " (pre 1, clear 2, init 50, post 3 ms; no scripting events)") == 0);
        // An end without a start is ignored.
        ph.OnScriptEnd(70, false);
        CHECK(ph.scripts == 0);
    }
}

int main()
{
    TestShellRules();
    TestCampaignEnterDefersOutsideTheMount();
    TestCampaignBackSkipsWhenEnterWasDeferred();
    TestCampaignBackRebuildsWhenGroupIsNotMain();
    TestMountForcesTheDeferredRebuildBeforeRunning();
    TestMountPathChangeRebuildsAgainAsStock();
    TestMountWithoutDeferredEnterIsUnchanged();
    TestMissionRestartDoesNotRebuildTwice();
    TestBackThenEnterAnotherCampaign();
    TestUnpairedShellGateClearsDeferredEnter();
    TestBackWithGroupNotMainClearsDeferredEnter();
    TestRebuildPhasesSplitInit();
    TestRebuildPhasesWithoutScriptingEvents();
    if (OpenShimTest::FailureCount() == 0)
        std::printf("deferred_modable_policy_tests: all passed\n");
    return OpenShimTest::ExitCode();
}
