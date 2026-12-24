#include "modern_rts_ai_policy.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace P = BZROpenShim::ModernRtsAiPolicy;

namespace
{
    int g_failures = 0;

    void Check(bool cond, const char* msg)
    {
        if (!cond)
        {
            std::fprintf(stderr, "FAIL: %s\n", msg);
            ++g_failures;
        }
    }

    void TestAttackMoveTable()
    {
        P::AttackMoveTable table;
        Check(table.Count() == 0, "empty attack-move table");
        table.Mark(0x101, 10.0f);
        table.Mark(0x102, 12.0f);
        Check(table.IsActive(0x101), "0x101 active");
        Check(table.IsActive(0x102), "0x102 active");
        Check(!table.IsActive(0x103), "0x103 inactive");
        Check(table.Count() == 2, "count == 2");

        Check(table.Clear(0x101), "clear 0x101 returns true");
        Check(!table.IsActive(0x101), "0x101 cleared");
        Check(table.Count() == 1, "count == 1 after clear");

        // Stale pruning
        table.PruneStale(300.0f, 180.0f);
        Check(!table.IsActive(0x102), "0x102 pruned after maxAge");
        Check(table.Count() == 0, "count == 0 after prune");

        char buf[64] = {};
        Check(P::FormatAttackMoveLabel(false, "Queue", "Attack-Move", buf, sizeof(buf)), "format plain");
        Check(std::strcmp(buf, "Attack-Move") == 0, "plain label exact");
        Check(P::FormatAttackMoveLabel(true, "Queue", "Attack-Move", buf, sizeof(buf)), "format queued");
        Check(std::strcmp(buf, "Queue Attack-Move") == 0, "queued label exact");
    }

    void TestSquadFormationsAndGroupMove()
    {
        // Wedge places alternating left/right behind leader for 6+ units (no conga line).
        float x0 = 0.0f, z0 = 0.0f, x1 = 0.0f, z1 = 0.0f, x5 = 0.0f, z5 = 0.0f;
        P::ComputeFormationOffset(P::FormationKind::Wedge, 0, 6, 20.0f, x0, z0);
        P::ComputeFormationOffset(P::FormationKind::Wedge, 1, 6, 20.0f, x1, z1);
        P::ComputeFormationOffset(P::FormationKind::Wedge, 5, 6, 20.0f, x5, z5);
        Check(x0 < 0.0f && x1 > 0.0f, "wedge alternates left and right");
        Check(std::fabs(x5) > 10.0f && z5 < z0, "wedge fans out 6th unit instead of x=0 conga line");

        // Line abreast keeps distinct X positions for 6 units.
        float lx0 = 0.0f, lz0 = 0.0f, lx5 = 0.0f, lz5 = 0.0f;
        P::ComputeFormationOffset(P::FormationKind::Line, 0, 6, 20.0f, lx0, lz0);
        P::ComputeFormationOffset(P::FormationKind::Line, 5, 6, 20.0f, lx5, lz5);
        Check(lx0 < 0.0f && lx5 > 0.0f && std::fabs(lz0 - lz5) < 1e-4f, "line spreads across X at equal Z");

        // Group move world offset rotates with travel vector (+X travel -> right is -Z).
        float dx0 = 0.0f, dz0 = 0.0f, dx1 = 0.0f, dz1 = 0.0f;
        P::ComputeGroupMoveWorldOffset(P::FormationKind::Line, 0, 2, 20.0f, 100.0f, 0.0f, dx0, dz0);
        P::ComputeGroupMoveWorldOffset(P::FormationKind::Line, 1, 2, 20.0f, 100.0f, 0.0f, dx1, dz1);
        Check(std::fabs(dz0 - dz1) > 15.0f, "line group move traveling +X spreads along Z");
    }

