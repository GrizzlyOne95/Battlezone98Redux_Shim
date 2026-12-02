// os_version_handshake_policy.h
// BZR Open Shim - pure decision logic for the multiplayer OpenShim version
// handshake (src/patches/os_version_handshake.cpp)
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Every OpenShim peer broadcasts one 8-byte 'O','V' message:
//
//   'O' 'V'  u8 proto (1)  u32 versionHash (LE)  u8 flags
//
// versionHash is FNV-1a over the build version string; flags bit 0 is set only
// by the host, when its [Multiplayer] LiftGatesWhenAllOpenShim = 1. A peer
// table keyed by sender id records what each remote announced. "All peers
// match" means a network game in which every remote player now in the engine's
// player list has announced our own hash. Mixed lobbies never match, so every
// all-OpenShim feature stays off there. No engine dependencies; unit tested.

#pragma once

#include <cstddef>
#include <cstdint>

namespace BZROpenShim
{
    namespace OsVersionHandshake
    {
        constexpr uint8_t kTag0 = 'O';
        constexpr uint8_t kTag1 = 'V';
        constexpr uint16_t kTag = 0x564F; // 'O','V' read little-endian
        constexpr uint8_t kProto = 1;
        constexpr unsigned kPacketLen = 2 + 1 + 4 + 1; // 8
        constexpr uint8_t kFlagHostLiftsGates = 0x01;

        // Re-send cadence after any change in the session's player count
        // (including the session starting): every 2 s for 30 s, then silence.
        constexpr uint64_t kResendIntervalMs = 2000;
        constexpr uint64_t kResendWindowMs = 30000;

        // NetPingDivisor when net.ini has no key, this machine hosts and every
        // peer runs the same OpenShim build. Stock is 3.
        constexpr uint32_t kAutoPingDivisor = 6;

        constexpr std::size_t kMaxPeers = 16;

        inline uint32_t HashVersionString(const char* text)
        {
            uint32_t h = 2166136261u;
            if (text)
            {
                for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p; ++p)
                {
                    h ^= *p;
                    h *= 16777619u;
                }
            }
            return h;
        }

        struct Announcement
        {
            uint32_t versionHash = 0;
            uint8_t flags = 0;
        };

        inline void EncodePacket(uint32_t versionHash, uint8_t flags, uint8_t (&out)[kPacketLen])
        {
            out[0] = kTag0;
            out[1] = kTag1;
            out[2] = kProto;
            out[3] = static_cast<uint8_t>(versionHash & 0xFF);
            out[4] = static_cast<uint8_t>((versionHash >> 8) & 0xFF);
            out[5] = static_cast<uint8_t>((versionHash >> 16) & 0xFF);
            out[6] = static_cast<uint8_t>((versionHash >> 24) & 0xFF);
            out[7] = flags;
        }

        // False for anything that is not exactly a proto-1 'OV' message.
        inline bool DecodePacket(const unsigned char* buf, unsigned len, Announcement& out)
        {
            if (!buf || len != kPacketLen || buf[0] != kTag0 || buf[1] != kTag1 || buf[2] != kProto)
                return false;
            out.versionHash = static_cast<uint32_t>(buf[3]) | (static_cast<uint32_t>(buf[4]) << 8) |
                              (static_cast<uint32_t>(buf[5]) << 16) | (static_cast<uint32_t>(buf[6]) << 24);
            out.flags = buf[7];
            return true;
        }

        struct MatchResult
        {
            unsigned peers = 0;    // remote players in the engine's list
            unsigned matched = 0;  // of those, announced our hash
            bool all = false;      // net game, >= 1 remote, all matched
            bool hostLift = false; // the host peer announced kFlagHostLiftsGates
        };

        class PeerTable
        {
        public:
            void Clear() { m_count = 0; }
            std::size_t Count() const { return m_count; }

            // False only when the table is full and the id is new.
            bool Record(uint16_t id, const Announcement& a)
            {
                for (std::size_t i = 0; i < m_count; ++i)
                {
                    if (m_entries[i].id == id)
                    {
                        m_entries[i].a = a;
                        return true;
                    }
                }
                if (m_count >= kMaxPeers)
                    return false;
                m_entries[m_count].id = id;
                m_entries[m_count].a = a;
                ++m_count;
                return true;
            }

