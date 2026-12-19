#include "cloak_class_policy.h"
#include "test_check.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

using namespace BZROpenShim::CloakClassPolicy;
using OpenShimTest::Check;

int main()
{
    // The alias: a cloak ODF is built by the imagerefract class only.
    Check(IsCloakAlias("imagerefract", "cloak"), "cloak matches the imagerefract class");
    Check(IsCloakAlias("ImageRefract", "CLOAK"), "the match ignores case, as _stricmp does");
    Check(!IsCloakAlias("radardamper", "cloak"), "cloak does not match the radardamper class");
    Check(!IsCloakAlias("specialitem", "cloak"), "cloak does not match the specialitem base");
    Check(!IsCloakAlias("imagerefract", "imagerefract"), "a stock label is left to the stock compare");
    Check(!IsCloakAlias("imagerefract", "cloaker"), "a longer label is not cloak");
    Check(!IsCloakAlias("imagerefract", "cloa"), "a shorter label is not cloak");
    Check(!IsCloakAlias("imagerefract", ""), "an empty label is not cloak");
    Check(!IsCloakAlias(nullptr, "cloak") && !IsCloakAlias("imagerefract", nullptr), "null labels never match");

    // The states. Stock Phantom VIR leaves 0x40000400 on the root (bit 0x1
    // cleared there); the cloak adds the RED Field's 0x20000001.
    {
        const std::uint32_t other = 0x00000010u; // an unrelated bit that must survive
        const std::uint32_t afterStockOn = other | kImageRefractActiveBits;
        const std::uint32_t on = AfterActivate(afterStockOn);
        Check(on == (other | 0x60000401u), "on: both stock states and the unrelated bit");
        Check((on & 0x400u) != 0 && (on & 0x1u) != 0, "on: BzE's two state bits, 0x400 and 0x1");
        Check(IsActive(on), "on: the inherited IsActive sees it");

        // Stock Deactivate clears 0x40000400 and bit 0x1 on every part.
        const std::uint32_t afterStockOff = on & ~kImageRefractActiveBits & ~0x1u;
        const std::uint32_t off = AfterDeactivate(afterStockOff);
        Check(off == other, "off: only the unrelated bit is left");
        Check(!IsActive(off), "off: no longer active");

        // The destructor path clears the RED Field half first and leaves the
        // Phantom VIR half for the stock destructor.
        const std::uint32_t beforeStockDtor = AfterDeactivate(on);
        Check(beforeStockDtor == (other | 0x40000400u), "destructor: the Phantom VIR half is left for stock");
        Check(IsActive(beforeStockDtor), "destructor: stock still sees an active item to switch off");
    }
    Check(!IsActive(kRadarDamperActiveBits), "a plain RED Field is not an active cloak");
    Check(AfterDeactivate(0) == 0, "clearing is harmless on a clean word");

    // The network gate.
    Check(ShouldCloakRun(true, false, false), "single player runs");
    Check(!ShouldCloakRun(false, false, false), "a network game without opt-in or lifted gates does not");
    Check(ShouldCloakRun(false, true, false), "a network game with the mission opt-in runs");
    Check(ShouldCloakRun(false, false, true), "a network game with the lifted gates runs");

    // The label compare site: FF 15 imm32 becomes call rel32; nop.
    {
        const std::uint8_t stock[kLabelCompareSiteLength] = { 0xFF, 0x15, 0x11, 0x22, 0x33, 0x44 };
        Check(IsStockLabelCompareSite(stock), "an indirect call is the stock compare site");
        std::uint8_t patched[kLabelCompareSiteLength] = {};
        EncodeLabelCompareSite(0x1000u, 0x2000u, patched);
        Check(!IsStockLabelCompareSite(patched), "the patched site is not taken for stock");
        std::uint32_t rel = 0;
        std::memcpy(&rel, patched + 1, sizeof(rel));
        Check(patched[0] == 0xE8 && patched[5] == 0x90, "call rel32 then nop");
        Check(0x1000u + 5u + rel == 0x2000u, "the call lands on the hook");

        // A hook below the site: the displacement wraps.
        EncodeLabelCompareSite(0x5000u, 0x1000u, patched);
        std::memcpy(&rel, patched + 1, sizeof(rel));
        Check(static_cast<std::uint32_t>(0x5000u + 5u + rel) == 0x1000u, "a backward call lands on the hook");
    }

    // The build dispatch site: the reload of ecx stays, the indirect call
    // through eax becomes a direct call.
    {
        std::uint8_t stock[kBuildDispatchSiteLength] = {};
        std::memcpy(stock, kStockBuildDispatchSite, sizeof(stock));
        Check(IsStockBuildDispatchSite(stock), "the recorded bytes are the stock dispatch site");
        std::uint8_t patched[kBuildDispatchSiteLength] = {};
        EncodeBuildDispatchSite(0x1000u, 0x3000u, patched);
        Check(!IsStockBuildDispatchSite(patched), "the patched site is not taken for stock");
        Check(std::memcmp(patched, stock, 3) == 0, "mov ecx,[ebp-44h] is kept");
        std::uint32_t rel = 0;
        std::memcpy(&rel, patched + 4, sizeof(rel));
        Check(patched[3] == 0xE8, "then call rel32");
        Check(0x1000u + 8u + rel == 0x3000u, "the call lands on the hook");
    }

    // Vtable shape the install checks before copying.
    Check(kClassBuildWeaponSlot < kClassVtableSlots, "the class slot is inside the 3-slot table");
    Check(kWeaponDestructorSlot < kWeaponVtableSlots && kWeaponActivateSlot < kWeaponVtableSlots &&
              kWeaponDeactivateSlot < kWeaponVtableSlots && kWeaponIsActiveSlot < kWeaponVtableSlots,
          "the weapon slots are inside the 17-slot table");

    if (OpenShimTest::ExitCode() == 0)
        std::printf("cloak_class_policy_tests: all checks passed\n");
    return OpenShimTest::ExitCode();
}
