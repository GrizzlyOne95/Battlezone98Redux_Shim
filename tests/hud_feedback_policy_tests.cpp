#include "hud_feedback_policy.h"
#include "test_check.h"
#include <limits>

using namespace BZROpenShim::HudFeedback;
using OpenShimTest::Check;

int main()
{
    Check(ParseStyle("cRoSsDoT") == Style::CrossDot && ParseStyle("invalid") == Style::Stock,
          "style tokens are case-insensitive and unknown values preserve stock");
    Check(ParseColor("Amber") == 0xFFFFC040u && ParseColor("invalid") == 0xFFFFFFFFu,
          "color presets keep ARGB order and unknown values use white");
    Settings settings;
    Check(!settings.NeedsDraw(), "shipped defaults install no draw adapter");
    const Rect pane{100, 50, 900, 650, 0};
    auto plan = MakeDrawPlan(settings, 500, 350, 1, 1, pane, true, 0);
    Check(plan.count == 0 && !plan.replacesStock, "default keeps stock artwork even over a target");

    settings.style = Style::CrossDot;
    settings.outline = true;
    settings.color = ParseColor("Cyan");
    settings.opacity = 75;
    for (float scale : {0.5f, 1.0f, 2.0f, 4.0f})
    {
        plan = MakeDrawPlan(settings, 500, 350, scale, scale, pane, false, 0);
        Check(plan.count == 10 && plan.replacesStock, "cross/dot and outlines produce fixed bounded geometry");
        Check((plan.rects[1].color & 0xFFFFFFu) == 0x40FFFFu, "tint is not red/blue swapped");
        Check((plan.rects[1].color >> 24) == 191, "opacity applies to reticle vertices");
    }
    settings.reactive = true;
    const auto idle = MakeDrawPlan(settings, 500, 350, 1, 1, pane, false, 0);
    const auto contact = MakeDrawPlan(settings, 500, 350, 1, 1, pane, true, 0);
    Check(contact.count == idle.count + 4, "contact adds only the optional bracket pair");
    Check(contact.rects[1].right > idle.rects[1].right, "contact contracts the cross's center gap");
    settings.style = Style::Stock;
    plan = MakeDrawPlan(settings, 500, 350, 1, 1, pane, true, 1);
    Check(plan.count > 0 && !plan.replacesStock, "contact/hit feedback can overlay stock art");

    settings.style = Style::CrossDot;
    for (const auto& point : {std::array<int, 2>{100, 50}, {899, 649}, {500, 350}})
    {
        plan = MakeDrawPlan(settings, point[0], point[1], 8, 8, pane, true, 1);
        Check(plan.count <= plan.rects.size(), "combined reticle/feedback fits bounded storage");
        for (size_t i = 0; i < plan.count; ++i)
        {
            const auto& r = plan.rects[i];
            Check(r.left >= pane.left && r.top >= pane.top && r.right < pane.right && r.bottom < pane.bottom,
                  "all geometry including outlines stays in the current pane");
            Check(r.left <= r.right && r.top <= r.bottom, "clipped rectangles remain nonempty");
        }
    }
    for (float bad : {0.0f, -1.0f, 9.0f, std::numeric_limits<float>::quiet_NaN(),
                      std::numeric_limits<float>::infinity()})
        Check(MakeDrawPlan(settings, 500, 350, bad, 1, pane, true, 1).count == 0,
              "invalid scales stand down");
    Check(!MakeDrawPlan(settings, 99, 350, 1, 1, pane, true, 1).replacesStock,
          "off-pane aim points preserve the stock draw");
    Check(MakeDrawPlan(settings, 500, 350, 1, 1, {0, 0, 0, 0, 0}, true, 1).count == 0,
          "stale/empty pane stands down");

    DamageSample hit{1, 2, 1.0f, 0.8f, true, true, true, true};
    Check(ConfirmsHit(hit), "positive weapon damage by the local player confirms");
    auto sample = hit; sample.after = -0.1f;
    Check(ConfirmsHit(sample), "lethal health loss confirms without guessing a kill event");
    sample = hit; sample.after = sample.before;
    Check(!ConfirmsHit(sample), "immune/zero-damage contact does not confirm");
    sample.after = 1.1f;
    Check(!ConfirmsHit(sample), "healing does not confirm");
    sample = hit; sample.before = 0;
    Check(!ConfirmsHit(sample), "damage to an already depleted object does not confirm");
    sample = hit; sample.sameLifetime = false;
    Check(!ConfirmsHit(sample), "despawn/reused object identity is not proof of a hit");
    sample = hit; sample.localAttacker = false;
    Check(!ConfirmsHit(sample), "AI/other player damage does not confirm");
    sample = hit; sample.weaponSource = false;
    Check(!ConfirmsHit(sample), "collision/environmental damage does not confirm");
    sample = hit; sample.singlePlayer = false;
    Check(ConfirmsHit(sample), "online hits are confirmed too");
    sample = hit; sample.victim = sample.attacker;
    Check(!ConfirmsHit(sample), "self damage does not confirm");
    sample = hit; sample.after = std::numeric_limits<float>::quiet_NaN();
    Check(!ConfirmsHit(sample), "invalid health data does not confirm");

    Pulse pulse;
    settings = {};
    settings.hitColor = ParseColor("Amber");
    settings.hitOpacity = 75;
    settings.hitSizePercent = 150;
    const auto hitOnly = MakeDrawPlan(settings, 500, 350, 2, 2, pane, false, 1);
    settings.opacity = 25;
    settings.sizePercent = 75;
    const auto resizedReticle = MakeDrawPlan(settings, 500, 350, 2, 2, pane, false, 1);
    Check(hitOnly.count == 16 && resizedReticle.count == hitOnly.count, "hit-only preview uses bounded geometry");
    for (size_t i = 0; i < hitOnly.count; ++i)
    {
        const auto& a = hitOnly.rects[i]; const auto& b = resizedReticle.rects[i];
        Check(a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom && a.color == b.color,
              "hit size/opacity stay independent of reticle size/opacity");
        Check(a.color == 0xBFFFC040u, "hit tint and opacity use their independent native ARGB values");
    }
    settings.style = Style::CrossDot; settings.reactive = true; settings.outline = true;
    size_t previewCount = 0;
    for (int i = 0; i < 3; ++i)
        previewCount += MakeDrawPlan(settings, 820 + i * 150, 550, 2, 2,
                                    {750, 490, 1200, 620, 0}, i != 0, i == 2 ? 1.0f : 0.0f,
                                    i == 1 ? Relation::Enemy : i == 2 ? Relation::Friend : Relation::None).count;
    Check(previewCount <= 96, "all three UI samples fit their owned quad pool");
    Check(pulse.Strength(100, 120) == 0, "no initial hit pulse");
    pulse.Start(100);
    Check(pulse.Strength(100, 120) == 1 && pulse.Strength(160, 120) == 1, "hold first half of duration");
    Check(pulse.Strength(190, 120) == 0.5f && pulse.Strength(220, 120) == 0, "fade to zero on deadline");
    pulse.Start(210);
    Check(pulse.Strength(220, 120) == 1, "rapid successive hits refresh one pulse");
    Check(pulse.Strength(209, 120) == 0, "backward clock does not revive stale feedback");
    pulse.Reset();
    Check(pulse.Strength(220, 120) == 0, "mission reset removes feedback");
    // Team tint: only reactive contact changes color; neutral/unclassified keep it.
    {
        Settings tint; tint.style = Style::Cross; tint.reactive = true; tint.color = 0xFFFFFFFFu;
        const auto rgb = [&](bool contact, Relation relation) {
            return MakeDrawPlan(tint, 500, 350, 1, 1, pane, contact, 0, relation).rects[0].color & 0xFFFFFFu;
        };
        Check(rgb(true, Relation::Enemy) == (kEnemyColor & 0xFFFFFFu), "enemy contact tints red");
        Check(rgb(true, Relation::Friend) == (kFriendColor & 0xFFFFFFu), "friendly contact tints green");
        Check(rgb(true, Relation::Neutral) == 0xFFFFFFu && rgb(true, Relation::None) == 0xFFFFFFu,
              "neutral and unclassified contacts keep the configured color");
        Check(rgb(false, Relation::Enemy) == 0xFFFFFFu, "no contact means no tint");
        tint.reactive = false;
        Check(rgb(true, Relation::Enemy) == 0xFFFFFFu, "tint requires ReactiveReticle");
        tint.style = Style::Stock; tint.reactive = true;
        const auto stockContact = MakeDrawPlan(tint, 500, 350, 1, 1, pane, true, 0, Relation::Friend);
        Check(stockContact.count == 2 && !stockContact.replacesStock &&
              (stockContact.rects[0].color & 0xFFFFFFu) == (kFriendColor & 0xFFFFFFu),
              "stock sprite stays; only brackets take the tint");
    }
    // Hit pulse: the kick pops the ticks outward, then they settle.
    {
        Pulse kick;
        kick.Start(1000, 7);
        Check(kick.Kick(1000, 200) == 1 && std::abs(kick.Kick(1045, 200) - 0.25f) < 1e-4f && kick.Kick(1090, 200) == 0 &&
              kick.Kick(999, 200) == 0, "kick eases from impact to zero by 45 percent");
        Settings marker; marker.hits = true;
        const auto settled = MakeDrawPlan(marker, 500, 350, 1, 1, pane, false, 1, Relation::None, 0, 1);
        const auto popped = MakeDrawPlan(marker, 500, 350, 1, 1, pane, false, 1, Relation::None, 1, 1);
        Check(settled.count == 16 && popped.count == 16, "the kick does not add geometry");
        Check(popped.rects[0].left < settled.rects[0].left, "the kick pushes ticks outward");
        Check(popped.rects[0].right - popped.rects[0].left > settled.rects[0].right - settled.rects[0].left,
              "the kick thickens ticks");
        const auto bad = MakeDrawPlan(marker, 500, 350, 1, 1, pane, false, 1, Relation::None,
                                      std::numeric_limits<float>::quiet_NaN(), 1);
        Check(bad.count == 16 && bad.rects[0].left == settled.rects[0].left, "non-finite kick is ignored");
        // Distinct victims scale the marker; repeat hits on one target do not.
        kick.Start(1010, 7);
        Check(kick.Targets(1010, 200) == 1, "repeat hits on one victim count once");
        kick.Start(1020, 8); kick.Start(1030, 9);
        Check(kick.Targets(1030, 200) == 3, "distinct victims are counted");
        Check(kick.Targets(1215, 200) == 2, "victims expire with the duration");
        Check(kick.Targets(1300, 200) == 0, "no pulse means no targets");
        const auto three = MakeDrawPlan(marker, 500, 350, 1, 1, pane, false, 1, Relation::None, 1, 3);
        Check(three.count == 24 && three.rects[0].left < popped.rects[0].left, "more targets: longer, larger ticks");
        Check(MakeDrawPlan(marker, 500, 350, 1, 1, pane, false, 1, Relation::None, 1, 99).count == 28,
              "target scaling caps at four");
        Pulse plain; plain.Start(100);
        Check(plain.Targets(100, 120) == 1, "a pulse without victim handles still counts one target");
        Settings worst; worst.style = Style::CrossDot; worst.reactive = true; worst.outline = true;
        worst.hits = true; worst.sizePercent = 200; worst.hitSizePercent = 200; worst.thickness = 3;
        const auto big = MakeDrawPlan(worst, 500, 350, 8, 8, pane, true, 1, Relation::Enemy, 1, 4);
        Check(big.count <= 96, "worst-case tinted, kicked, four-target plan fits storage");
    }
    {
        // Stock reticle ghost pulse.
        Check(GhostDurationMs(120) == 240 && GhostDurationMs(10) == 200 && GhostDurationMs(900) == 600,
              "ripple duration is bounded and outlives the tick marker");
        Pulse ghost; ghost.Start(1000);
        Check(ghost.Progress(999, 240) < 0 && ghost.Progress(1240, 240) < 0, "idle outside the window");
        Check(std::abs(ghost.Progress(1120, 240) - 0.5f) < 1e-4f, "progress is linear in time");
        Check(MakeGhostPlan(-1, 0, 1, 0xFFFFFF, 100).count == 0, "idle pulse draws nothing");
        Check(MakeGhostPlan(std::numeric_limits<float>::quiet_NaN(), 0, 1, 0xFFFFFF, 100).count == 0,
              "non-finite progress draws nothing");
        const auto early = MakeGhostPlan(0.1f, 1, 1, 0xFFFFFF, 100);
        const auto late = MakeGhostPlan(0.8f, 0, 1, 0xFFFFFF, 100);
        Check(early.count == 1 && late.count == 1, "one target makes one ring");
        Check(late.rings[0].scale > early.rings[0].scale, "the ring travels outward");
        Check((late.rings[0].argb >> 24) < (early.rings[0].argb >> 24), "the ring fades as it travels");
        Check((early.rings[0].argb & 0xFFFFFFu) == 0xFFFFFFu, "rings keep the art's own colors under white");
        Check(early.baseScale > 1.0f && late.baseScale == 1.0f, "the reticle pops on the hit then settles");
        const auto many = MakeGhostPlan(0.5f, 0, 9, 0xFFFFFF, 100);
        Check(many.count == 4 && many.rings[0].scale > many.rings[3].scale, "targets add trailing rings, capped at four");
        Check(MakeGhostPlan(0.5f, 0, 4, 0xFFFFFF, 100).rings[0].scale > MakeGhostPlan(0.5f, 0, 1, 0xFFFFFF, 100).rings[0].scale,
              "more targets reach farther");
        Check((MakeGhostPlan(0.1f, 0, 1, 0xFFFFFF, 25).rings[0].argb >> 24) <
              (MakeGhostPlan(0.1f, 0, 1, 0xFFFFFF, 100).rings[0].argb >> 24), "hit opacity scales the rings");
    }
    {
        // Killshot flash.
        DamageSample s; s.victim = 7; s.attacker = 9; s.sameLifetime = true; s.localAttacker = true;
        s.weaponSource = true; s.singlePlayer = true;
        s.before = 0.4f; s.after = 0.0f;
        Check(IsKillshot(s), "health reaching zero is a killshot");
        s.after = -0.1f;
        Check(IsKillshot(s), "health below zero is a killshot");
        s.after = 0.1f;
        Check(ConfirmsHit(s) && !IsKillshot(s), "a surviving hit is not a killshot");
        s.before = 0.0f; s.after = 0.0f;
        Check(!ConfirmsHit(s) && !IsKillshot(s), "an already dead victim is not a hit or kill");
        Check(kKillColor == 0xFFFF3228u, "kill colour is ARGB 255,50,40");

        const uint32_t normal = 0xFF40FF40u;
        Pulse p;
        p.Start(1000, 7, false);
        Check(p.ColorFor(1000, 120, normal) == normal, "a plain hit keeps the marker colour");
        p.Start(2000, 7, true);
        Check(p.ColorFor(2000, 120, normal) == kKillColor && p.ColorFor(2119, 120, normal) == kKillColor,
              "a kill is red while the pulse is live");
        p.Start(2050, 8, false);
        Check(p.ColorFor(2060, 120, normal) == kKillColor, "a later non-kill hit keeps red");
        Check(p.ColorFor(2120, 120, normal) == normal, "colour reverts after the duration");
        p.Start(2100, 9, true);
        Check(p.ColorFor(2200, 120, normal) == kKillColor, "a new kill restarts the red window");
        p.Reset();
        Check(p.ColorFor(2200, 120, normal) == normal, "reset clears the kill flash");

        Settings marker; marker.hits = true; marker.hitColor = 0xFF40FF40u;
        const auto red = MakeDrawPlan(marker, 500, 350, 1, 1, pane, false, 1, Relation::None, 0, 1, kKillColor);
        const auto green = MakeDrawPlan(marker, 500, 350, 1, 1, pane, false, 1);
        Check(red.count && (red.rects[0].color & 0xFFFFFFu) == 0xFF3228u, "marker draws the kill colour");
        Check(green.count && (green.rects[0].color & 0xFFFFFFu) == 0x40FF40u, "default marker keeps hitColor");
        Check(KillDurationMs(120) == 1000 && KillDurationMs(1200) == 1200, "a kill outlasts the hit marker, never shortens it");
        Pulse kp; kp.Start(1000, 7, true);
        Check(kp.KillStrength(1000, 1000) == 1 && kp.KillStrength(1650, 1000) == 1 && kp.KillStrength(1900, 1000) > 0 &&
            kp.KillStrength(2000, 1000) == 0, "kill marker holds, fades, ends");
        Pulse hp; hp.Start(1000, 7, false);
        Check(hp.KillStrength(1000, 1000) == 0, "a surviving hit draws no kill marker");
        Settings busy = marker; busy.style = Style::CrossDot; busy.reactive = true; busy.outline = true;
        const auto kill = MakeDrawPlan(busy, 500, 350, 1, 1, pane, true, 1, Relation::Enemy, 1, 4, kKillColor, 1);
        const auto& lastRect = kill.rects[kill.count - 1];
        Check(kill.count < kill.rects.size() && (lastRect.color & 0xFFFFFFu) == 0xFF3228u && lastRect.bottom > 370,
            "the whole kill marker fits the plan and reaches past the hit ticks");
        Check((MakeGhostPlan(0.1f, 0, 1, kKillColor, 100).rings[0].argb & 0xFFFFFFu) == 0xFF3228u,
              "ghost ripple takes the kill colour");
    }
    {
        // Active weapon range near the reticle.
        Settings wr;
        Check(!wr.NeedsDraw(), "default settings do not need reticle hook");
        wr.weaponRange = true;
        Check(wr.NeedsDraw(), "ReticleWeaponRange enables reticle hook");

        Check(IsDirectFireRangeWeapon(kWeaponSigCannon, 0x42554C4Cu), "cannon + bullet is direct fire");
        Check(IsDirectFireRangeWeapon(kWeaponSigMachineGun, 0x42554C4Cu), "machinegun + bullet is direct fire");
        Check(IsDirectFireRangeWeapon(kWeaponSigLauncher, 0x524F434Bu), "launcher + rocket is direct fire");
        Check(IsDirectFireRangeWeapon(kWeaponSigSniper, 0x534E4950u), "snipergun + snipershell is direct fire (#1616)");
        Check(!IsDirectFireRangeWeapon(kWeaponSigMortar, 0x4752454Eu), "mortar is omitted");
        Check(!IsDirectFireRangeWeapon(kWeaponSigCannon, kOrdnanceSigGrenade), "ballistic grenade on cannon is omitted");
        Check(!IsDirectFireRangeWeapon(kWeaponSigDispenser, 0x4D494E45u), "mine dispenser is omitted");
        Check(!IsDirectFireRangeWeapon(kWeaponSigCannon, 0), "missing ordnance is omitted");

        Check(ComputeDirectFireMeters(100.0f, 3.0f) == 300, "Blast Cannon 300m");
        Check(ComputeDirectFireMeters(100.0f, 2.0f) == 200, "SP-Stabber 200m");
        Check(ComputeDirectFireMeters(150.0f, 0.6f) == 90, "Flash Cannon 90m");
        Check(ComputeDirectFireMeters(0.0f, 2.0f) == 0 && ComputeDirectFireMeters(100.0f, -1.0f) == 0,
              "non-positive speed/lifespan ignored");
        Check(ComputeDirectFireMeters(std::numeric_limits<float>::quiet_NaN(), 2.0f) == 0, "NaN ignored");

        ActiveWeaponRangeSummary s;
        char buf[32] = {};
        Check(!FormatWeaponRangeLabel(s, buf, sizeof(buf)), "empty summary formats nothing");
        s.Add(200);
        Check(FormatWeaponRangeLabel(s, buf, sizeof(buf)) && std::string_view(buf) == "200m",
              "single active weapon formats as 200m");
        s.Add(200);
        Check(FormatWeaponRangeLabel(s, buf, sizeof(buf)) && std::string_view(buf) == "200m",
              "matching linked weapons collapse to 200m");
        s.Add(90);
        Check(FormatWeaponRangeLabel(s, buf, sizeof(buf)) && std::string_view(buf) == "90-200m",
              "mixed linked weapons format as min-max");

        const WeaponRangeBox box = ComputeWeaponRangeBox(640, 360, 1.0f, 1.0f, 32.0f, 12.0f, 1280, 720);
        Check(box.x1 > 640 && box.y1 > 360 && box.x2 < 1280 && box.y2 < 720,
              "range box sits neatly below-right of reticle inside viewport");
        const WeaponRangeBox clamped = ComputeWeaponRangeBox(1275, 715, 1.0f, 1.0f, 40.0f, 12.0f, 1280, 720);
        Check(clamped.x2 <= 1276 && clamped.y2 <= 716, "range box clamps inside screen edges");
    }
    return OpenShimTest::ExitCode();
}