            const Announcement* Find(uint16_t id) const
            {
                for (std::size_t i = 0; i < m_count; ++i)
                    if (m_entries[i].id == id)
                        return &m_entries[i].a;
                return nullptr;
            }

            // Drops every entry whose id is not among the current remote ids
            // (players who left).
            void RetainOnly(const uint16_t* ids, std::size_t n)
            {
                std::size_t w = 0;
                for (std::size_t i = 0; i < m_count; ++i)
                {
                    bool keep = false;
                    for (std::size_t j = 0; j < n && !keep; ++j)
                        keep = ids[j] == m_entries[i].id;
                    if (keep)
                        m_entries[w++] = m_entries[i];
                }
                m_count = w;
            }

            // remoteIds: every remote player now in the session. hostId: the
            // remote id that hosts, or 0 when this machine hosts.
            MatchResult Evaluate(bool netGame, uint32_t localHash, const uint16_t* remoteIds, std::size_t n,
                                 uint16_t hostId) const
            {
                MatchResult r;
                r.peers = static_cast<unsigned>(n);
                for (std::size_t i = 0; i < n; ++i)
                {
                    const Announcement* a = Find(remoteIds[i]);
                    if (!a || a->versionHash != localHash)
                        continue;
                    ++r.matched;
                    if (hostId != 0 && remoteIds[i] == hostId && (a->flags & kFlagHostLiftsGates))
                        r.hostLift = true;
                }
                r.all = netGame && n > 0 && r.matched == n;
                return r;
            }

        private:
            struct Entry
            {
                uint16_t id = 0;
                Announcement a;
            };
            Entry m_entries[kMaxPeers];
            std::size_t m_count = 0;
        };

        // Host-authoritative, so every peer reaches the same answer: the host
        // reads its own ini, a client trusts the host's announced flag.
        inline bool GateLiftActive(bool allMatch, bool localIsHost, bool localIniLift, bool hostAnnouncedLift)
        {
            if (!allMatch)
                return false;
            return localIsHost ? localIniLift : hostAnnouncedLift;
        }

        // Flags this peer puts on the wire.
        inline uint8_t LocalFlags(bool localIsHost, bool localIniLift)
        {
            return (localIsHost && localIniLift) ? kFlagHostLiftsGates : 0;
        }

        // NetPingDivisor to apply automatically: kAutoPingDivisor when net.ini
        // has no key, this machine hosts and every peer matched; otherwise 0
        // (leave the game's own value). An explicit key always wins and is
        // handled by the caller, so keyPresent means "never automatic".
        inline uint32_t AutoPingDivisor(bool keyPresent, bool localIsHost, bool allMatch)
        {
            return (!keyPresent && localIsHost && allMatch) ? kAutoPingDivisor : 0;
        }

        // Re-send schedule. Feed it the session's remote-player count every
        // tick (-1 = not in a network game).
        class ResendSchedule
        {
        public:
            // True when an announcement is due now.
            bool Tick(int playerCount, uint64_t nowMs)
            {
                if (playerCount < 0)
                {
                    m_lastCount = -1;
                    m_active = false;
                    return false;
                }
                if (playerCount != m_lastCount)
                {
                    m_lastCount = playerCount;
                    m_windowStart = nowMs;
                    m_lastSend = 0;
                    m_active = true;
                    m_sentInWindow = false;
                }
                if (!m_active)
                    return false;
                if (nowMs - m_windowStart > kResendWindowMs)
                {
                    m_active = false;
                    return false;
                }
                if (!m_sentInWindow || nowMs - m_lastSend >= kResendIntervalMs)
                {
                    m_lastSend = nowMs;
                    m_sentInWindow = true;
                    return true;
                }
                return false;
            }

        private:
            int m_lastCount = -1;
            uint64_t m_windowStart = 0;
            uint64_t m_lastSend = 0;
            bool m_active = false;
            bool m_sentInWindow = false;
        };
    }
}
