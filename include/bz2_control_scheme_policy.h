#pragma once
// Pure logic for [Gameplay] Bz2ControlScheme (default OFF).
// No Win32 or engine dependencies; unit-tested directly by
// tests/bz2_control_scheme_policy_tests.cpp.
//
// Models stock Battlezone II / BZCC control scheme parity inside BZ98 Redux:
//   * Root command menu: 1 Recycler, 2 Factory, 3 Armory, 4 Satellite,
//     5 Nav Beacons (also accessible via ` / ~), hiding Offense/Defense/Utility/
//     Constructor from the numeric root menu.
//   * F1-F10 unit groups: all mobile commandable units (Constructor + Offense +
//     Defense + Utility, team slots 4..34) auto-grouped into F1-F10.
//     Plain F1-F10 toggles a group in/out of the active selection (additive).
//     Ctrl+F1-F10 moves selected units into that group, or enters Split Group
//     member mode when nothing is selected.
//   * Unit command menu rows remapped to BZ2 muscle-memory slots:
//     1 Follow Me, 2 Go To Nav, 3 Attack/Role, 4 Defend, 5 Pick Me Up (Rescue),
//     6 Hunt, 7-9 BZ1 extras (Get Repair, Get Reload, Cloak/Follow Close/Deploy),
//     0 Recycle. Producer/Armory/Constructor build pages stay untouched.

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>

namespace BZROpenShim::Bz2ControlSchemePolicy
{
    constexpr int kGroupCount = 10;          // F1..F10
    constexpr int kGroupCapacity = 91;       // ControlPanel groupList / selectList cap
    constexpr int kMaxAutoGroupSize = 10;    // BZ2 GroupPanel 10-unit group cap
    constexpr int kRootMenuCount = 9;        // MENU_ITEM[0..8] (keys 1..9)
    constexpr int kModeSlotCount = 11;       // ModeList slots 0..10 (1..10 visible)
    constexpr int kMemberMenuCapacity = 10;  // 1..9, 0 member list

    // Stock MENU_ITEM indices in BZ98 Redux (0x008E7990).
    constexpr int kStockOffenseRow = 0;
    constexpr int kStockDefenseRow = 1;
    constexpr int kStockUtilityRow = 2;
    constexpr int kStockNavRow = 3;
    constexpr int kStockRecyclerRow = 4;
    constexpr int kStockFactoryRow = 5;
    constexpr int kStockArmoryRow = 6;
    constexpr int kStockConstructorRow = 7;
    constexpr int kStockSatelliteRow = 8;

    // BZ2 MENU_ITEM indices.
    constexpr int kBz2RecyclerRow = 0;   // key 1
    constexpr int kBz2FactoryRow = 1;    // key 2
    constexpr int kBz2ArmoryRow = 2;     // key 3
    constexpr int kBz2SatelliteRow = 3;  // key 4
    constexpr int kBz2NavRow = 4;        // key 5 (and ` / ~)

    // Team slot bounds for mobile units decoupled into F1-F10.
    // Slot 1=Recycler, 2=Factory, 3=Armory; 4=Constructor, 5-14=Offense,
    // 15-24=Defense, 25-34=Utility; 35-44=Nav Beacons.
    constexpr int kMinMobileUnitTeamSlot = 4;
    constexpr int kMaxMobileUnitTeamSlot = 34;

