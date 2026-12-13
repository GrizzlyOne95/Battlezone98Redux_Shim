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

        // Network sync ('C','P' messages). Team resources live per machine and
        // the engine never sends them, so the host's Team 1 is the one pool:
        // the host broadcasts it, guests forward their own changes as deltas.
        constexpr uint16_t kNetTag = 0x5043; // 'C','P' read little-endian
        constexpr uint8_t kNetVersion = 1;
        enum NetKind : uint8_t
        {
            kNetBuild = 1, // guest -> owner: u32 producer net id, char odf[8]
            kNetPool = 2,  // host -> guests: u32 scrap, i32 maxScrap, i32 pilots, i32 maxPilots
            kNetDelta = 3, // guest -> host: i32 scrap, maxScrap, pilots, maxPilots
        };
        constexpr unsigned kNetHeaderLen = 4; // tag2 ver1 kind1
        constexpr unsigned kNetBuildLen = kNetHeaderLen + 4 + 8;
        constexpr unsigned kNetPoolLen = kNetHeaderLen + 16;
        constexpr unsigned kNetDeltaLen = kNetHeaderLen + 16;

        inline unsigned NetMessageLength(uint8_t kind)
        {
            switch (kind)
            {
            case kNetBuild: return kNetBuildLen;
            case kNetPool: return kNetPoolLen;
            case kNetDelta: return kNetDeltaLen;
            default: return 0;
            }
        }

        // Who may act on a message: builds run where the producer is local,
        // pool state comes only from the host and lands only on guests, deltas
        // come only from guests and land only on the host.
        inline bool AcceptNetMessage(uint8_t kind, bool iAmHost, bool senderIsHost)
        {
            switch (kind)
            {
            case kNetBuild: return true;
            case kNetPool: return !iAmHost && senderIsHost;
            case kNetDelta: return iAmHost && !senderIsHost;
            default: return false;
            }
        }

        // A guest forwards a change only for its own team: Team 1 and other
        // guests' teams are changed on their owners' machines, and a script
        // that runs on every peer would otherwise count twice.
        inline bool ShouldForwardGuestChange(bool iAmHost, int changedTeam, int localTeam)
        {
            return !iAmHost && changedTeam != 1 && IsHumanTeam(changedTeam) && changedTeam == localTeam;
        }

        // The host applies a guest's spend against a pool that may have moved
        // since: never take the pool below zero.
        inline int32_t ClampDelta(int32_t current, int32_t delta)
        {
            if (delta < 0 && current + delta < 0)
                return current > 0 ? -current : 0;
            return delta;
        }
    }
}
