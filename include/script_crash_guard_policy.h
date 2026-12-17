// script_crash_guard_policy.h -- rules for src/patches/script_crash_guards.cpp.
// Free of Windows and engine dependencies so
// tests/script_crash_guard_policy_tests.cpp can pin them.
#pragma once

namespace BZROpenShim
{
    namespace ScriptCrashGuardPolicy
    {
        constexpr int kTeamCount = 16;

        // A patrol that reaches the end of its path with no strategic AI to
        // pick a new spot drives its own path again. That needs somewhere to
        // go: a path whose points all sit this close to the first would finish
        // again within a few ticks and replan for ever.
        constexpr float kMinPatrolSpan = 10.0f;
        constexpr int kMaxPathPoints = 4096;

        // points: count pairs of (x, z).
        inline bool PatrolPathCanRestart(const float* points, int count)
        {
            if (!points || count < 2 || count > kMaxPathPoints)
                return false;
            for (int i = 1; i < count; ++i)
            {
                const float dx = points[i * 2] - points[0];
                const float dz = points[i * 2 + 1] - points[1];
                if (dx * dx + dz * dz > kMinPatrolSpan * kMinPatrolSpan)
                    return true;
            }
            return false;
        }

        enum class AiControlCall
        {
            Pass,
            RefuseTeam,
            RefuseLateEnable,
        };

        // Stock builds a team's strategic AI once, as the mission starts, and
        // only for teams switched on by then. Switching a team on later leaves
        // the flag set with nothing behind it, and the next unit built or
        // scrap change reads null. A team that has its AI may still be
        // switched off and on.
        inline AiControlCall JudgeSetAiControl(int team, bool enable,
                                               bool aiStarted, bool teamHasAi)
        {
            if (team < 0 || team >= kTeamCount)
                return AiControlCall::RefuseTeam;
            if (enable && aiStarted && !teamHasAi)
                return AiControlCall::RefuseLateEnable;
            return AiControlCall::Pass;
        }
    }
}
