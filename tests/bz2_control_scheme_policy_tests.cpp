// Unit tests for include/bz2_control_scheme_policy.h
#include "bz2_control_scheme_policy.h"

#include <cstdio>
#include <cstdlib>
#include <string>

using namespace BZROpenShim::Bz2ControlSchemePolicy;

#define CHECK(cond)                                                                      \
    do                                                                                   \
    {                                                                                    \
        if (!(cond))                                                                     \
        {                                                                                \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
            std::exit(1);                                                                \
        }                                                                                \
    } while (0)

static void TestRootMenuMapping()
{
    MenuItemEntry stock[kRootMenuCount] = {
        { 0x1000, 5, 14 },  // Offense
        { 0x1001, 15, 24 }, // Defense
        { 0x1002, 25, 34 }, // Utility
        { 0x1003, 35, 44 }, // Nav Beacons
        { 0x1004, 1, 1 },   // Recycler
        { 0x1005, 2, 2 },   // Factory
        { 0x1006, 3, 3 },   // Armory
        { 0x1007, 4, 4 },   // Constructor
        { 0x1008, -1, -1 }, // Satellite
    };

    MenuItemEntry bz2[kRootMenuCount] = {};
    int32_t satIdx = -1;
    int32_t navIdx = -1;
    BuildBz2RootMenu(stock, bz2, satIdx, navIdx);

    CHECK(bz2[0].namePtr == 0x1004 && bz2[0].minSlot == 1 && bz2[0].maxSlot == 1);   // 1 Recycler
    CHECK(bz2[1].namePtr == 0x1005 && bz2[1].minSlot == 2 && bz2[1].maxSlot == 2);   // 2 Factory
    CHECK(bz2[2].namePtr == 0x1006 && bz2[2].minSlot == 3 && bz2[2].maxSlot == 3);   // 3 Armory
    CHECK(bz2[3].namePtr == 0x1008 && bz2[3].minSlot == -1 && bz2[3].maxSlot == -1); // 4 Satellite
    CHECK(bz2[4].namePtr == 0x1003 && bz2[4].minSlot == 35 && bz2[4].maxSlot == 44); // 5 Nav Beacons
    CHECK(satIdx == 3);
    CHECK(navIdx == 4);

    for (int i = 5; i < kRootMenuCount; ++i)
    {
        CHECK(bz2[i].namePtr == 0);
        CHECK(bz2[i].minSlot > bz2[i].maxSlot); // never calls GetSlot
    }
}

static void TestUnitModeListRemapWingman()
{
    // Stock Wingman: 1=FollowMe, 2=GoToNav, 3=Attack, 4=PickMeUp, 5=GetRepair,
    // 6=GetReload, 7=Hunt, 8=FollowClose, 9=Defend, 10=Recycle.
    ModeListData in = {};
    in.modes[0] = kModeGoTo;
    in.modes[1] = kModeFollowMe;
    in.modes[2] = kModeGoToNav;
    in.modes[3] = kModeAttack;
    in.modes[4] = kModePickMeUp;
    in.modes[5] = kModeGetRepair;
    in.modes[6] = kModeGetReload;
    in.modes[7] = kModeHunt;
    in.modes[8] = kModeFollowClose;
    in.modes[9] = kModeDefend;
    in.modes[10] = kModeRecycle;
    in.enableMask = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 7) | (1u << 9) | (1u << 10);
    in.selectedIndex = 9; // Defend

    ModeListData out = {};
    CHECK(RemapUnitModeListToBz2(in, out));

    // BZ2 Craft list: 1 Go, 2 Go To Nav, 3 Attack, 4 Hold, 5 Pick Me Up,
    // 6 Hunt, 0 Recycle; BZ98-only extras in 7, 8, then 9.
    CHECK(out.modes[0] == kModeGoTo);
    CHECK(out.modes[1] == kModeGoTo);
    CHECK(out.modes[2] == kModeGoToNav);
    CHECK(out.modes[3] == kModeAttack);
    CHECK(out.modes[4] == kModeDefend);
    CHECK(out.modes[5] == kModePickMeUp);
    CHECK(out.modes[6] == kModeHunt);
    CHECK(out.modes[7] == kModeFollowMe);
    CHECK(out.modes[8] == kModeGetRepair);
    CHECK(out.modes[9] == kModeGetReload);
    CHECK(out.modes[10] == kModeRecycle);
    // Ten commands plus Go exceed ten key slots: Follow Close (lowest extra
    // priority) has no slot left.
    for (int s = 1; s < kModeSlotCount; ++s)
        CHECK(out.modes[s] != kModeFollowClose);

    // Enabled bits preserved at new positions.
    CHECK((out.enableMask & (1u << 1)) != 0); // Go copied from slot 0
    CHECK((out.enableMask & (1u << 4)) != 0); // Defend enabled
    CHECK((out.enableMask & (1u << 5)) == 0); // PickMeUp disabled
    CHECK((out.enableMask & (1u << 6)) != 0); // Hunt enabled
    CHECK((out.enableMask & (1u << 7)) != 0); // FollowMe enabled
    CHECK((out.enableMask & (1u << 8)) == 0); // GetRepair disabled
    CHECK((out.enableMask & (1u << 10)) != 0); // Recycle enabled
    CHECK(out.selectedIndex == 4); // Defend moved 9 -> 4
}