    // Redux ControlPanel Mode IDs (table at 0x008E7B00).
    constexpr uint32_t kModeNone = 0;
    constexpr uint32_t kModeGoTo = 1;
    constexpr uint32_t kModeFollowMe = 2;
    constexpr uint32_t kModePackUp = 3;
    constexpr uint32_t kModeDropOff = 4;
    constexpr uint32_t kModeGetRepair = 5;
    constexpr uint32_t kModeGetReload = 6;
    constexpr uint32_t kModePickMeUp = 7;
    constexpr uint32_t kModeRecycle = 8;
    constexpr uint32_t kModeBuild = 9;
    constexpr uint32_t kModeGoToNav = 10;
    constexpr uint32_t kModeGoToGeyser = 11;
    constexpr uint32_t kModeScavenge = 12;
    constexpr uint32_t kModeHunt = 13;
    constexpr uint32_t kModeAttack = 14;
    constexpr uint32_t kModeLayMines = 15;
    constexpr uint32_t kModeFollowClose = 16;
    constexpr uint32_t kModeDefend = 17;
    constexpr uint32_t kModeArmoryCannons = 18;
    constexpr uint32_t kModeArmoryRockets = 19;
    constexpr uint32_t kModeArmoryMortars = 20;
    constexpr uint32_t kModeArmorySpecials = 21;
    constexpr uint32_t kModeBack = 22;
    constexpr uint32_t kModeCancel = 23;
    constexpr uint32_t kModeCloak = 24;
    constexpr uint32_t kModeDecloak = 25;
    constexpr uint32_t kModeLastNamed = 26; // >= 0x1B is GameObjectClass*

    struct MenuItemEntry
    {
        uint32_t namePtr = 0;
        int32_t minSlot = 1;
        int32_t maxSlot = 0; // minSlot > maxSlot => empty/hidden without calling GetSlot
    };
    static_assert(sizeof(MenuItemEntry) == 12, "Matches Redux 0xC-byte MENU_ITEM stride");

    struct ModeListData
    {
        uint32_t modes[kModeSlotCount] = {};
        uint32_t enableMask = 0;
        int32_t selectedIndex = 0;
    };
    static_assert(sizeof(ModeListData) == 0x34, "Matches Redux ControlPanel +0x113C ModeList (13 dwords)");

    inline bool IsAutoGroupableTeamSlot(int teamSlot) noexcept
    {
        return teamSlot >= kMinMobileUnitTeamSlot && teamSlot <= kMaxMobileUnitTeamSlot;
    }

    inline bool IsBaseBuildingTeamSlot(int teamSlot) noexcept
    {
        return teamSlot >= 1 && teamSlot <= 3;
    }

    // Builds the BZ2 root MENU_ITEM[0..8] table from stock MENU_ITEM[0..8].
    inline void BuildBz2RootMenu(const MenuItemEntry stock[kRootMenuCount],
                                 MenuItemEntry out[kRootMenuCount],
                                 int32_t& outSatIdx,
                                 int32_t& outNavIdx) noexcept
    {
        for (int i = 0; i < kRootMenuCount; ++i)
        {
            out[i] = { 0, 1, 0 }; // hidden sentinel (min > max, never calls GetSlot)
        }
        out[kBz2RecyclerRow] = stock[kStockRecyclerRow];
        out[kBz2FactoryRow] = stock[kStockFactoryRow];
        out[kBz2ArmoryRow] = stock[kStockArmoryRow];
        out[kBz2SatelliteRow] = stock[kStockSatelliteRow];
        out[kBz2NavRow] = stock[kStockNavRow];
        outSatIdx = kBz2SatelliteRow;
        outNavIdx = kBz2NavRow;
    }

    // Returns true if this ModeList belongs to a producer, armory, or
    // construction rig build page, which must keep its stock build slots.
    inline bool IsProducerOrBuildModeList(const ModeListData& list) noexcept
    {
        for (int s = 1; s < kModeSlotCount; ++s)
        {
            const uint32_t m = list.modes[s];
            if (m == kModeNone)
                continue;
            if (m > kModeLastNamed)
                return true; // GameObjectClass* build item
            if (m == kModePackUp || m == kModeBack || m == kModeCancel ||
                (m >= kModeArmoryCannons && m <= kModeArmorySpecials))
            {
                return true;
            }
        }
        return false;
    }

