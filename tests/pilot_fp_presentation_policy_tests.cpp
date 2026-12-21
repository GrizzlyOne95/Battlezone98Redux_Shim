#include "pilot_fp_presentation_policy.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

namespace Policy = BZROpenShim::PilotFpPresentationPolicy;
namespace Native = BZROpenShim::WeaponPresentation::NativePolicy;

static void Require(bool condition, const char* message)
{
    if (!condition)
    {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::abort();
    }
}

namespace
{
    struct CallRecord
    {
        uint32_t handle = 0;
        std::string clip;
        int mode = -1;
        float time = 0.0f;
    };

    struct FakeExuBackend
    {
        std::map<std::string, float> clipLengths;
        std::map<std::string, bool> externalOwned;
        std::map<std::string, bool> activeByUs;
        std::vector<CallRecord> log;

        int operator()(uint32_t handle, const std::string& clip, int mode, float time, float* outLength)
        {
            log.push_back({ handle, clip, mode, time });
            if (mode == 2)
            {
                activeByUs[clip] = false;
                return 1;
            }
            const auto it = clipLengths.find(clip);
            if (it == clipLengths.end()) return 0;
            if (outLength) *outLength = it->second;
            if (externalOwned[clip] && !activeByUs[clip]) return 0;
            if (mode == 0) return 1;
            if (mode == 1)
            {
                activeByUs[clip] = true;
                return 1;
            }
            return 0;
        }
    };
}

