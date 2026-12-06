#include "convoy_class_policy.h"
#include "test_check.h"

#include <cstdint>

using namespace BZROpenShim::ConvoyClassPolicy;
using OpenShimTest::Check;

int main()
{
    // Stock HoverCraft menu with Pick Me Up enabled (player on foot).
    {
        int32_t modes[kModeSlots] = { 1, 2, 10, 0xE, 7, 5, 6, 0x18, 0, 0, 8 };
        uint32_t enabled = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) |
                           (1u << 4) | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 10);

        FilterConvoyModeList(modes, enabled);

        Check(modes[0] == 1, "slot 0 keeps Follow Me");
        Check(modes[1] == 2, "slot 1 keeps Go To Nav");
        Check(modes[2] == 0, "slot 2 cleared");
        Check(modes[3] == 0, "slot 3 Attack cleared");
        Check(modes[4] == 7, "slot 4 keeps Pick Me Up");
        Check(modes[5] == 0, "slot 5 Get Repair cleared");
        Check(modes[6] == 0, "slot 6 Get Reload cleared");
        Check(modes[7] == 0, "slot 7 Cloak cleared");
        Check(modes[8] == 0, "slot 8 cleared");
        Check(modes[9] == 0, "slot 9 cleared");
        Check(modes[10] == 0, "slot 10 Recycle cleared");

        const uint32_t expectedMask = (1u << 0) | (1u << 1) | (1u << 4);
        Check(enabled == expectedMask, "enabled mask keeps Follow Me, Go To Nav, and enabled Pick Me Up");
    }

    // Stock HoverCraft menu with Pick Me Up disabled (player in a craft).
    {
        int32_t modes[kModeSlots] = { 1, 2, 10, 0xE, 7, 5, 6, 0, 0, 0, 8 };
        uint32_t enabled = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 10);

        FilterConvoyModeList(modes, enabled);

        Check(modes[4] == 7, "slot 4 still holds Pick Me Up mode ID when disabled");
        const uint32_t expectedMask = (1u << 0) | (1u << 1);
        Check(enabled == expectedMask, "Pick Me Up stays disabled when stock disabled it");
    }

    Check(kUtilityMinSlot == 25 && kUtilityMaxSlot == 34, "Utility team slot range is 25..34");
    return OpenShimTest::ExitCode();
}