static void TestUnitModeListRemapHovercraftAndRoles()
{
    // Stock hovercraft: 1 FollowMe, 2 GoToNav, 3 Attack, 4 PickMeUp,
    // 5 GetRepair, 6 GetReload, 7 Cloak, 10 Recycle.
    ModeListData in = {};
    in.modes[0] = kModeGoTo;
    in.modes[1] = kModeFollowMe;
    in.modes[2] = kModeGoToNav;
    in.modes[3] = kModeAttack;
    in.modes[4] = kModePickMeUp;
    in.modes[5] = kModeGetRepair;
    in.modes[6] = kModeGetReload;
    in.modes[7] = kModeCloak;
    in.modes[10] = kModeRecycle;
    in.enableMask = 0x7FFu;

    ModeListData out = {};
    CHECK(RemapUnitModeListToBz2(in, out));
    CHECK(out.modes[1] == kModeGoTo);
    CHECK(out.modes[2] == kModeGoToNav);
    CHECK(out.modes[3] == kModeAttack);
    CHECK(out.modes[5] == kModePickMeUp);
    CHECK(out.modes[7] == kModeFollowMe); // never displaces Go in slot 1
    CHECK(out.modes[8] == kModeGetRepair);
    CHECK(out.modes[9] == kModeGetReload);
    CHECK(out.modes[4] == kModeCloak);    // overflow into a free BZ2 slot
    CHECK(out.modes[6] == kModeNone);
    CHECK(out.modes[10] == kModeRecycle);

    // Class role goes to slot 3.
    const uint32_t roles[] = { kModeScavenge, kModeLayMines, kModeDropOff, kModeGoToGeyser };
    for (uint32_t role : roles)
    {
        ModeListData r = {};
        r.modes[0] = kModeGoTo;
        r.modes[1] = kModeFollowMe;
        r.modes[2] = kModeGoToNav;
        r.modes[3] = role;
        r.modes[10] = kModeRecycle;
        r.enableMask = 0x7FFu;
        ModeListData ro = {};
        CHECK(RemapUnitModeListToBz2(r, ro));
        CHECK(ro.modes[1] == kModeGoTo);
        CHECK(ro.modes[3] == role);
        CHECK(ro.modes[7] == kModeFollowMe);
        CHECK(ro.modes[8] == kModeNone);
        CHECK(ro.modes[10] == kModeRecycle);
    }
}

static void TestProducerBuildMenuUntouched()
{
    ModeListData in = {};
    in.modes[1] = 0x01234560; // GameObjectClass*
    in.modes[2] = 0x01234900;
    in.modes[10] = kModePackUp;
    in.enableMask = (1u << 1) | (1u << 10);

    ModeListData out = {};
    CHECK(!RemapUnitModeListToBz2(in, out));
    CHECK(out.modes[1] == in.modes[1]);
    CHECK(out.modes[10] == kModePackUp);

    // Armory category menu also untouched.
    ModeListData armory = {};
    armory.modes[6] = kModeArmoryCannons;
    armory.modes[7] = kModeArmoryRockets;
    armory.modes[10] = kModeCancel;
    CHECK(!RemapUnitModeListToBz2(armory, out));
    CHECK(out.modes[6] == kModeArmoryCannons);
}