int main()
{
    // 1. ODF key parsers
    Require(Policy::ParseClipName(" \"crSniperEmpty\" ") == "crSniperEmpty", "quoted clip name failed");
    Require(!Policy::ParseClipName("\"\""), "empty clip name accepted");
    Require(!Policy::ParseClipName("\"unterminated"), "malformed clip name accepted");
    Require(!Policy::ParseClipName(std::string(64, 'a')), "overlong clip name accepted");

    Require(Policy::ParseBoundedInt(" 10 ", 0, Policy::kMaxWeaponAmmo) == 10, "valid maxAmmo rejected");
    Require(Policy::ParseBoundedInt("0", 0, Policy::kMaxWeaponAmmo) == 0, "zero maxAmmo rejected");
    Require(!Policy::ParseBoundedInt("-1", 0, Policy::kMaxWeaponAmmo), "negative maxAmmo accepted");
    Require(!Policy::ParseBoundedInt("1.5", 0, Policy::kMaxWeaponAmmo), "float int accepted");

    Require(Policy::ParseBoundedFloat(" 2.25 ", 0.0f, Policy::kMaxReloadTimeSeconds) == 2.25f, "valid reloadTime rejected");
    Require(!Policy::ParseBoundedFloat("-0.1", 0.0f, Policy::kMaxReloadTimeSeconds), "negative reloadTime accepted");

    Require(Policy::ParseReloadMode("\"magazine\"") == Policy::ReloadMode::Magazine, "magazine reloadMode failed");
    Require(Policy::ParseReloadMode("SHELL") == Policy::ReloadMode::Shell, "shell reloadMode failed");
    Require(!Policy::ParseReloadMode("clip"), "unknown reloadMode accepted");

    // 2. Inspect key parser
    Require(Policy::ParseInspectKeyVk("") == 0, "empty inspect key should disable");
    Require(Policy::ParseInspectKeyVk("off") == 0 && Policy::ParseInspectKeyVk("0") == 0, "off/0 inspect key should disable");
    Require(Policy::ParseInspectKeyVk("f") == 'F' && Policy::ParseInspectKeyVk(" I ") == 'I', "letter inspect key failed");
    Require(Policy::ParseInspectKeyVk("F8") == 0x77, "F8 inspect key failed");
    Require(Policy::ParseInspectKeyVk("F13") == 0, "F13 should be rejected");

    // 3. Carrier selected mask + idle detection
    Require(Policy::ActiveSlotFromSelectedMask(0) == -1, "empty mask had active slot");
    Require(Policy::ActiveSlotFromSelectedMask(1u << 0) == 0, "slot 0 mask failed");
    Require(Policy::ActiveSlotFromSelectedMask(1u << 1) == 1, "slot 1 mask failed");
    Require(Policy::IsStandingIdle(0, true, 0.0f, 0.0f, 0.0f), "standing still not idle");
    Require(!Policy::IsStandingIdle(1, true, 0.0f, 0.0f, 0.0f), "crouched treated as idle");
    Require(!Policy::IsStandingIdle(0, false, 0.0f, 0.0f, 0.0f), "airborne treated as idle");
    Require(!Policy::IsStandingIdle(0, true, 1.0f, 0.0f, 0.0f), "moving treated as idle");

    // 4. baseName inheritance includes pilot slot keys
    {
        const auto base = Native::ParseOdfText(
            "[GameObjectClass]\nweaponHard2 = \"gsnip\"\n"
            "[PersonClass]\nemptyAnimation2 = \"crSniperEmpty\"\ninspectAnimation = \"inspect\"\n");
        std::array<std::string, Native::kCraftSlots> ownHard{};
        ownHard[1] = "gsnip";
        Require(Native::InheritedCraftSlots(0, ownHard, base) == (1u << 1), "pilot slot 2 did not inherit from baseName");
    }

    // 5. Controller: empty-hold lifecycle, reload restore, and slot switch restore
    {
        Policy::PilotPresentationConfig cfg;
        cfg.inspectAnimation = "inspect";
        cfg.slots[1].emptyAnimation = "crSniperEmpty";

        FakeExuBackend backend;
        backend.clipLengths["crSniperEmpty"] = 0.10f;
        backend.clipLengths["inspect"] = 3.20f;

        Policy::PilotFpPresentationController ctrl;
        Policy::TickInput in;
        in.dt = 0.05f;
        in.ownerHandle = 101;
        in.cockpitView = true;
        in.activeSlot = 1;
        in.slotEmpty = true;
        in.standingIdle = true;

        ctrl.Tick(in, &cfg, backend);
        Require(ctrl.Channel() == Policy::ActiveChannel::EmptyHold, "empty hold did not activate");
        Require(ctrl.ActiveClip() == "crSniperEmpty", "wrong empty clip");
        Require(backend.activeByUs["crSniperEmpty"], "backend empty clip not enabled");

        // Advance past clip length: clamps to 0.10 and stays held.
        in.dt = 0.20f;
        ctrl.Tick(in, &cfg, backend);
        Require(ctrl.Channel() == Policy::ActiveChannel::EmptyHold, "empty hold dropped prematurely");
        Require(std::fabs(ctrl.ClipTime() - 0.10f) < 1e-5f, "empty hold did not clamp time to length");

        // Switch to slot 0 (no emptyAnimation): restores crSniperEmpty.
        in.activeSlot = 0;
        ctrl.Tick(in, &cfg, backend);
        Require(ctrl.Channel() == Policy::ActiveChannel::None, "empty hold not cleared on slot switch");
        Require(!backend.activeByUs["crSniperEmpty"], "empty clip not restored on slot switch");

        // Back to slot 1 empty -> re-activates, then ammo restored -> restores.
        in.activeSlot = 1;
        ctrl.Tick(in, &cfg, backend);
        Require(ctrl.Channel() == Policy::ActiveChannel::EmptyHold, "empty hold did not re-activate");
        in.slotEmpty = false;
        ctrl.Tick(in, &cfg, backend);
        Require(ctrl.Channel() == Policy::ActiveChannel::None, "empty hold not cleared when ammo refilled");
        Require(!backend.activeByUs["crSniperEmpty"], "empty clip not restored when ammo refilled");
    }

    // 6. Controller: inspect plays to completion, overrides empty-hold, and cancels instantly on move/fire
    {
        Policy::PilotPresentationConfig cfg;
        cfg.inspectAnimation = "inspect";
        cfg.slots[1].emptyAnimation = "crSniperEmpty";

        FakeExuBackend backend;
        backend.clipLengths["crSniperEmpty"] = 0.10f;
        backend.clipLengths["inspect"] = 1.00f;

        Policy::PilotFpPresentationController ctrl;
        Policy::TickInput in;
        in.dt = 0.05f;
        in.ownerHandle = 202;
        in.cockpitView = true;
        in.activeSlot = 1;
        in.slotEmpty = true;
        in.standingIdle = true;

        // Start in empty hold, then press inspect.
        ctrl.Tick(in, &cfg, backend);
        Require(ctrl.Channel() == Policy::ActiveChannel::EmptyHold, "expected empty hold before inspect");

        in.inspectPressed = true;
        ctrl.Tick(in, &cfg, backend);
        Require(ctrl.Channel() == Policy::ActiveChannel::Inspect, "inspect did not start");
        Require(!backend.activeByUs["crSniperEmpty"], "empty hold not suspended during inspect");
        Require(backend.activeByUs["inspect"], "inspect not enabled on backend");

        // Moving cancels inspect immediately and resumes empty-hold because slot is still empty.
        in.inspectPressed = false;
        in.standingIdle = false;
        ctrl.Tick(in, &cfg, backend);
        Require(!backend.activeByUs["inspect"], "inspect not restored on movement");
        Require(ctrl.Channel() == Policy::ActiveChannel::EmptyHold, "empty hold did not resume after inspect cancel");

        // Firing while inspecting cancels inspect immediately.
        in.standingIdle = true;
        in.slotEmpty = false;
        ctrl.Tick(in, &cfg, backend);
        in.inspectPressed = true;
        ctrl.Tick(in, &cfg, backend);
        Require(ctrl.Channel() == Policy::ActiveChannel::Inspect, "inspect did not start for fire-cancel test");
        in.inspectPressed = false;
        in.shotFired = true;
        ctrl.Tick(in, &cfg, backend);
        Require(ctrl.Channel() == Policy::ActiveChannel::None, "inspect not cancelled on shotFired");
        Require(!backend.activeByUs["inspect"], "inspect not restored on shotFired");

        // Natural completion after clipLength.
        in.shotFired = false;
        in.inspectPressed = true;
        ctrl.Tick(in, &cfg, backend);
        Require(ctrl.Channel() == Policy::ActiveChannel::Inspect, "inspect did not start for completion test");
        in.inspectPressed = false;
        in.dt = 0.5f;
        ctrl.Tick(in, &cfg, backend);
        Require(ctrl.Channel() == Policy::ActiveChannel::Inspect, "inspect ended too early");
        ctrl.Tick(in, &cfg, backend);
        Require(ctrl.Channel() == Policy::ActiveChannel::None, "inspect did not end at clipLength");
        Require(!backend.activeByUs["inspect"], "inspect not restored at clipLength");
    }

    // 7. Controller: EXU/Lua yield guard (external ownership prevents takeover and avoids spam)
    {
        Policy::PilotPresentationConfig cfg;
        cfg.slots[1].emptyAnimation = "crSniperEmpty";

        FakeExuBackend backend;
        backend.clipLengths["crSniperEmpty"] = 0.10f;
        backend.externalOwned["crSniperEmpty"] = true;

        Policy::PilotFpPresentationController ctrl;
        Policy::TickInput in;
        in.dt = 0.05f;
        in.ownerHandle = 303;
        in.cockpitView = true;
        in.activeSlot = 1;
        in.slotEmpty = true;
        in.standingIdle = true;

        ctrl.Tick(in, &cfg, backend);
        Require(ctrl.Channel() == Policy::ActiveChannel::None, "took over EXU-owned clip");
        Require(ctrl.EmptyYielded(), "controller did not latch empty yield");
        const size_t callsAfterFirst = backend.log.size();
        ctrl.Tick(in, &cfg, backend);
        Require(backend.log.size() == callsAfterFirst, "controller spammed backend after yielding");
    }

    // 8. MP gating for ammo pools
    Require(Policy::AmmoPoolsAllowed(true, false), "SP should allow ammo pools");
    Require(!Policy::AmmoPoolsAllowed(false, false), "un-lifted MP must block ammo pools");
    Require(Policy::AmmoPoolsAllowed(false, true), "host-lifted MP should allow ammo pools");

    // 9. Per-weapon ammo pools: slot isolation, reload modes (Magazine + Shell), regen, refill
    {
        Policy::PilotPresentationConfig cfg;
        // Slot 0: magazine rifle (max 8, cost 2, reload 1.0s, regen 0)
        cfg.slots[0].maxAmmo = 8;
        cfg.slots[0].ammoCost = 2;
        cfg.slots[0].reloadTime = 1.0f;
        cfg.slots[0].reloadMode = Policy::ReloadMode::Magazine;
        cfg.slots[0].reloadAnimation = "rifleReload";
        cfg.slots[0].drawAnimation = "rifleDraw";
        // Slot 1: pump shotgun (max 4, cost 1, shell reload 0.5s/shell)
        cfg.slots[1].maxAmmo = 4;
        cfg.slots[1].ammoCost = 1;
        cfg.slots[1].reloadTime = 0.5f;
        cfg.slots[1].reloadMode = Policy::ReloadMode::Shell;
        cfg.slots[1].reloadAnimation = "shotgunShell";
        // Slot 2: battery pistol (max 10, regen 2/s)
        cfg.slots[2].maxAmmo = 10;
        cfg.slots[2].ammoCost = 1;
        cfg.slots[2].ammoRegen = 2.0f;

        Policy::PilotAmmoPoolController pools;
        Policy::AmmoPoolTickInput in;
        in.dt = 0.1f;
        in.ownerHandle = 404;
        in.activeSlot = 0;
        in.liveCurAmmo = 100;
        in.liveMaxAmmo = 100;

        // First tick projects slot 0 (8/8).
        auto r = pools.Tick(in, &cfg);
        Require(r.writeNative && r.desiredCurAmmo == 8 && r.desiredMaxAmmo == 8 && std::fabs(r.desiredAmmoRatio - 1.0f) < 1e-5f,
            "initial slot 0 projection wrong");

        // Pools stopping (MP gate dropped) hand back the stock 100/100, only for the owner.
        {
            int32_t sc = 0, sm = 0;
            Require(!pools.TakeStockRestore(405, sc, sm), "stock restore offered for another handle");
            Require(pools.TakeStockRestore(404, sc, sm) && sc == 100 && sm == 100, "stock restore lost the original ammo");
            Policy::PilotAmmoPoolController fresh;
            Require(!fresh.TakeStockRestore(404, sc, sm), "stock restore offered before any native write");
        }

        // Fire slot 0 (engine subtracted 1, slot ammoCost is 2 -> pool becomes 6).
        in.liveCurAmmo = 7;
        in.liveMaxAmmo = 8;
        in.shotFired = true;
        r = pools.Tick(in, &cfg);
        Require(r.desiredCurAmmo == 6 && pools.SlotAmmo(0) == 6, "slot 0 ammoCost=2 deduction failed");
        in.shotFired = false;

        // Switch to slot 1 (shotgun): projects 4/4 and flags slotSwitched.
        in.activeSlot = 1;
        in.liveCurAmmo = 6;
        in.liveMaxAmmo = 8;
        r = pools.Tick(in, &cfg);
        Require(r.slotSwitched && r.desiredCurAmmo == 4 && r.desiredMaxAmmo == 4, "switch to slot 1 projection wrong");

        // Fire 2 shells from shotgun -> 2/4.
        in.liveCurAmmo = 3; in.liveMaxAmmo = 4; in.shotFired = true;
        r = pools.Tick(in, &cfg);
        Require(r.desiredCurAmmo == 3, "shotgun shot 1 wrong");
        in.liveCurAmmo = 2; r = pools.Tick(in, &cfg);
        Require(r.desiredCurAmmo == 2, "shotgun shot 2 wrong");
        in.shotFired = false;

        // Start shell reload: 0.5s loads shell 3 (reloading continues, reloadRestarted=true), then fire interrupts!
        in.liveCurAmmo = 2;
        in.reloadPressed = true;
        in.dt = 0.0f;
        r = pools.Tick(in, &cfg);
        Require(r.reloading && !r.reloadRestarted, "shell reload did not start");
        in.reloadPressed = false;
        in.dt = 0.5f;
        r = pools.Tick(in, &cfg);
        Require(r.desiredCurAmmo == 3 && r.reloading && r.reloadRestarted, "shell 3 did not load or restart");
        // Fire interrupts shell reload before shell 4!
        in.liveCurAmmo = 2;
        in.shotFired = true;
        in.dt = 0.1f;
        r = pools.Tick(in, &cfg);
        Require(!r.reloading && r.desiredCurAmmo == 2, "shot did not interrupt shell reload");
        in.shotFired = false;

        // Switch back to slot 0: still 6/8; press reload -> completes after 1.0s to 8/8.
        in.activeSlot = 0;
        in.liveCurAmmo = 2; in.liveMaxAmmo = 4;
        r = pools.Tick(in, &cfg);
        Require(r.slotSwitched && r.desiredCurAmmo == 6 && r.desiredMaxAmmo == 8, "slot 0 did not preserve 6/8");
        in.liveCurAmmo = 6; in.liveMaxAmmo = 8;
        in.reloadPressed = true; in.dt = 0.5f;
        r = pools.Tick(in, &cfg);
        Require(r.reloading && r.desiredCurAmmo == 6, "magazine reload finished too early");
        in.reloadPressed = false; in.dt = 0.5f;
        r = pools.Tick(in, &cfg);
        Require(!r.reloading && r.desiredCurAmmo == 8, "magazine reload did not refill to 8");

        // Slot 2 regen: fire 1 -> 9/10, wait 0.5s at 2/s -> 10/10.
        in.activeSlot = 2;
        in.liveCurAmmo = 8; in.liveMaxAmmo = 8; in.dt = 0.0f;
        r = pools.Tick(in, &cfg);
        Require(r.desiredCurAmmo == 10 && r.desiredMaxAmmo == 10, "slot 2 initial wrong");
        in.liveCurAmmo = 9; in.liveMaxAmmo = 10; in.shotFired = true;
        r = pools.Tick(in, &cfg);
        Require(r.desiredCurAmmo == 9, "slot 2 fire wrong");
        in.shotFired = false; in.liveCurAmmo = 9; in.dt = 0.5f;
        r = pools.Tick(in, &cfg);
        Require(r.desiredCurAmmo == 10, "slot 2 regen did not restore ammo");

        // Presentation controller: drawAnimation on slot switch & reloadAnimation priority.
        FakeExuBackend backend;
        backend.clipLengths["rifleDraw"] = 0.40f;
        backend.clipLengths["rifleReload"] = 1.00f;
        Policy::PilotFpPresentationController ctrl;
        Policy::TickInput pin;
        pin.dt = 0.1f;
        pin.ownerHandle = 404;
        pin.cockpitView = true;
        pin.activeSlot = 1;
        pin.standingIdle = true;
        ctrl.Tick(pin, &cfg, backend);
        // Switch to slot 0 -> plays rifleDraw.
        pin.activeSlot = 0;
        ctrl.Tick(pin, &cfg, backend);
        Require(ctrl.Channel() == Policy::ActiveChannel::Draw && ctrl.ActiveClip() == "rifleDraw",
            "drawAnimation did not play on slot switch");
        // Reload overrides draw immediately.
        pin.reloading = true;
        ctrl.Tick(pin, &cfg, backend);
        Require(ctrl.Channel() == Policy::ActiveChannel::Reload && ctrl.ActiveClip() == "rifleReload",
            "reloadAnimation did not take priority over draw");
        pin.reloading = false;
        ctrl.Tick(pin, &cfg, backend);
        Require(ctrl.Channel() == Policy::ActiveChannel::None, "reloadAnimation did not restore when reload ended");
    }

    // Sound cue lists and their timing.
    {
        const auto cues = Policy::ParseSoundCues("\"a.wav 0.05, b.wav 2.80,c.wav\"");
        Require(cues && cues->size() == 3 && (*cues)[0].file == "a.wav" && (*cues)[0].delay == 0.05f &&
            (*cues)[1].delay == 2.80f && (*cues)[2].file == "c.wav" && (*cues)[2].delay == 0.0f, "cue list wrong");
        Require(Policy::ParseSoundCues("\"\"") && Policy::ParseSoundCues("\"\"")->empty(), "empty cue list wrong");
        Require(!Policy::ParseSoundCues("\"a.wav,\"") && !Policy::ParseSoundCues("\"a.wav x\"") &&
            !Policy::ParseSoundCues("\"a.wav -1\"") && !Policy::ParseSoundCues("\"sixteencharac.wav\"") &&
            !Policy::ParseSoundCues("\"a,b,c,d,e\""), "malformed cue list accepted");

        Policy::PilotPresentationConfig cfg;
        cfg.inspectSound = { { "lift", 0.0f }, { "seat", 0.3f } };
        cfg.slots[0].drawSound = { { "click", 0.0f } };
        cfg.slots[0].reloadSound = { { "shell", 0.1f } };
        cfg.slots[1].recoilSound = { { "bolt", 0.2f } };
        std::vector<std::string> heard;
        const auto play = [&](const std::string& file) { heard.push_back(file); };
        const auto take = [&] { auto out = heard; heard.clear(); return out; };
        using Names = std::vector<std::string>;
        const auto none = Policy::ActiveChannel::None;
        Policy::PilotSoundCueController ctrl;
        Policy::TickInput in;
        in.dt = 0.11f; in.ownerHandle = 7; in.cockpitView = true; in.activeSlot = 0;
        ctrl.Tick(in, &cfg, none, play);
        Require(take().empty(), "becoming the pilot played a draw sound");
        in.activeSlot = 1; ctrl.Tick(in, &cfg, none, play);
        in.activeSlot = 0; ctrl.Tick(in, &cfg, none, play);
        Require(take() == Names{ "click" }, "draw sound wrong");

        ctrl.Tick(in, &cfg, Policy::ActiveChannel::Inspect, play);
        Require(take() == Names{ "lift" }, "inspect start sound wrong");
        for (int i = 0; i < 5; ++i) ctrl.Tick(in, &cfg, Policy::ActiveChannel::Inspect, play);
        Require(take() == Names{ "seat" }, "delayed inspect sound not played once");
        ctrl.Tick(in, &cfg, none, play);
        ctrl.Tick(in, &cfg, Policy::ActiveChannel::Inspect, play);
        for (int i = 0; i < 5; ++i) ctrl.Tick(in, &cfg, none, play);
        Require(take() == Names{ "lift" }, "cancelled inspect still played its later sound");

        in.reloading = true; ctrl.Tick(in, &cfg, none, play);
        ctrl.Tick(in, &cfg, none, play);
        in.reloadRestarted = true; ctrl.Tick(in, &cfg, none, play);
        in.reloadRestarted = false; ctrl.Tick(in, &cfg, none, play);
        Require(take() == Names{ "shell", "shell" }, "shell reload sound wrong");
        in.reloading = false; in.activeSlot = 1; ctrl.Tick(in, &cfg, none, play);

        in.shotFired = true; ctrl.Tick(in, &cfg, none, play);
        in.shotFired = false; ctrl.Tick(in, &cfg, none, play);
        Require(take().empty(), "bolt sound played early");
        ctrl.Tick(in, &cfg, none, play); ctrl.Tick(in, &cfg, none, play);
        Require(take() == Names{ "bolt" }, "bolt sound wrong");
        in.shotFired = true; ctrl.Tick(in, &cfg, none, play);
        in.shotFired = false; in.cockpitView = false; ctrl.Tick(in, &cfg, none, play);
        in.cockpitView = true;
        for (int i = 0; i < 4; ++i) ctrl.Tick(in, &cfg, none, play);
        Require(take().empty(), "sound survived leaving first person");
    }

    std::printf("pilot_fp_presentation_policy_tests: all checks passed\n");
    return 0;
}
