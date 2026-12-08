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
//
// Optional trailing field (13 bytes in all), the match-modifier state of the
// sender (mp_match_modifiers.cpp):
//
//   ... u8 modsFlags (bit 0 = installed and active)  u16 scrapCenti (LE)
//       u16 damageCenti (LE)
//
// This build decodes 8 bytes (no field) or 13 or more (field; anything after
// it is ignored for later extensions). Builds before the field accepted only
// exactly 8 bytes, so they drop the 13-byte message and see this peer as not
// announced; that changes nothing in practice because two builds only ever
// match when their version strings hash alike.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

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
        constexpr unsigned kModsFieldLen = 1 + 2 + 2;
        constexpr unsigned kPacketLenWithMods = kPacketLen + kModsFieldLen; // 13
        constexpr uint8_t kModsActive = 0x01;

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
            bool hasMods = false;     // the trailing field was present
            uint8_t modsFlags = 0;
            uint16_t modsScrap = 0;   // hundredths
            uint16_t modsDamage = 0;  // hundredths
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

        // The base message plus the match-modifier field.
        inline void EncodePacketWithMods(uint32_t versionHash, uint8_t flags, bool modsActive, uint16_t scrapCenti,
                                         uint16_t damageCenti, uint8_t (&out)[kPacketLenWithMods])
        {
            uint8_t base[kPacketLen] = {};
            EncodePacket(versionHash, flags, base);
            for (unsigned i = 0; i < kPacketLen; ++i)
                out[i] = base[i];
            out[8] = modsActive ? kModsActive : 0;
            out[9] = static_cast<uint8_t>(scrapCenti & 0xFF);
            out[10] = static_cast<uint8_t>(scrapCenti >> 8);
            out[11] = static_cast<uint8_t>(damageCenti & 0xFF);
            out[12] = static_cast<uint8_t>(damageCenti >> 8);
        }

        // False for anything that is not a proto-1 'OV' message of 8 bytes
        // (no mods field) or of 13 bytes or more (mods field; the rest is
        // ignored).
        inline bool DecodePacket(const unsigned char* buf, unsigned len, Announcement& out)
        {
            if (!buf || (len != kPacketLen && len < kPacketLenWithMods) || buf[0] != kTag0 || buf[1] != kTag1 ||
                buf[2] != kProto)
                return false;
            Announcement a;
            a.versionHash = static_cast<uint32_t>(buf[3]) | (static_cast<uint32_t>(buf[4]) << 8) |
                            (static_cast<uint32_t>(buf[5]) << 16) | (static_cast<uint32_t>(buf[6]) << 24);
            a.flags = buf[7];
            if (len >= kPacketLenWithMods)
            {
                a.hasMods = true;
                a.modsFlags = buf[8];
                a.modsScrap = static_cast<uint16_t>(buf[9] | (buf[10] << 8));
                a.modsDamage = static_cast<uint16_t>(buf[11] | (buf[12] << 8));
            }
            out = a;
            return true;
        }

        // Why the match modifiers cannot use the lobby's values (the first
        // remote player that fails, in player-list order).
        enum class ModsReason : uint8_t
        {
            Agree,          // every remote player confirmed our values
            NotNetGame,
            NoPeers,        // network game with no remote player
            NoAnnouncement, // stock peer, kill switch, or not heard yet
            OtherBuild,     // announced another OpenShim build
            NoModsField,    // same build string but no mods field (older)
            Inactive,       // match modifiers stood down on that peer
            OtherValues,    // active with different values
        };

        inline const char* ModsReasonText(ModsReason r)
        {
            switch (r)
            {
            case ModsReason::Agree: return "every peer confirmed the same values";
            case ModsReason::NotNetGame: return "not a network game";
            case ModsReason::NoPeers: return "no remote players";
            case ModsReason::NoAnnouncement: return "no OpenShim announcement (stock, handshake off, or not heard yet)";
            case ModsReason::OtherBuild: return "different OpenShim build";
            case ModsReason::NoModsField: return "build announces no match-modifier state";
            case ModsReason::Inactive: return "match modifiers not active there";
            case ModsReason::OtherValues: return "different values";
            }
            return "?";
        }

        struct ModsAgreement
        {
            bool all = false;
            ModsReason reason = ModsReason::NotNetGame;
            uint16_t peer = 0; // the remote that failed, 0 when none
        };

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

            // Every remote player now in the session announced our build with
            // the match modifiers active and exactly these values.
            ModsAgreement EvaluateMods(bool netGame, uint32_t localHash, const uint16_t* remoteIds, std::size_t n,
                                       uint16_t scrapCenti, uint16_t damageCenti) const
            {
                ModsAgreement r;
                if (!netGame)
                    return r;
                if (n == 0)
                {
                    r.reason = ModsReason::NoPeers;
                    return r;
                }
                for (std::size_t i = 0; i < n; ++i)
                {
                    const Announcement* a = Find(remoteIds[i]);
                    ModsReason why = ModsReason::Agree;
                    if (!a)
                        why = ModsReason::NoAnnouncement;
                    else if (a->versionHash != localHash)
                        why = ModsReason::OtherBuild;
                    else if (!a->hasMods)
                        why = ModsReason::NoModsField;
                    else if (!(a->modsFlags & kModsActive))
                        why = ModsReason::Inactive;
                    else if (a->modsScrap != scrapCenti || a->modsDamage != damageCenti)
                        why = ModsReason::OtherValues;
                    if (why != ModsReason::Agree)
                    {
                        r.reason = why;
                        r.peer = remoteIds[i];
                        return r;
                    }
                }
                r.all = true;
                r.reason = ModsReason::Agree;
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

        // What the lobby shows for one remote player. Unknown covers stock
        // players and OpenShim players whose announcement has not arrived yet.
        enum class PeerStatus : uint8_t
        {
            Unknown,
            SameBuild,
            OtherBuild,
        };

        inline PeerStatus StatusOf(const PeerTable& table, uint16_t id, uint32_t localHash)
        {
            const Announcement* a = table.Find(id);
            if (!a)
                return PeerStatus::Unknown;
            return a->versionHash == localHash ? PeerStatus::SameBuild : PeerStatus::OtherBuild;
        }

        struct RoomSummary
        {
            unsigned remotes = 0;    // remote players in the room
            unsigned sameBuild = 0;  // announced our build
            unsigned otherBuild = 0; // announced another OpenShim build
        };

        inline RoomSummary Summarize(const PeerTable& table, uint32_t localHash, const uint16_t* remoteIds,
                                     std::size_t n)
        {
            RoomSummary s;
            s.remotes = static_cast<unsigned>(n);
            for (std::size_t i = 0; i < n; ++i)
            {
                switch (StatusOf(table, remoteIds[i], localHash))
                {
                case PeerStatus::SameBuild: ++s.sameBuild; break;
                case PeerStatus::OtherBuild: ++s.otherBuild; break;
                default: break;
                }
            }
            return s;
        }

        // Caption for the lobby's left-column readout button. Short on purpose:
        // the button is 240 px wide and centres its caption, so anything much
        // past ~28 characters runs off the screen edge (lobby_ui.cpp). The
        // local player is counted as an OpenShim player.
        inline void FormatRoomCaption(const RoomSummary& s, char* out, std::size_t cap)
        {
            if (!out || cap == 0)
                return;
            const unsigned total = s.remotes + 1;
            const unsigned withShim = 1 + s.sameBuild + s.otherBuild;
            if (s.remotes == 0)
                std::snprintf(out, cap, "OpenShim: only you");
            else if (s.otherBuild == 0)
                std::snprintf(out, cap, "OpenShim: %u of %u", withShim, total);
            else
                std::snprintf(out, cap, "OpenShim: %u of %u (%u differ)", withShim, total, s.otherBuild);
        }

        // One tooltip line per player: "<name>: <status>". Names are clipped
        // to keep a 16-player room inside the buffer; a full buffer ends the
        // list with "..." rather than a cut line.
        struct RoomTooltipEntry
        {
            const char* name = nullptr;
            PeerStatus status = PeerStatus::Unknown;
        };

        inline const char* StatusText(PeerStatus status)
        {
            switch (status)
            {
            case PeerStatus::SameBuild: return "OpenShim, same build";
            case PeerStatus::OtherBuild: return "OpenShim, other build";
            default: return "no OpenShim seen";
            }
        }

        inline void FormatRoomTooltip(const RoomTooltipEntry* entries, std::size_t n, char* out, std::size_t cap)
        {
            if (!out || cap == 0)
                return;
            out[0] = '\0';
            std::size_t used = 0;
            for (std::size_t i = 0; i < n; ++i)
            {
                char line[96] = {};
                const char* name = entries[i].name && entries[i].name[0] ? entries[i].name : "?";
                std::snprintf(line, sizeof(line), "%s%.24s: %s", i ? "\n" : "", name, StatusText(entries[i].status));
                const std::size_t len = std::strlen(line);
                if (used + len + 4 >= cap)
                {
                    if (used + 4 < cap)
                        std::snprintf(out + used, cap - used, "\n...");
                    return;
                }
                std::memcpy(out + used, line, len + 1);
                used += len;
            }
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

            // The announced content changed: the next Tick in a network game
            // opens a new window and sends at once.
            void Restart() { m_lastCount = -1; m_active = false; }

        private:
            int m_lastCount = -1;
            uint64_t m_windowStart = 0;
            uint64_t m_lastSend = 0;
            bool m_active = false;
            bool m_sentInWindow = false;
        };
    }
}