static void TestAutoGroupSlotSelection()
{
    const char* odfs[kGroupCount] = { "avtank", "avscav", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
    bool homo[kGroupCount] = { true, true, true, true, true, true, true, true, true, true };
    int counts[kGroupCount] = { 3, 2, 0, 0, 0, 0, 0, 0, 0, 0 };

    // Matches existing Tank group (case-insensitive).
    CHECK(PickAutoGroupSlot("AVTANK", odfs, homo, counts) == 0);
    // New type gets first empty group (F3 = index 2).
    CHECK(PickAutoGroupSlot("avturr", odfs, homo, counts) == 2);
    // Full group (10) spills into first empty group.
    counts[0] = 10;
    CHECK(PickAutoGroupSlot("avtank", odfs, homo, counts) == 2);
    // Team slot gating: Constructor + Offense + Defense + Utility = 4..34.
    CHECK(!IsAutoGroupableTeamSlot(0));
    CHECK(!IsAutoGroupableTeamSlot(1));
    CHECK(!IsAutoGroupableTeamSlot(3));
    CHECK(IsAutoGroupableTeamSlot(4));
    CHECK(IsAutoGroupableTeamSlot(5));
    CHECK(IsAutoGroupableTeamSlot(34));
    CHECK(!IsAutoGroupableTeamSlot(35));
}

static void TestGroupToggleAndMove()
{
    HandleList groups[kGroupCount] = {};
    groups[0].AppendUnique(101);
    groups[0].AppendUnique(102);
    groups[1].AppendUnique(201);

    HandleList sel = {};
    // Press F1: selects group 0.
    CHECK(ApplyGroupToggle(groups[0], false, sel) == ToggleResult::AddGroup);
    CHECK(sel.count == 2 && sel.Contains(101) && sel.Contains(102));

    // Press F2: ADDS group 1 (BZ2 additive toggle).
    CHECK(ApplyGroupToggle(groups[1], false, sel) == ToggleResult::AddGroup);
    CHECK(sel.count == 3 && sel.Contains(101) && sel.Contains(102) && sel.Contains(201));

    // Press F1 again: DESELECTS group 0, keeping group 1.
    CHECK(ApplyGroupToggle(groups[0], false, sel) == ToggleResult::DeselectGroup);
    CHECK(sel.count == 1 && sel.Contains(201));

    // Ctrl+F3 with selection {201}: moves 201 from group 1 -> group 2.
    CHECK(ApplyGroupMove(2, sel, groups) == MoveResult::Moved);
    CHECK(groups[1].count == 0);
    CHECK(groups[2].count == 1 && groups[2].Contains(201));

    // Ctrl+F1 with empty selection: enters split group.
    HandleList empty = {};
    CHECK(ApplyGroupMove(0, empty, groups) == MoveResult::EnterSplitGroup);
    CHECK(ApplyGroupMove(1, empty, groups) == MoveResult::NoOp); // group 1 is now empty

    // Pressing F1 while a base building is selected switches cleanly to group 0.
    HandleList baseSel = {};
    baseSel.AppendUnique(999);
    CHECK(ApplyGroupToggle(groups[0], true, baseSel) == ToggleResult::AddGroup);
    CHECK(baseSel.count == 2 && baseSel.Contains(101) && !baseSel.Contains(999));
}

static int CountOccurrences(const std::string& hay, const std::string& needle)
{
    int n = 0;
    for (size_t pos = hay.find(needle); pos != std::string::npos; pos = hay.find(needle, pos + 1))
        ++n;
    return n;
}

static void TestBuildBz2InputMap()
{
    // Mixed EOLs like the shipped input.map.
    const std::string in =
        "# BATTLEZONE\r\n"
        "cmd_multi {\r\n\t+ keyboard\tControl\r\n\t- program\tEditMode\r\n}\r\n"
        "\n"
        "center_recycler {\n\t+ keyboard\tR\n\t+ program\tControlMode\n}\n"
        "menu_cycle {\n\t+ keyboard\tLeftShift\n\t- program\tEditMode\n}\n"
        "group_select_6 {\n\t+ keyboard\tF7\n\t- keyboard\tLeftShift\n}\n"
        "pitch_up {\n\t+ keyboard C\n\t- program\tEditMode\n}\n"
        "weapon_link {\n\t+ keyboard\tL\n\t- program\tEditMode\n}\n"
        "weapon_select_0 {\n\t+ keyboard\tF8\n\t- keyboard\tLeftShift\n}\n"
        "weapon_select_3 {\n\t+ keyboard\tF11\n\t- keyboard\tLeftShift\n}\n"
        "deploy {\n\t+ keyboard\tK\n\t- program\tEditMode\n}\n"
        "deploy {\n\t+ joystick\tButton5\n}\n"
        "drop_beacon {\n\t+ keyboard\tP\n\t- program\tEditMode\n}\n"
        "cycle_beacon {\n\t+ keyboard\tN\n\t- program\tEditMode\n}\n";

    const std::string out = BuildBz2InputMapText(in);

    CHECK(out.compare(0, 9, "# Generat") == 0);
    CHECK(out.find("\r\n# BATTLEZONE\r\n") != std::string::npos);
    // R is the BZ2 radar key (gamekey_bz2.map); Center Recycler moves to X.
    CHECK(out.find("center_recycler {\r\n\t+ keyboard\tX\r\n\t+ program\tControlMode\r\n\t- program\tEditMode\r\n}") !=
          std::string::npos);
    CHECK(CountOccurrences(out, "center_recycler {") == 1);
    // Untouched blocks stay byte-identical.
    CHECK(out.find("weapon_select_3 {\n\t+ keyboard\tF11\n") != std::string::npos);
    CHECK(out.find("group_select_6 {\n\t+ keyboard\tF7\n") != std::string::npos);

    CHECK(out.find("cmd_multi {\r\n\t+ keyboard\tLeftShift\r\n\t- program\tEditMode\r\n}") != std::string::npos);
    CHECK(out.find("Control\r\n") == std::string::npos);
    CHECK(out.find("menu_cycle") == std::string::npos);
    CHECK(out.find("weapon_select_0") == std::string::npos);
    CHECK(out.find("pitch_up {\r\n\t+ keyboard\tUpArrow\r\n") != std::string::npos);
    CHECK(out.find("weapon_link {\r\n\t+ keyboard\tK\r\n") != std::string::npos);
    CHECK(out.find("deploy {\r\n\t+ keyboard\tC\r\n\t- program\tControlMode\r\n") != std::string::npos);
    CHECK(CountOccurrences(out, "deploy {") == 1); // later deploy blocks dropped
    CHECK(out.find("Button5") == std::string::npos);
    CHECK(out.find("drop_beacon {\n\t+ keyboard\tP\n") != std::string::npos);
    CHECK(out.find("drop_beacon {\r\n\t+ keyboard\tN\r\n\t- keyboard\tLeftShift\r\n") != std::string::npos);
    CHECK(out.find("cycle_beacon {\r\n\t+ keyboard\tN\r\n\t+ keyboard\tLeftShift\r\n") != std::string::npos);

    // group_select_7..9 inserted right after group_select_6, in order.
    const size_t g6 = out.find("group_select_6 {");
    const size_t g7 = out.find("group_select_7 {\r\n\t+ keyboard\tF8\r\n\t- keyboard\tLeftShift\r\n}");
    const size_t g8 = out.find("group_select_8 {\r\n\t+ keyboard\tF9\r\n");
    const size_t g9 = out.find("group_select_9 {\r\n\t+ keyboard\tF10\r\n");
    const size_t pu = out.find("pitch_up {");
    CHECK(g6 != std::string::npos && g7 != std::string::npos && g8 != std::string::npos && g9 != std::string::npos);
    CHECK(g6 < g7 && g7 < g8 && g8 < g9 && g9 < pu);

    // Missing commands are appended; existing group_select_7 is kept as-is.
    const std::string minimal =
        "group_select_7 {\n\t+ keyboard\tF12\n}\n";
    const std::string out2 = BuildBz2InputMapText(minimal);
    CHECK(out2.find("group_select_7 {\n\t+ keyboard\tF12\n}\n") != std::string::npos);
    CHECK(CountOccurrences(out2, "group_select_7 {") == 1);
    CHECK(out2.find("group_select_8 {\n\t+ keyboard\tF9\n") != std::string::npos);
    CHECK(out2.find("cmd_multi {\n\t+ keyboard\tLeftShift\n") != std::string::npos);
    CHECK(out2.find("drop_beacon {\n\t+ keyboard\tN\n") != std::string::npos);

    // Idempotent on its own output except for the header.
    const std::string again = BuildBz2InputMapText(out);
    CHECK(CountOccurrences(again, "group_select_7 {") == 1);
    CHECK(CountOccurrences(again, "cmd_multi {") == 1);
}

static void TestBuildBz2GameKeyMap()
{
    // Shape of the shipped gamekey.map: CRLF, tabs, no EOL on the last line.
    const std::string in =
        "#  BattleZone 98 Redux Keyboard Mapping File\r\n"
        "CHAT_SENDTOALL\t\t\t\tENTER\r\n"
        "CHAT_SENDTOALL\t\t\t\t`\r\n"
        "CHAT_SENDTOALL\t\t\t\tCTRL+C\r\n"
        "RADAR_TOGGLE\t\t\t\tCAPS\r\n"
        "TOGGLE_FPS\t\t\t\t\tCTRL+R\r\n"
        "REPEAT_AUDIO\t\t\t\tR\r\n"
        "UNALLIE_TOGGLE\t\t\t\tU";

    const std::string out = BuildBz2GameKeyMapText(in);
    CHECK(out.compare(0, 9, "# Generat") == 0);
    CHECK(out.find("\r\n#  BattleZone 98 Redux Keyboard Mapping File\r\n") != std::string::npos);
    CHECK(out.find("CHAT_SENDTOALL\t\t\t\tENTER\r\n") != std::string::npos);
    CHECK(out.find("CHAT_SENDTOALL\t\t\t\tCTRL+C\r\n") != std::string::npos);
    CHECK(out.find("`") == std::string::npos);
    CHECK(out.find("RADAR_TOGGLE\t\t\t\tCAPS\r\nRADAR_TOGGLE\t\t\t\tR\r\n") != std::string::npos);
    CHECK(out.find("TOGGLE_FPS\t\t\t\t\tCTRL+R\r\n") != std::string::npos);
    CHECK(out.find("REPEAT_AUDIO\t\t\t\tJ\r\n") != std::string::npos);
    CHECK(out.find("REPEAT_AUDIO\t\t\t\tR") == std::string::npos);
    const std::string tail = "\r\nUNALLIE_TOGGLE\t\t\t\tU"; // last line kept verbatim, no EOL added
    CHECK(out.size() > tail.size() && out.compare(out.size() - tail.size(), tail.size(), tail) == 0);

    // Player already uses J and R elsewhere: neither rule fires.
    const std::string custom =
        "RADAR_TOGGLE CAPS\n"
        "REPEAT_AUDIO R\n"
        "SCORE_TOGGLE J\n";
    const std::string out2 = BuildBz2GameKeyMapText(custom);
    CHECK(out2.find("REPEAT_AUDIO R\n") != std::string::npos);
    CHECK(out2.find("RADAR_TOGGLE\t\t\t\tR") == std::string::npos);

    // No RADAR_TOGGLE line at all: appended, with an EOL fixed up first.
    const std::string out3 = BuildBz2GameKeyMapText("SCORE_TOGGLE M");
    CHECK(out3.find("SCORE_TOGGLE M\r\nRADAR_TOGGLE\t\t\t\tR\r\n") != std::string::npos);
}

int main()
{
    TestRootMenuMapping();
    TestUnitModeListRemapWingman();
    TestUnitModeListRemapHovercraftAndRoles();
    TestProducerBuildMenuUntouched();
    TestAutoGroupSlotSelection();
    TestGroupToggleAndMove();
    TestBuildBz2InputMap();
    TestBuildBz2GameKeyMap();
    std::printf("bz2_control_scheme_policy_tests: PASS\n");
    return 0;
}
