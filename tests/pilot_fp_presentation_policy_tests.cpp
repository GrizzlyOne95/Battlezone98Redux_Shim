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

    std::printf("pilot_fp_presentation_policy_tests: all checks passed\n");
    return 0;
}