    void TestSquadCombatArcAndFocusFire()
    {
        // Attack arc for 6 units spreads symmetrically around -Z instead of stacking at x=0.
        float ax0 = 0.0f, az0 = 0.0f, ax5 = 0.0f, az5 = 0.0f;
        P::ComputeAttackArcOffset(0, 6, 32.0f, ax0, az0);
        P::ComputeAttackArcOffset(5, 6, 32.0f, ax5, az5);
        Check(ax0 < -20.0f && ax5 > 20.0f, "attack arc fans 6 units wide");
        Check(std::fabs(ax0 + ax5) < 1e-3f, "attack arc symmetric");

        // Focus fire prefers enemy already targeted by squadmates over slightly closer lone target.
        const float loneClose = P::ComputeFocusFireScore(60.0f * 60.0f, 1.0f, 0, false);
        const float squadTarget = P::ComputeFocusFireScore(80.0f * 80.0f, 0.5f, 2, false);
        Check(squadTarget < loneClose, "focus fire prefers squad-targeted wounded enemy");

        // Flank strafe returns valid unit direction and flips with phase.
        const float d0 = P::ComputeFlankStrafeDirection(0x12345u, 0);
        const float d1 = P::ComputeFlankStrafeDirection(0x12345u, 1);
        Check((d0 == 1.0f || d0 == -1.0f) && d0 == -d1, "flank strafe flips cleanly across phases");
    }

    void TestScavengerThreatAndStuckEscape()
    {
        P::DangerZoneTable dz;
        dz.Record(1, 200.0f, 300.0f, 100.0f, 10.0f, 50.0f);
        Check(dz.IsPointInDanger(1, 240.0f, 320.0f, 20.0f), "point inside danger zone detected");
        Check(!dz.IsPointInDanger(2, 240.0f, 320.0f, 20.0f), "danger zone scoped to team");
        Check(!dz.IsPointInDanger(1, 240.0f, 320.0f, 65.0f), "danger zone expires after TTL");

        P::ScrapBlacklistTable bl;
        bl.Blacklist(0xA1u, 0x51u, 10.0f, 45.0f);
        Check(bl.IsBlacklisted(0xA1u, 0x51u, 20.0f), "blacklisted scrap active");
        Check(!bl.IsBlacklisted(0xA1u, 0x51u, 60.0f), "blacklisted scrap expires");

        P::ProactiveRetreatLimiter pr;
        Check(pr.TryRetreat(0xA1u, 10.0f), "first proactive retreat allowed");
        Check(!pr.TryRetreat(0xA1u, 40.0f) && !pr.TryRetreat(0xA1u, 129.0f), "no second retreat in the cooldown");
        Check(pr.TryRetreat(0xA2u, 40.0f), "other scavengers have their own cooldown");
        Check(pr.TryRetreat(0xA1u, 130.0f), "allowed again after the cooldown");
        Check(pr.TryRetreat(0xA1u, 5.0f), "clock going back (loaded save) does not block");
        Check(!pr.TryRetreat(0u, 5.0f), "no handle, no retreat");
        for (uint32_t h = 1; h <= 100; ++h)
            pr.TryRetreat(0x1000u + h, 200.0f + static_cast<float>(h));
        Check(!pr.TryRetreat(0x1000u + 100u, 301.0f), "a full table still keeps the newest");
        pr.Clear();
        Check(pr.TryRetreat(0x1000u + 100u, 301.0f), "clear forgets");

        P::StuckEscapeTracker st;
        const auto e1 = st.ComputeEscape(0x55, 0x99, 10.0f);
        Check(e1.episodeCount == 1 && std::fabs(e1.steer) > 0.5f && !e1.abandonScrap,
              "first stuck episode steers+strafes without abandoning scrap");

        // Second episode >0.6s later on same scrap flips side, escalates steering, and abandons scrap.
        const auto e2 = st.ComputeEscape(0x55, 0x99, 13.0f);
        Check(e2.episodeCount == 2 && (e2.steer * e1.steer < 0.0f) && e2.abandonScrap,
              "second stuck episode on same scrap flips direction and abandons scrap");
    }
} // namespace

int main()
{
    TestAttackMoveTable();
    TestSquadFormationsAndGroupMove();
    TestSquadCombatArcAndFocusFire();
    TestScavengerThreatAndStuckEscape();
    if (g_failures > 0)
    {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("modern_rts_ai_tests: all passed\n");
    return 0;
}