    // Remaps a unit command ModeList (slots 1..10) to BZ2 slot positions.
    // Returns false (and copies `in` unchanged) for producer/build menus.
    inline bool RemapUnitModeListToBz2(const ModeListData& in, ModeListData& out) noexcept
    {
        if (IsProducerOrBuildModeList(in))
        {
            out = in;
            return false;
        }

        out = {};
        out.modes[0] = in.modes[0];
        if (in.enableMask & 1u)
            out.enableMask |= 1u;
        out.selectedIndex = 0;

        // Collect all non-zero modes from slots 1..10 along with their original
        // enabled state and whether they were selected.
        struct Entry
        {
            uint32_t mode = 0;
            bool enabled = false;
            bool selected = false;
            bool placed = false;
        };
        Entry entries[10] = {};
        int count = 0;
        for (int s = 1; s < kModeSlotCount; ++s)
        {
            if (in.modes[s] != kModeNone)
            {
                entries[count].mode = in.modes[s];
                entries[count].enabled = ((in.enableMask >> s) & 1u) != 0;
                entries[count].selected = (in.selectedIndex == s);
                entries[count].placed = false;
                ++count;
            }
        }

        if (count == 0)
        {
            out = in;
            return false;
        }

        auto placeAt = [&](int entryIdx, int destSlot) {
            entries[entryIdx].placed = true;
            out.modes[destSlot] = entries[entryIdx].mode;
            if (entries[entryIdx].enabled)
                out.enableMask |= (1u << destSlot);
            if (entries[entryIdx].selected)
                out.selectedIndex = destSlot;
        };

        auto findUnplaced = [&](uint32_t mode) -> int {
            for (int i = 0; i < count; ++i)
            {
                if (!entries[i].placed && entries[i].mode == mode)
                    return i;
            }
            return -1;
        };

        auto placeFirstOf = [&](int destSlot, std::initializer_list<uint32_t> candidates) {
            if (out.modes[destSlot] != kModeNone)
                return;
            for (uint32_t m : candidates)
            {
                const int idx = findUnplaced(m);
                if (idx >= 0)
                {
                    placeAt(idx, destSlot);
                    return;
                }
            }
        };

        // Fixed BZ2 muscle-memory slots:
        placeFirstOf(1, { kModeFollowMe, kModeGoTo });
        placeFirstOf(2, { kModeGoToNav });
        placeFirstOf(3, { kModeAttack, kModeScavenge, kModeLayMines, kModeDropOff, kModeGoToGeyser, kModeBuild });
        placeFirstOf(4, { kModeDefend });
        placeFirstOf(5, { kModePickMeUp });
        placeFirstOf(6, { kModeHunt });
        placeFirstOf(10, { kModeRecycle });

        // BZ1-specific extras placed cleanly in BZ2's open slots 7..9:
        placeFirstOf(7, { kModeGetRepair, kModeDropOff });
        placeFirstOf(8, { kModeGetReload });
        placeFirstOf(9, { kModeCloak, kModeDecloak, kModeFollowClose });

        // Place any remaining unplaced modes (e.g., unit with both Cloak and
        // FollowClose, or a mod-defined mode) into the first open slot in 7..9,
        // then 1..6.
        const int overflowOrder[] = { 7, 8, 9, 4, 5, 6, 1, 2, 3 };
        for (int i = 0; i < count; ++i)
        {
            if (entries[i].placed)
                continue;
            for (int dest : overflowOrder)
            {
                if (out.modes[dest] == kModeNone)
                {
                    placeAt(i, dest);
                    break;
                }
            }
        }

        return true;
    }

    // Case-insensitive ASCII comparison for 8-char ODF stems.
    inline bool OdfEqualsIgnoreCase(const char* a, const char* b) noexcept
    {
        if (!a || !b || a[0] == '\0' || b[0] == '\0')
            return false;
        while (*a && *b)
        {
            if (std::tolower(static_cast<unsigned char>(*a)) !=
                std::tolower(static_cast<unsigned char>(*b)))
                return false;
            ++a;
            ++b;
        }
        return *a == '\0' && *b == '\0';
    }

