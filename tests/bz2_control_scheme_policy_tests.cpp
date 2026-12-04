// Unit tests for include/bz2_control_scheme_policy.h
#include "bz2_control_scheme_policy.h"

#include <cstdio>
#include <cstdlib>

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

    CHECK(out.modes[0] == kModeGoTo);
    CHECK(out.modes[1] == kModeFollowMe);
    CHECK(out.modes[2] == kModeGoToNav);
    CHECK(out.modes[3] == kModeAttack);
    CHECK(out.modes[4] == kModeDefend);
    CHECK(out.modes[5] == kModePickMeUp);
    CHECK(out.modes[6] == kModeHunt);
    CHECK(out.modes[7] == kModeGetRepair);
    CHECK(out.modes[8] == kModeGetReload);
    CHECK(out.modes[9] == kModeFollowClose);
    CHECK(out.modes[10] == kModeRecycle);

    // Enabled bits preserved at new positions.
    CHECK((out.enableMask & (1u << 4)) != 0); // Defend enabled
    CHECK((out.enableMask & (1u << 5)) == 0); // PickMeUp disabled
    CHECK((out.enableMask & (1u << 6)) != 0); // Hunt enabled
    CHECK((out.enableMask & (1u << 7)) == 0); // GetRepair disabled
    CHECK((out.enableMask & (1u << 10)) != 0); // Recycle enabled
    CHECK(out.selectedIndex == 4); // Defend moved 9 -> 4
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

int main()
{
    TestRootMenuMapping();
    TestUnitModeListRemapWingman();
    TestProducerBuildMenuUntouched();
    TestAutoGroupSlotSelection();
    TestGroupToggleAndMove();
    std::printf("bz2_control_scheme_policy_tests: PASS\n");
    return 0;
}
