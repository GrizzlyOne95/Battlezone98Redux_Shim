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
        constexpr uint8_t kNetVersion = 2;
        enum NetKind : uint8_t
        {
            kNetBuild = 1, // guest -> owner: u32 producer net id, char odf[8]
            kNetPool = 2,  // host -> guests: u32 scrap, i32 maxScrap, i32 pilots, i32 maxPilots,
                           //   u32 ackCount, then kMaxAcks x (u32 guestKey, u32 lastAppliedSeq)
            kNetDelta = 3, // guest -> host: i32 scrap, maxScrap, pilots, maxPilots, u32 guestKey, u32 seq
            kNetBuildState = 4, // owner -> peers: u32 producer net id, char odf[8] (empty = idle),
                                //   f32 build time left
        };
        constexpr unsigned kMaxAcks = 4;
        constexpr unsigned kNetHeaderLen = 4; // tag2 ver1 kind1
        constexpr unsigned kNetBuildLen = kNetHeaderLen + 4 + 8;
        constexpr unsigned kNetPoolLen = kNetHeaderLen + 16 + 4 + kMaxAcks * 8;
        constexpr unsigned kNetDeltaLen = kNetHeaderLen + 16 + 8;
        constexpr unsigned kNetBuildStateLen = kNetHeaderLen + 4 + 8 + 4;

        inline unsigned NetMessageLength(uint8_t kind)
        {
            switch (kind)
            {
            case kNetBuild: return kNetBuildLen;
            case kNetPool: return kNetPoolLen;
            case kNetDelta: return kNetDeltaLen;
            case kNetBuildState: return kNetBuildStateLen;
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
            case kNetBuildState: return true; // the receiver checks the sender owns the producer
            default: return false;
            }
        }

        // Build effects on remote producers. A Recycler or Factory plays its
        // build effect (construction blobs, effect and sound) only while its
        // build class (+0x300) is set, and only the owner's copy ever sets it,
        // so other players see an idle producer. The owner sends its build
        // state when it changes, and every 2 s while a build runs so a lost or
        // late message catches up; peers write it onto their remote copy.
        constexpr unsigned long long kBuildStateHeartbeatMs = 2000;
        constexpr float kMaxMirroredBuildTime = 600.0f;

        // Owner side, once per scan: `known` is whether this producer was in
        // the last scan's table, `lastClass` what was last sent for it and
        // `lastTimeLeft` the build time left seen in the last scan.
        inline bool ShouldSendBuildState(bool known, uint32_t lastClass, uint32_t currentClass,
                                         float lastTimeLeft, float currentTimeLeft,
                                         unsigned long long now, unsigned long long nextHeartbeat)
        {
            if (!known)
                return currentClass != 0; // an idle producer needs no message
            if (lastClass != currentClass)
                return true; // started, switched or finished
            if (currentClass == 0)
                return false;
            // The same class again between two scans: the time left went up.
            if (currentTimeLeft > lastTimeLeft + 0.5f)
                return true;
            return now >= nextHeartbeat;
        }

        // Receiver side: build time left as written to the remote copy. NaN,
        // negative and absurd values from the wire are clamped.
        inline float ClampMirroredBuildTime(float remaining)
        {
            if (!(remaining > 0.0f))
                return 0.0f;
            return remaining > kMaxMirroredBuildTime ? kMaxMirroredBuildTime : remaining;
        }

        // Receiver side: a build state is applied only to this machine's
        // remote copy of a producer the sender owns, and only while the guard
        // that stops a remote copy from finishing a build is installed
        // (without it the copy would build a duplicate unit locally).
        inline bool AcceptBuildState(bool finishGuardInstalled, bool remoteCopy, uint16_t ownerId,
                                     uint16_t senderId)
        {
            return finishGuardInstalled && remoteCopy && ownerId != 0 && ownerId == senderId;
        }

        // A guest forwards a change only for its own team: Team 1 and other
        // guests' teams are changed on their owners' machines, and a script
        // that runs on every peer would otherwise count twice.
        inline bool ShouldForwardGuestChange(bool iAmHost, int changedTeam, int localTeam)
        {
            return !iAmHost && changedTeam != 1 && IsHumanTeam(changedTeam) && changedTeam == localTeam;
        }

        // One machine is the source of each team's pool changes: the host for
        // Team 1 (and its own team), each guest for its own team. The host
        // discards its copy of a guest team's change (a script on every peer,
        // or a building created on every machine), because that guest's delta
        // carries it; counting both would add it twice.
        inline bool HostDiscardsTeamChange(bool iAmHost, int changedTeam, int localTeam)
        {
            return iAmHost && IsHumanTeam(changedTeam) && changedTeam != 1 && changedTeam != localTeam;
        }

        // The host applies a guest's spend against a pool that may have moved
        // since: never take the pool below zero.
        inline int32_t ClampDelta(int32_t current, int32_t delta)
        {
            if (delta < 0 && static_cast<int64_t>(current) + delta < 0)
                return current > 0 ? -current : 0;
            return delta;
        }

        struct ResourceDelta
        {
            int32_t scrap = 0;
            int32_t maxScrap = 0;
            int32_t pilots = 0;
            int32_t maxPilots = 0;

            bool IsZero() const { return !scrap && !maxScrap && !pilots && !maxPilots; }
            void Add(const ResourceDelta& other)
            {
                scrap += other.scrap;
                maxScrap += other.maxScrap;
                pilots += other.pilots;
                maxPilots += other.maxPilots;
            }
        };

        // Guest side: deltas sent but not yet in a pool from the host. A pool
        // that arrives before the host applied them would undo them locally
        // (a spend the guest could make again), so the guest adds these back
        // until the pool's ack for its key reaches their sequence number.
        struct InFlightDeltas
        {
            static constexpr unsigned kCapacity = 32;
            uint32_t seq[kCapacity] = {};
            ResourceDelta delta[kCapacity] = {};
            unsigned count = 0;

            // False when full: the caller holds the delta and sends it later.
            bool Push(uint32_t sequence, const ResourceDelta& d)
            {
                if (count == kCapacity)
                    return false;
                seq[count] = sequence;
                delta[count] = d;
                ++count;
                return true;
            }

            void Ack(uint32_t appliedSeq)
            {
                unsigned kept = 0;
                for (unsigned i = 0; i < count; ++i)
                {
                    if (seq[i] > appliedSeq)
                    {
                        seq[kept] = seq[i];
                        delta[kept] = delta[i];
                        ++kept;
                    }
                }
                count = kept;
            }

            ResourceDelta Sum() const
            {
                ResourceDelta total{};
                for (unsigned i = 0; i < count; ++i)
                    total.Add(delta[i]);
                return total;
            }
        };

        // Host side: the last delta sequence applied for each guest key, sent
        // back in every pool. A new key takes a free slot, else the oldest.
        struct AckTable
        {
            uint32_t key[kMaxAcks] = {};
            uint32_t seq[kMaxAcks] = {};
            uint32_t stamp[kMaxAcks] = {};
            uint32_t clock = 0;

            void Record(uint32_t guestKey, uint32_t sequence)
            {
                if (!guestKey)
                    return;
                unsigned slot = kMaxAcks;
                for (unsigned i = 0; i < kMaxAcks && slot == kMaxAcks; ++i)
                    if (key[i] == guestKey)
                        slot = i;
                for (unsigned i = 0; i < kMaxAcks && slot == kMaxAcks; ++i)
                    if (!key[i])
                        slot = i;
                if (slot == kMaxAcks)
                {
                    slot = 0;
                    for (unsigned i = 1; i < kMaxAcks; ++i)
                        if (stamp[i] < stamp[slot])
                            slot = i;
                }
                const bool fresh = key[slot] != guestKey;
                key[slot] = guestKey;
                if (fresh || sequence > seq[slot])
                    seq[slot] = sequence;
                stamp[slot] = ++clock;
            }

            // 0 when the host has applied nothing from this key.
            static uint32_t Find(const uint32_t* keys, const uint32_t* seqs, unsigned n, uint32_t guestKey)
            {
                for (unsigned i = 0; i < n && i < kMaxAcks; ++i)
                    if (keys[i] && keys[i] == guestKey)
                        return seqs[i];
                return 0;
            }
        };
    }
}
