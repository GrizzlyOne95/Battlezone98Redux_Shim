#pragma once

#include <cstddef>
#include <cstdint>

namespace BZROpenShim
{
    namespace ConvoyClassPolicy
    {
        // Stock HoverCraft ModeList layout (GameObject + 0x1A4):
        // 11 int32 mode IDs followed by a uint32 enabled bitmask at +0x2C.
        inline constexpr size_t kModeSlots = 11;

        // Team-slot range for Utility units (same range as Tug, Scavenger, MRU).
        inline constexpr int32_t kUtilityMinSlot = 25;
        inline constexpr int32_t kUtilityMaxSlot = 34;

        // Slots kept on a convoy / transport unit:
        //   slot 0: Follow Me  (mode 1)
        //   slot 1: Go To Nav  (mode 2)
        //   slot 4: Pick Me Up (mode 7, keeps stock enabled bit)
        inline constexpr size_t kSlotFollowMe = 0;
        inline constexpr size_t kSlotGoToNav = 1;
        inline constexpr size_t kSlotPickMeUp = 4;

        inline constexpr int32_t kModeFollowMe = 1;
        inline constexpr int32_t kModeGoToNav = 2;
        inline constexpr int32_t kModePickMeUp = 7;

        // Strips every command-menu slot except Follow Me (0), Go To Nav (1),
        // and Pick Me Up (4), preserving the stock enabled bit for Pick Me Up.
        inline void FilterConvoyModeList(int32_t (&modes)[kModeSlots], uint32_t& enabledMask)
        {
            const bool pickMeUpEnabled =
                (modes[kSlotPickMeUp] == kModePickMeUp) &&
                ((enabledMask & (1u << kSlotPickMeUp)) != 0u);

            for (size_t i = 0; i < kModeSlots; ++i)
            {
                modes[i] = 0;
            }
            enabledMask = 0u;

            modes[kSlotFollowMe] = kModeFollowMe;
            enabledMask |= (1u << kSlotFollowMe);

            modes[kSlotGoToNav] = kModeGoToNav;
            enabledMask |= (1u << kSlotGoToNav);

            modes[kSlotPickMeUp] = kModePickMeUp;
            if (pickMeUpEnabled)
                enabledMask |= (1u << kSlotPickMeUp);
        }
    }
}
