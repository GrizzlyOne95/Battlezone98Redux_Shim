#pragma once

#include <cstdint>

namespace BZROpenShim
{
    namespace CoopProductionSharingPolicy
    {
        inline bool CanActivate(bool requested, bool networkSession, bool resourceRoutingReady)
        {
            return requested && networkSession && resourceRoutingReady;
        }

        inline bool IsHumanTeam(int teamNumber)
        {
            return teamNumber >= 1 && teamNumber <= 4;
        }

        inline bool AreMutuallyAllied(int teamA, int teamB, uint32_t alliesA, uint32_t alliesB)
        {
            if (!IsHumanTeam(teamA) || !IsHumanTeam(teamB) || teamA == teamB)
                return false;
            return (alliesA & (1u << teamB)) != 0 && (alliesB & (1u << teamA)) != 0;
        }

        inline bool CanSelectAlliedProducer(bool sharingActive,
                                            bool normalSelection,
                                            int localTeam,
                                            int targetTeam,
                                            uint32_t localAllies,
                                            uint32_t targetAllies,
                                            bool supportedProducer)
        {
            if (!sharingActive || !normalSelection || !supportedProducer ||
                !IsHumanTeam(localTeam) || !IsHumanTeam(targetTeam) || localTeam == targetTeam)
                return false;

            return AreMutuallyAllied(localTeam, targetTeam, localAllies, targetAllies);
        }
    }
}
