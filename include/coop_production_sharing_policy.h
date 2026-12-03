#pragma once


namespace BZROpenShim
{
    namespace CoopProductionSharingPolicy
    {
        constexpr int kHumanTeamMin = 1;
        constexpr int kHumanTeamMax = 4;

        inline bool IsHumanTeam(int team)
        {
            return team >= kHumanTeamMin && team <= kHumanTeamMax;
        }

        inline bool TeamsCanShareProduction(int localTeam, int targetTeam, bool active)
        {
            return active && IsHumanTeam(localTeam) && IsHumanTeam(targetTeam);
        }
    }
}
