#include "os_version_handshake_policy.h"

#include <cstdio>

namespace
{
    using namespace BZROpenShim::OsVersionHandshake;

    int g_failures = 0;
    void check(bool ok, const char* text)
    {
        if (!ok)
        {
            std::fprintf(stderr, "FAIL: %s\n", text);
            ++g_failures;
        }
    }

    Announcement Ann(uint32_t hash, uint8_t flags = 0)
    {
        Announcement a;
        a.versionHash = hash;
        a.flags = flags;
        return a;
    }
}

int main()
{
    const uint32_t mine = HashVersionString("2.2.301 + BZR Open Shim 1.2.3.4");
    const uint32_t other = HashVersionString("2.2.301 + BZR Open Shim 1.2.3.5");
    check(mine != other, "different version strings hash differently");
    check(mine == HashVersionString("2.2.301 + BZR Open Shim 1.2.3.4"), "hash is deterministic");
    check(HashVersionString(nullptr) == HashVersionString(""), "null hashes like the empty string");

    {
        // Round trip and malformed input.
        uint8_t pkt[kPacketLen] = {};
        EncodePacket(0xA1B2C3D4u, kFlagHostLiftsGates, pkt);
        check(pkt[0] == 'O' && pkt[1] == 'V', "tag bytes");
        uint16_t tag = static_cast<uint16_t>(pkt[0] | (pkt[1] << 8));
        check(tag == kTag, "tag reads little-endian as kTag");
        Announcement a;
        check(DecodePacket(pkt, kPacketLen, a), "well-formed packet decodes");
        check(a.versionHash == 0xA1B2C3D4u && a.flags == kFlagHostLiftsGates, "fields round-trip");
        check(!DecodePacket(pkt, kPacketLen - 1, a), "short packet rejected");
        check(!DecodePacket(pkt, kPacketLen + 1, a), "long packet rejected");
        check(!DecodePacket(nullptr, kPacketLen, a), "null rejected");
        uint8_t bad[kPacketLen] = {};
        EncodePacket(1, 0, bad);
        bad[2] = 2;
        check(!DecodePacket(bad, kPacketLen, a), "unknown proto rejected");
        EncodePacket(1, 0, bad);
        bad[1] = 'X';
        check(!DecodePacket(bad, kPacketLen, a), "wrong tag rejected");
        check(DecodePacket(pkt, kPacketLen, a) && !a.hasMods, "8-byte packet has no mods field");
    }

    {
        // Trailing match-modifier field.
        uint8_t pkt[kPacketLenWithMods] = {};
        EncodePacketWithMods(0x11223344u, kFlagHostLiftsGates, true, 50000, 117, pkt);
        Announcement a;
        check(DecodePacket(pkt, kPacketLenWithMods, a), "13-byte packet decodes");
        check(a.versionHash == 0x11223344u && a.flags == kFlagHostLiftsGates, "base fields with mods");
        check(a.hasMods && (a.modsFlags & kModsActive) && a.modsScrap == 50000 && a.modsDamage == 117,
              "mods fields round-trip");
        uint8_t longer[kPacketLenWithMods + 2] = {};
        for (unsigned i = 0; i < kPacketLenWithMods; ++i)
            longer[i] = pkt[i];
        check(DecodePacket(longer, sizeof(longer), a) && a.hasMods && !a.hasCompanion,
              "longer packet without a whole companion field: extra bytes ignored");
        check(!DecodePacket(pkt, kPacketLenWithMods - 1, a), "truncated mods field rejected");
        EncodePacketWithMods(1, 0, false, 200, 117, pkt);
        check(DecodePacket(pkt, kPacketLenWithMods, a) && a.hasMods && !(a.modsFlags & kModsActive),
              "inactive flag round-trips");
        // A pre-field 8-byte decode of the same buffer still reads the base.
        check(DecodePacket(pkt, kPacketLen, a) && !a.hasMods && a.versionHash == 1, "base prefix decodes alone");
    }

    {
        // Trailing companion (EXU) field.
        uint8_t pkt[kPacketLenWithCompanion] = {};
        EncodePacketWithCompanion(0x11223344u, kFlagHostLiftsGates, true, 500, 300, 0xCAFEF00Du, pkt);
        Announcement a;
        check(DecodePacket(pkt, kPacketLenWithCompanion, a), "17-byte packet decodes");
        check(a.versionHash == 0x11223344u && a.flags == kFlagHostLiftsGates, "base fields with companion");
        check(a.hasMods && (a.modsFlags & kModsActive) && a.modsScrap == 500 && a.modsDamage == 300,
              "mods fields with companion");
        check(a.hasCompanion && a.companionHash == 0xCAFEF00Du, "companion field round-trips");
        check(pkt[13] == 0x0D && pkt[16] == 0xCA, "companion hash is little-endian");
        // What a build with only the mods field sees: the first 13 bytes.
        check(DecodePacket(pkt, kPacketLenWithMods, a) && a.hasMods && !a.hasCompanion && a.companionHash == 0,
              "13-byte prefix of the 17-byte message decodes without the companion field");
        check(DecodePacket(pkt, kPacketLen, a) && !a.hasMods && !a.hasCompanion && a.versionHash == 0x11223344u,
              "8-byte prefix of the 17-byte message decodes");
        uint8_t longer[kPacketLenWithCompanion + 3] = {};
        for (unsigned i = 0; i < kPacketLenWithCompanion; ++i)
            longer[i] = pkt[i];
        check(DecodePacket(longer, sizeof(longer), a) && a.hasCompanion && a.companionHash == 0xCAFEF00Du,
              "longer packet: bytes after the companion field ignored");
        EncodePacketWithCompanion(1, 0, false, 200, 117, 0, pkt);
        check(DecodePacket(pkt, kPacketLenWithCompanion, a) && a.hasCompanion && a.companionHash == 0,
              "no companion registered announces 0");
    }

    {
        // Companion match.
        const uint32_t exu = HashVersionString("1.3.6");
        const uint32_t exuOther = HashVersionString("1.3.7");
        auto Comp = [](uint32_t hash, bool field, uint32_t companion) {
            Announcement a;
            a.versionHash = hash;
            a.hasMods = field;
            a.hasCompanion = field;
            a.companionHash = companion;
            return a;
        };
        PeerTable t;
        const uint16_t ids[] = { 2, 3 };
        CompanionMatch c = t.EvaluateCompanion(true, exu, ids, 2);
        check(c.peers == 2 && c.matched == 0 && !c.all, "companion: nobody announced");
        t.Record(2, Comp(mine, true, exu));
        t.Record(3, Ann(mine));
        c = t.EvaluateCompanion(true, exu, ids, 2);
        check(c.matched == 1 && !c.all, "companion: a peer with no field does not match");
        t.Record(3, Comp(mine, true, 0));
        c = t.EvaluateCompanion(true, exu, ids, 2);
        check(c.matched == 1 && !c.all, "companion: a peer that registered none does not match");
        t.Record(3, Comp(mine, true, exuOther));
        c = t.EvaluateCompanion(true, exu, ids, 2);
        check(c.matched == 1 && !c.all, "companion: other companion version");
        MatchResult r = t.Evaluate(true, mine, ids, 2, 0);
        check(r.all, "same OpenShim, other companion: the OpenShim match still holds");
        t.Record(3, Comp(mine, true, exu));
        c = t.EvaluateCompanion(true, exu, ids, 2);
        check(c.matched == 2 && c.all, "companion: every peer matches");
        t.Record(3, Comp(other, true, exu));
        c = t.EvaluateCompanion(true, exu, ids, 2);
        r = t.Evaluate(true, mine, ids, 2, 0);
        check(c.all && !r.all, "companion match is independent of the OpenShim build");
        c = t.EvaluateCompanion(false, exu, ids, 2);
        check(!c.all, "companion: not a network game");
        c = t.EvaluateCompanion(true, exu, ids, 0);
        check(!c.all, "companion: no remote players");
        c = t.EvaluateCompanion(true, 0, ids, 2);
        check(!c.all && c.matched == 0, "companion: none registered here never matches");
        t.Record(2, Comp(mine, true, 0));
        t.Record(3, Comp(mine, true, 0));
        c = t.EvaluateCompanion(true, 0, ids, 2);
        check(!c.all, "companion: nobody registered one is not a match");
        const uint16_t three[] = { 2, 3, 4 };
        t.Record(2, Comp(mine, true, exu));
        t.Record(3, Comp(mine, true, exu));
        c = t.EvaluateCompanion(true, exu, three, 3);
        check(c.matched == 2 && !c.all, "companion: silent newcomer breaks the match");
    }

    {
        // Match-modifier agreement.
        auto Mods = [](uint32_t hash, bool active, uint16_t s, uint16_t d) {
            Announcement a;
            a.versionHash = hash;
            a.hasMods = true;
            a.modsFlags = active ? kModsActive : 0;
            a.modsScrap = s;
            a.modsDamage = d;
            return a;
        };
        PeerTable t;
        const uint16_t ids[] = { 2, 3 };
        ModsAgreement m = t.EvaluateMods(false, mine, ids, 2, 500, 300);
        check(!m.all && m.reason == ModsReason::NotNetGame, "not a network game");
        m = t.EvaluateMods(true, mine, ids, 0, 500, 300);
        check(!m.all && m.reason == ModsReason::NoPeers, "no remote players");
        m = t.EvaluateMods(true, mine, ids, 2, 500, 300);
        check(!m.all && m.reason == ModsReason::NoAnnouncement && m.peer == 2, "nobody announced");
        t.Record(2, Mods(mine, true, 500, 300));
        t.Record(3, Mods(other, true, 500, 300));
        m = t.EvaluateMods(true, mine, ids, 2, 500, 300);
        check(!m.all && m.reason == ModsReason::OtherBuild && m.peer == 3, "other build");
        t.Record(3, Ann(mine));
        m = t.EvaluateMods(true, mine, ids, 2, 500, 300);
        check(!m.all && m.reason == ModsReason::NoModsField && m.peer == 3, "same build string, no field");
        t.Record(3, Mods(mine, false, 200, 117));
        m = t.EvaluateMods(true, mine, ids, 2, 500, 300);
        check(!m.all && m.reason == ModsReason::Inactive && m.peer == 3, "stood down on the peer");
        t.Record(3, Mods(mine, true, 200, 117));
        m = t.EvaluateMods(true, mine, ids, 2, 500, 300);
        check(!m.all && m.reason == ModsReason::OtherValues && m.peer == 3, "different values (missed lobby read)");
        t.Record(3, Mods(mine, true, 500, 300));
        m = t.EvaluateMods(true, mine, ids, 2, 500, 300);
        check(m.all && m.reason == ModsReason::Agree && m.peer == 0, "every peer confirmed");
        const uint16_t three[] = { 2, 3, 4 };
        m = t.EvaluateMods(true, mine, three, 3, 500, 300);
        check(!m.all && m.reason == ModsReason::NoAnnouncement && m.peer == 4, "silent newcomer breaks agreement");
        check(ModsReasonText(ModsReason::Inactive)[0] != '\0', "reason text");
    }

    {
        // Content change restarts the resend window.
        ResendSchedule s;
        check(s.Tick(1, 0), "first send");
        for (uint64_t t = 100; t <= 40000; t += 100)
            s.Tick(1, t);
        check(!s.Tick(1, 41000), "window over");
        s.Restart();
        check(s.Tick(1, 41100), "restart sends at once");
        check(!s.Tick(-1, 41200), "outside a game: nothing");
    }

    {
        // Match / mismatch.
        PeerTable t;
        const uint16_t ids[] = { 2, 3 };
        MatchResult r = t.Evaluate(true, mine, ids, 2, 0);
        check(r.peers == 2 && r.matched == 0 && !r.all, "nobody announced: no match");
        t.Record(2, Ann(mine));
        r = t.Evaluate(true, mine, ids, 2, 0);
        check(r.matched == 1 && !r.all, "one of two announced: no match");
        t.Record(3, Ann(other));
        r = t.Evaluate(true, mine, ids, 2, 0);
        check(r.matched == 1 && !r.all, "different version: no match");
        t.Record(3, Ann(mine));
        r = t.Evaluate(true, mine, ids, 2, 0);
        check(r.matched == 2 && r.all, "all same version: match");
        check(t.Count() == 2, "re-announcing updates in place");
        r = t.Evaluate(false, mine, ids, 2, 0);
        check(!r.all, "not a network game: no match");
        r = t.Evaluate(true, mine, ids, 0, 0);
        check(!r.all, "no remote players: no match");

        // A stock player joins: no announcement, so the match drops.
        const uint16_t three[] = { 2, 3, 4 };
        r = t.Evaluate(true, mine, three, 3, 0);
        check(r.matched == 2 && !r.all, "stock joiner breaks the match");

        // Player leaves: entry dropped; a different player reusing the id
        // later must announce again.
        const uint16_t one[] = { 2 };
        t.RetainOnly(one, 1);
        check(t.Count() == 1 && t.Find(3) == nullptr && t.Find(2) != nullptr, "leaver's entry dropped");
        r = t.Evaluate(true, mine, one, 1, 0);
        check(r.all, "remaining peer still matches");
        r = t.Evaluate(true, mine, ids, 2, 0);
        check(!r.all, "rejoin under the old id needs a new announcement");
    }

    {
        // Table capacity.
        PeerTable t;
        for (uint16_t i = 1; i <= kMaxPeers; ++i)
            check(t.Record(i, Ann(mine)), "fills up to capacity");
        check(!t.Record(static_cast<uint16_t>(kMaxPeers + 1), Ann(mine)), "full table refuses a new id");
        check(t.Record(1, Ann(other)), "full table still updates a known id");
    }

    {
        // Host flag: only the host's flag counts.
        PeerTable t;
        const uint16_t ids[] = { 5, 6 };
        t.Record(5, Ann(mine, kFlagHostLiftsGates));
        t.Record(6, Ann(mine));
        MatchResult r = t.Evaluate(true, mine, ids, 2, 5);
        check(r.all && r.hostLift, "host announced lift");
        r = t.Evaluate(true, mine, ids, 2, 6);
        check(!r.hostLift, "a non-host's flag is ignored");
        r = t.Evaluate(true, mine, ids, 2, 0);
        check(!r.hostLift, "when we host, remote flags are ignored");

        check(GateLiftActive(true, false, false, true), "client follows the host flag");
        check(!GateLiftActive(true, false, true, false), "client's own ini does not lift");
        check(GateLiftActive(true, true, true, false), "host uses its own ini");
        check(!GateLiftActive(true, true, false, true), "host ignores announced flags");
        check(!GateLiftActive(false, true, true, true), "no lift without a full match");
        check(LocalFlags(true, true) == kFlagHostLiftsGates, "host with ini sets the flag");
        check(LocalFlags(false, true) == 0, "client never sets the flag");
        check(LocalFlags(true, false) == 0, "host without ini clears the flag");
    }

    {
        // NetPingDivisor selection.
        check(AutoPingDivisor(false, true, true) == kAutoPingDivisor, "absent key, host, all matched: 6");
        check(AutoPingDivisor(false, true, false) == 0, "absent key, mismatch: leave stock");
        check(AutoPingDivisor(false, false, true) == 0, "absent key, client: leave stock");
        check(AutoPingDivisor(true, true, true) == 0, "explicit key: never automatic");
    }

    {
        // Resend schedule: every 2 s for 30 s after a count change.
        ResendSchedule s;
        check(!s.Tick(-1, 0), "no send outside a network game");
        check(s.Tick(1, 1000), "send at session start");
        check(!s.Tick(1, 2000), "not again within 2 s");
        check(s.Tick(1, 3000), "again after 2 s");
        int sends = 2;
        for (uint64_t t = 3100; t <= 40000; t += 100)
            sends += s.Tick(1, t) ? 1 : 0;
        check(sends >= 15 && sends <= 16, "about 15 sends in the 30 s window");
        check(!s.Tick(1, 60000), "silent after the window");
        check(s.Tick(2, 61000), "player count change restarts the window");
        check(!s.Tick(-1, 62000), "leaving the game stops");
        check(s.Tick(2, 63000), "rejoining sends again");
    }

    if (g_failures == 0)
        std::printf("os_version_handshake_policy_tests: all passed\n");
    return g_failures == 0 ? 0 : 1;
}
