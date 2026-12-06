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
//   * Unit command menu rows remapped to the BZ2 Craft list slots:
//     1 Go, 2 Go To Nav, 3 class role (Attack / Scavenge / Drop Off / Lay Mines /
//     Go To Geyser / Build), 4 Hold (Defend), 5 Pick Me Up, 6 Hunt, 9 empty
//     (BZ2 Bailout has no BZ98 equivalent), 0 Recycle. BZ98-only commands
//     (Follow Me, Get Repair, Get Reload, Cloak/Decloak, Follow Close) fill the
//     empty slots 7/8 first, then overflow. Producer/Armory/Constructor build
//     pages stay untouched.
//   * BuildBz2InputMapText / BuildBz2GameKeyMapText: derive input_bz2.map and
//     gamekey_bz2.map from the user's input.map and gamekey.map.

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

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

        // BZ2 Craft list slots (keys 1..9, 0 = slots 1..10):
        //   1 Go, 2 Go To Nav, 3 class role, 4 Hold, 5 Pick Me Up, 6 Hunt,
        //   7/8 empty, 9 Bailout (no BZ98 equivalent), 0 Recycle.
        placeFirstOf(1, { kModeGoTo });
        if (out.modes[1] == kModeNone && in.modes[0] == kModeGoTo)
        {
            // Stock keeps Go To only in the hidden default slot 0; BZ2 shows it
            // on key 1. Slot 0 keeps its copy so right-click orders still work.
            out.modes[1] = kModeGoTo;
            if (in.enableMask & 1u)
                out.enableMask |= (1u << 1);
        }
        placeFirstOf(2, { kModeGoToNav });
        placeFirstOf(3, { kModeAttack, kModeScavenge, kModeLayMines, kModeDropOff, kModeGoToGeyser, kModeBuild });
        placeFirstOf(4, { kModeDefend });
        placeFirstOf(5, { kModePickMeUp });
        placeFirstOf(6, { kModeHunt });
        placeFirstOf(10, { kModeRecycle });

        // BZ98-only commands go to the slots BZ2 leaves empty (7, 8), then
        // to slot 9 and any free BZ2 slot, never displacing a BZ2 command.
        const uint32_t extrasPriority[] = { kModeFollowMe, kModeGetRepair, kModeGetReload,
                                            kModeCloak, kModeDecloak, kModeFollowClose };
        const int overflowOrder[] = { 7, 8, 9, 4, 5, 6, 3, 2, 1 };
        auto placeOverflow = [&](int i) {
            for (int dest : overflowOrder)
            {
                if (out.modes[dest] == kModeNone)
                {
                    placeAt(i, dest);
                    return;
                }
            }
        };
        for (uint32_t m : extrasPriority)
        {
            const int idx = findUnplaced(m);
            if (idx >= 0)
                placeOverflow(idx);
        }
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
    // ---- input_bz2.map generation ------------------------------------------
    //
    // input.map syntax (engine ReadMappingTable): `name {` opens a block, each
    // body line is `<+|-> <device> <key>` (all lines in a block are ANDed),
    // `}` closes it; several blocks with the same name are ORed. `#` lines are
    // comments. Line endings in the shipped file are mixed, so every kept line
    // keeps its own EOL and inserted lines use the first line's EOL.

    struct InputMapBlockRule
    {
        const char* name;
        // Body lines without leading tab / EOL, e.g. "+ keyboard\tC".
        std::vector<const char*> body;
    };

    namespace InputMapDetail
    {
        struct Segment
        {
            std::string name;               // empty => plain line(s)
            std::vector<std::string> lines; // raw lines including EOL
        };

        inline std::string Trim(const std::string& s)
        {
            size_t b = 0;
            size_t e = s.size();
            while (b < e && std::isspace(static_cast<unsigned char>(s[b])))
                ++b;
            while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])))
                --e;
            return s.substr(b, e - b);
        }

        // "name {" -> name, else empty.
        inline std::string BlockOpenName(const std::string& rawLine)
        {
            const std::string t = Trim(rawLine);
            if (t.empty() || t[0] == '#' || t.back() != '{')
                return {};
            const std::string n = Trim(t.substr(0, t.size() - 1));
            if (n.empty())
                return {};
            for (char c : n)
            {
                if (std::isspace(static_cast<unsigned char>(c)))
                    return {};
            }
            return n;
        }

        inline std::vector<std::string> SplitLines(const std::string& text)
        {
            std::vector<std::string> out;
            size_t pos = 0;
            while (pos < text.size())
            {
                const size_t nlPos = text.find('\n', pos);
                if (nlPos == std::string::npos)
                {
                    out.push_back(text.substr(pos));
                    break;
                }
                out.push_back(text.substr(pos, nlPos + 1 - pos));
                pos = nlPos + 1;
            }
            return out;
        }

        inline std::vector<Segment> Parse(const std::string& text)
        {
            std::vector<Segment> segs;
            const std::vector<std::string> lines = SplitLines(text);
            for (size_t i = 0; i < lines.size(); ++i)
            {
                const std::string name = BlockOpenName(lines[i]);
                if (!name.empty())
                {
                    Segment blk;
                    blk.name = name;
                    blk.lines.push_back(lines[i]);
                    size_t j = i + 1;
                    bool closed = false;
                    for (; j < lines.size(); ++j)
                    {
                        blk.lines.push_back(lines[j]);
                        if (Trim(lines[j]) == "}")
                        {
                            closed = true;
                            break;
                        }
                    }
                    if (closed)
                    {
                        segs.push_back(std::move(blk));
                        i = j;
                        continue;
                    }
                    // Unterminated block: keep the rest verbatim.
                    blk.lines.clear();
                }
                Segment plain;
                plain.lines.push_back(lines[i]);
                segs.push_back(std::move(plain));
            }
            return segs;
        }

        // True if the block has a "+ keyboard <key>" line for `key`.
        inline bool BlockBindsKeyboard(const Segment& blk, const char* key)
        {
            for (size_t i = 1; i + 1 < blk.lines.size(); ++i)
            {
                const std::string t = Trim(blk.lines[i]);
                if (t.empty() || t[0] != '+')
                    continue;
                std::string rest = Trim(t.substr(1));
                if (rest.compare(0, 8, "keyboard") != 0)
                    continue;
                rest = Trim(rest.substr(8));
                if (rest == key)
                    return true;
            }
            return false;
        }

        inline std::string RenderBlock(const char* name, const std::vector<const char*>& body, const std::string& eol)
        {
            std::string s = std::string(name) + " {" + eol;
            for (const char* line : body)
                s += std::string("\t") + line + eol;
            s += "}" + eol;
            return s;
        }
    }

    // Derives the BZ2 Control Scheme key map from the user's input.map text.
    // Pure text transform; bindings the scheme does not touch stay verbatim.
    //   cmd_multi      -> LeftShift (was Control)
    //   deploy         -> C in cockpit (was K)
    //   weapon_link    -> K (was L; L becomes the native headlight toggle)
    //   pitch_up       -> UpArrow (was C)
    //   center_recycler -> X in command mode (was R; R is the BZ2 radar key)
    //   drop_beacon    -> + N (P kept)
    //   cycle_beacon   -> Shift+N (was N)
    //   menu_cycle     -> removed (was LeftShift; collides with cmd_multi)
    //   weapon_select_0..2 F8/F9/F10 -> removed; group_select_7..9 -> F8/F9/F10
    inline std::string BuildBz2InputMapText(const std::string& inputMapText)
    {
        using namespace InputMapDetail;
        std::vector<Segment> segs = Parse(inputMapText);

        std::string eol = "\r\n";
        if (!segs.empty() && !segs.front().lines.empty())
        {
            const std::string& first = segs.front().lines.front();
            if (first.size() >= 1 && first.back() == '\n')
                eol = (first.size() >= 2 && first[first.size() - 2] == '\r') ? "\r\n" : "\n";
        }

        const std::vector<InputMapBlockRule> replaceRules = {
            { "cmd_multi", { "+ keyboard\tLeftShift", "- program\tEditMode" } },
            { "deploy", { "+ keyboard\tC", "- program\tControlMode", "- program\tEditMode" } },
            { "weapon_link", { "+ keyboard\tK", "- program\tEditMode" } },
            { "pitch_up", { "+ keyboard\tUpArrow", "- program\tEditMode" } },
            { "cycle_beacon", { "+ keyboard\tN", "+ keyboard\tLeftShift", "- program\tEditMode" } },
            { "center_recycler", { "+ keyboard\tX", "+ program\tControlMode", "- program\tEditMode" } },
        };
        const std::vector<InputMapBlockRule> addRules = {
            { "drop_beacon", { "+ keyboard\tN", "- keyboard\tLeftShift", "- program\tEditMode" } },
        };
        const char* const groupKeys[3] = { "F8", "F9", "F10" };

        std::vector<Segment> out;
        out.reserve(segs.size() + 8);
        std::vector<bool> replaced(replaceRules.size(), false);
        std::vector<bool> added(addRules.size(), false);
        bool haveGroup[3] = { false, false, false };
        for (const Segment& seg : segs)
        {
            for (int g = 0; g < 3; ++g)
            {
                if (seg.name == "group_select_" + std::to_string(7 + g))
                    haveGroup[g] = true;
            }
        }
        size_t lastGroupSelect = std::string::npos;

        auto blockSegment = [&](const char* name, const std::vector<const char*>& body) {
            Segment blk;
            blk.name = name;
            blk.lines = SplitLines(RenderBlock(name, body, eol));
            return blk;
        };

        for (const Segment& seg : segs)
        {
            if (seg.name.empty())
            {
                out.push_back(seg);
                continue;
            }

            bool handled = false;
            for (size_t r = 0; r < replaceRules.size(); ++r)
            {
                if (seg.name == replaceRules[r].name)
                {
                    if (!replaced[r])
                    {
                        out.push_back(blockSegment(replaceRules[r].name, replaceRules[r].body));
                        replaced[r] = true;
                    }
                    handled = true; // later blocks of the same command are dropped
                    break;
                }
            }
            if (handled)
                continue;

            if (seg.name == "menu_cycle")
                continue;

            if (seg.name == "weapon_select_0" || seg.name == "weapon_select_1" || seg.name == "weapon_select_2")
            {
                bool bindsGroupKey = false;
                for (const char* k : groupKeys)
                    bindsGroupKey = bindsGroupKey || BlockBindsKeyboard(seg, k);
                if (bindsGroupKey)
                    continue;
            }

            out.push_back(seg);
            if (seg.name.compare(0, 13, "group_select_") == 0)
                lastGroupSelect = out.size() - 1;

            for (size_t r = 0; r < addRules.size(); ++r)
            {
                if (!added[r] && seg.name == addRules[r].name)
                {
                    Segment sep;
                    sep.lines.push_back(eol);
                    out.push_back(sep);
                    out.push_back(blockSegment(addRules[r].name, addRules[r].body));
                    added[r] = true;
                }
            }
        }

        // group_select_7..9 after the last existing group_select block (or at end).
        std::vector<Segment> groupBlocks;
        for (int g = 0; g < 3; ++g)
        {
            if (haveGroup[g])
                continue;
            const std::string name = "group_select_" + std::to_string(7 + g);
            Segment sep;
            sep.lines.push_back(eol);
            groupBlocks.push_back(sep);
            Segment blk;
            blk.name = name;
            blk.lines = SplitLines(RenderBlock(name.c_str(), { "+ keyboard\t", "- keyboard\tLeftShift" }, eol));
            blk.lines[1] = std::string("\t+ keyboard\t") + groupKeys[g] + eol;
            groupBlocks.push_back(std::move(blk));
        }
        if (!groupBlocks.empty())
        {
            const size_t at = (lastGroupSelect == std::string::npos) ? out.size() : lastGroupSelect + 1;
            out.insert(out.begin() + static_cast<std::ptrdiff_t>(at), groupBlocks.begin(), groupBlocks.end());
        }

        std::vector<Segment> tail;
        for (size_t r = 0; r < replaceRules.size(); ++r)
        {
            if (!replaced[r])
                tail.push_back(blockSegment(replaceRules[r].name, replaceRules[r].body));
        }
        for (size_t r = 0; r < addRules.size(); ++r)
        {
            if (!added[r])
                tail.push_back(blockSegment(addRules[r].name, addRules[r].body));
        }

        std::string result = "# Generated by OpenShim BZ2 Control Scheme from input.map." + eol +
                             "# Used instead of input.map while [Gameplay] Bz2ControlScheme is on." + eol +
                             "# Options > Controls > Reset rebuilds it; OpenShim never overwrites it otherwise." + eol;
        for (const Segment& seg : out)
        {
            for (const std::string& line : seg.lines)
                result += line;
        }
        if (!tail.empty())
        {
            if (!result.empty() && result.back() != '\n')
                result += eol;
            for (const Segment& seg : tail)
            {
                result += eol;
                for (const std::string& line : seg.lines)
                    result += line;
            }
        }
        return result;
    }

    namespace GameKeyMapDetail
    {
        inline std::string Upper(std::string s)
        {
            for (char& c : s)
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            return s;
        }

        // "<ACTION> <chord>" -> true with both tokens and the chord's span in
        // `raw`; blank and '#' lines -> false.
        inline bool SplitLine(const std::string& raw, std::string& action, std::string& chord,
                              size_t& chordStart, size_t& chordEnd)
        {
            const std::string t = InputMapDetail::Trim(raw);
            if (t.empty() || t[0] == '#')
                return false;
            size_t a = 0;
            while (a < raw.size() && std::isspace(static_cast<unsigned char>(raw[a])))
                ++a;
            size_t b = a;
            while (b < raw.size() && !std::isspace(static_cast<unsigned char>(raw[b])))
                ++b;
            size_t c = b;
            while (c < raw.size() && (raw[c] == ' ' || raw[c] == '\t'))
                ++c;
            size_t d = c;
            while (d < raw.size() && !std::isspace(static_cast<unsigned char>(raw[d])))
                ++d;
            if (c >= d)
                return false;
            action = Upper(raw.substr(a, b - a));
            chord = raw.substr(c, d - c);
            chordStart = c;
            chordEnd = d;
            return true;
        }
    }

    // Derives the BZ2 Control Scheme game-key map from the user's gamekey.map.
    // Line edits only; every other line stays verbatim:
    //   RADAR_TOGGLE     -> also R (BZ2 radar key; Caps kept)
    //   REPEAT_AUDIO R   -> J (R is the radar key now)
    //   CHAT_SENDTOALL ` -> removed (` is Select Single; Enter and Ctrl+C still chat)
    // A rule is skipped when the player already bound its target key elsewhere.
    inline std::string BuildBz2GameKeyMapText(const std::string& gameKeyMapText)
    {
        using namespace GameKeyMapDetail;
        const std::vector<std::string> lines = InputMapDetail::SplitLines(gameKeyMapText);

        std::string eol = "\r\n";
        if (!lines.empty() && !lines.front().empty() && lines.front().back() == '\n')
            eol = (lines.front().size() >= 2 && lines.front()[lines.front().size() - 2] == '\r') ? "\r\n" : "\n";

        // Upper-cased chord of a binding line, or empty.
        auto lineChord = [](const std::string& line, std::string& action) -> std::string {
            std::string chord;
            size_t cs = 0;
            size_t ce = 0;
            if (!SplitLine(line, action, chord, cs, ce))
                return {};
            return Upper(chord);
        };
        auto keyBound = [&](const char* key, const char* exceptAction) {
            for (const std::string& line : lines)
            {
                std::string action;
                if (lineChord(line, action) != key)
                    continue;
                if (exceptAction && action == exceptAction)
                    continue;
                return true;
            }
            return false;
        };

        const bool moveRepeatAudio = !keyBound("J", nullptr);
        // R is free once the stock REPEAT_AUDIO line has moved to J.
        const bool addRadarR = !keyBound("R", moveRepeatAudio ? "REPEAT_AUDIO" : nullptr);

        size_t lastRadar = std::string::npos;
        for (size_t i = 0; i < lines.size(); ++i)
        {
            std::string action;
            if (!lineChord(lines[i], action).empty() && action == "RADAR_TOGGLE")
                lastRadar = i;
        }

        std::string result = "# Generated by OpenShim BZ2 Control Scheme from gamekey.map." + eol +
                             "# Used instead of gamekey.map while [Gameplay] Bz2ControlScheme is on." + eol +
                             "# Options > Controls > Reset rebuilds it; OpenShim never overwrites it otherwise." + eol;
        const std::string radarLine = "RADAR_TOGGLE\t\t\t\tR" + eol;
        auto endLine = [&]() {
            if (!result.empty() && result.back() != '\n')
                result += eol;
        };
        for (size_t i = 0; i < lines.size(); ++i)
        {
            const std::string& line = lines[i];
            std::string action;
            std::string chord;
            size_t cs = 0;
            size_t ce = 0;
            const bool binding = SplitLine(line, action, chord, cs, ce);
            if (binding && action == "CHAT_SENDTOALL" && chord == "`")
                continue;
            if (binding && moveRepeatAudio && action == "REPEAT_AUDIO" && Upper(chord) == "R")
                result += line.substr(0, cs) + "J" + line.substr(ce);
            else
                result += line;
            if (i == lastRadar && addRadarR)
            {
                endLine();
                result += radarLine;
            }
        }
        if (lastRadar == std::string::npos && addRadarR)
        {
            endLine();
            result += radarLine;
        }
        return result;
    }
}