    // Picks an F1-F10 group for a new/ungrouped unit:
    //   1. First non-empty homogeneous group matching `odf` with count < 10.
    //   2. First empty group (count == 0).
    //   3. -1 if all 10 groups are occupied and none can accept it.
    inline int PickAutoGroupSlot(const char* odf,
                                 const char* const groupOdfs[kGroupCount],
                                 const bool groupHomogeneous[kGroupCount],
                                 const int groupCounts[kGroupCount]) noexcept
    {
        if (odf && odf[0] != '\0')
        {
            for (int g = 0; g < kGroupCount; ++g)
            {
                if (groupCounts[g] > 0 && groupCounts[g] < kMaxAutoGroupSize &&
                    groupHomogeneous[g] && OdfEqualsIgnoreCase(groupOdfs[g], odf))
                {
                    return g;
                }
            }
        }
        for (int g = 0; g < kGroupCount; ++g)
        {
            if (groupCounts[g] == 0)
                return g;
        }
        return -1;
    }

    enum class ToggleResult
    {
        NoOp,          // group is empty
        AddGroup,      // add group members to current selection (clearing base if baseSelected)
        DeselectGroup, // all group members were already selected -> remove them
    };

    struct HandleList
    {
        uint32_t handles[kGroupCapacity] = {};
        int count = 0;

        bool Contains(uint32_t h) const noexcept
        {
            for (int i = 0; i < count; ++i)
            {
                if (handles[i] == h)
                    return true;
            }
            return false;
        }

        bool AppendUnique(uint32_t h) noexcept
        {
            if (h == 0 || Contains(h) || count >= kGroupCapacity)
                return false;
            handles[count++] = h;
            return true;
        }

        void Remove(uint32_t h) noexcept
        {
            int dst = 0;
            for (int i = 0; i < count; ++i)
            {
                if (handles[i] != h)
                    handles[dst++] = handles[i];
            }
            count = dst;
        }
    };

    // BZ2 F1-F10 toggle semantics:
    // - If `group` is empty: NoOp.
    // - If `baseSelected` is true: replace selection with `group` (AddGroup).
    // - Else if EVERY member of `group` is already in `selection`: remove them
    //   from `selection` (DeselectGroup).
    // - Else: add all missing members of `group` to `selection` (AddGroup).
    inline ToggleResult ApplyGroupToggle(const HandleList& group,
                                         bool baseSelected,
                                         HandleList& selection) noexcept
    {
        if (group.count <= 0)
            return ToggleResult::NoOp;

        if (baseSelected)
        {
            selection = {};
            for (int i = 0; i < group.count; ++i)
                selection.AppendUnique(group.handles[i]);
            return ToggleResult::AddGroup;
        }

        bool allSelected = true;
        for (int i = 0; i < group.count; ++i)
        {
            if (!selection.Contains(group.handles[i]))
            {
                allSelected = false;
                break;
            }
        }

        if (allSelected)
        {
            for (int i = 0; i < group.count; ++i)
                selection.Remove(group.handles[i]);
            return ToggleResult::DeselectGroup;
        }

        for (int i = 0; i < group.count; ++i)
            selection.AppendUnique(group.handles[i]);
        return ToggleResult::AddGroup;
    }

    enum class MoveResult
    {
        NoOp,
        EnterSplitGroup, // nothing selected & target group non-empty
        Moved,           // selected units moved into target group
    };

    // BZ2 Ctrl+F1-F10 semantics:
    // - If `selection` is empty: EnterSplitGroup when targetGroup is non-empty.
    // - Otherwise: move every handle in `selection` out of any other group
    //   into `targetGroup` (no duplicates, capped at kGroupCapacity).
    inline MoveResult ApplyGroupMove(int targetGroup,
                                     const HandleList& selection,
                                     HandleList groups[kGroupCount]) noexcept
    {
        if (targetGroup < 0 || targetGroup >= kGroupCount)
            return MoveResult::NoOp;

        if (selection.count <= 0)
        {
            return groups[targetGroup].count > 0 ? MoveResult::EnterSplitGroup : MoveResult::NoOp;
        }

        for (int i = 0; i < selection.count; ++i)
        {
            const uint32_t h = selection.handles[i];
            if (h == 0)
                continue;
            for (int g = 0; g < kGroupCount; ++g)
            {
                if (g != targetGroup)
                    groups[g].Remove(h);
            }
            groups[targetGroup].AppendUnique(h);
        }
        return MoveResult::Moved;
    }
}
