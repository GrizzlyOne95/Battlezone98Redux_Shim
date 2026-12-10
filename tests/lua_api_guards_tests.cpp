#include "lua_api_guards.h"

#include <cstdint>
#include <cstring>
#include "test_check.h"

namespace
{
    using namespace BZROpenShim::LuaApiGuards;

    struct Arg
    {
        int type;
        int integer;
        const char* text;
    };
    struct FakeEngine
    {
        Arg args[5]; // 1-based
        uint32_t sig;
        bool pathExists;
        bool user;
        bool craft;
    };
    FakeEngine g;

    const Engine kFake = {
        [](void*, int i) { return g.args[i].type; },
        [](void*, int i) { return g.args[i].integer; },
        [](void*, int i) { return g.args[i].text; },
        [](const char*) { return g.pathExists; },
        [](void*, int) { return g.sig; },
        []() { return g.user; },
        [](void*, int) { return g.craft; },
    };

    const GuardRow& Row(const char* name)
    {
        for (const GuardRow& row : kGuards)
            if (std::strcmp(row.name, name) == 0)
                return row;
        CHECK(!"no such guard");
        return kGuards[0];
    }

    int Bad(const char* name) { return FirstBadArgument(Row(name), nullptr, kFake); }

    void Reset()
    {
        g = FakeEngine{};
        for (Arg& a : g.args)
            a = Arg{ -1, 0, nullptr };
        g.pathExists = true;
        g.user = true;
        g.craft = true;
    }

    void TestTeams()
    {
        Reset();
        CHECK(Bad("GetScrap") == 0); // missing argument: stock raises its own error
        for (int team : { 0, 1, 15 })
        {
            g.args[1].integer = team;
            CHECK(Bad("GetScrap") == 0);
        }
        for (int team : { -1, 16, 99, INT32_MIN, INT32_MAX })
        {
            g.args[1].integer = team;
            CHECK(Bad("GetScrap") == 1);
        }
        Reset();
        g.args[1].integer = 90;
        g.args[2].integer = 15;
        CHECK(Bad("GetTeamSlot") == 0);
        g.args[1].integer = 91;
        CHECK(Bad("GetTeamSlot") == 1);
        g.args[1].integer = 1;
        g.args[2].integer = 16;
        CHECK(Bad("GetTeamSlot") == 2);
        CHECK(Bad("Ally") == 2);
    }

    void TestStringsAndPaths()
    {
        Reset();
        CHECK(Bad("IsIn") == 2);
        g.args[2].text = "path_1";
        CHECK(Bad("IsIn") == 0);
        g.args[1].text = "path_1";
        CHECK(Bad("CameraPathPath") == 4);
        CHECK(Bad("CameraPath") == 0);
        g.pathExists = false;
        CHECK(Bad("CameraPath") == 1);
        CHECK(Bad("IsIn") == 0); // stock reports a missing path itself
        g.args[1].text = nullptr;
        CHECK(Bad("CameraPath") == 0); // stock raises its own error
    }

    void TestObjectTeams()
    {
        for (const char* name : { "BuildObject", "BuildObjectAtPortal", "SetTeamNum", "SetAIP" })
        {
            Reset();
            g.args[2].integer = 15;
            CHECK(Bad(name) == 0);
            g.args[2].integer = 16;
            CHECK(Bad(name) == 2);
            g.args[2].integer = -1;
            CHECK(Bad(name) == 2);
        }
        Reset();
        g.args[1].text = "a_plan_name_longer_than_its_field.aip";
        CHECK(Bad("SetAIP") == 0); // loads by full name; the copy is bounded instead
    }

    void TestCloaking()
    {
        for (const char* name : { "SetCloaked", "SetDecloaked", "EnableCloaking", "IsCloaked" })
        {
            Reset();
            CHECK(Bad(name) == 0);
            g.craft = false;
            CHECK(Bad(name) == 1);
        }
    }

    void TestClasses()
    {
        Reset();
        for (uint32_t sig : { 0u, kSigPortal })
        {
            g.sig = sig;
            CHECK(Bad("ActivatePortal") == 0);
        }
        g.sig = kSigTug;
        CHECK(Bad("ActivatePortal") == 1);
        CHECK(Bad("isPortalActive") == 1);
        CHECK(Bad("GetCargo") == 0);
        g.sig = kSigPortal;
        CHECK(Bad("GetCargo") == 1);
    }

    void TestNearestWithoutPlayer()
    {
        Reset();
        g.user = false;
        g.args[1].type = 2; // handle: stock compares with that object instead
        CHECK(Bad("GetNearestEnemy") == 0);
        for (int type : { kLuaString, kLuaUserdata })
        {
            g.args[1].type = type;
            CHECK(Bad("GetNearestEnemy") == 1);
            CHECK(Bad("GetNearestFriend") == 1);
        }
        g.user = true;
        CHECK(Bad("GetNearestEnemy") == 0);
    }

    void TestTable()
    {
        for (std::size_t i = 0; i < kGuardCount; ++i)
        {
            CHECK(std::strlen(kGuards[i].name) < 31);
            for (std::size_t j = i + 1; j < kGuardCount; ++j)
                CHECK(std::strcmp(kGuards[i].name, kGuards[j].name) != 0);
        }
    }

    void TestTimerOwner()
    {
        CockpitTimerOwner owner;
        CHECK(owner.ClockMayWrite());
        owner.Apply(Row("StartCockpitTimer").extra);
        CHECK(!owner.ClockMayWrite());
        owner.Apply(Row("GetScrap").extra);
        CHECK(!owner.ClockMayWrite());
        owner.Apply(Row("HideCockpitTimer").extra);
        CHECK(owner.ClockMayWrite());
        owner.Apply(Row("StartCockpitTimerUp").extra);
        owner.OnMissionStart();
        CHECK(owner.ClockMayWrite());
    }

    void TestPackedValues()
    {
        CHECK(IsUnreadablePackedValue(0xC0, 1));  // function
        CHECK(IsUnreadablePackedValue(0xE0, 1));  // userdata with no subtype
        CHECK(!IsUnreadablePackedValue(0xE1, 13)); // vector
        CHECK(!IsUnreadablePackedValue(0xE2, 15)); // matrix
        CHECK(!IsUnreadablePackedValue(0x00, 1));  // nil
        CHECK(!IsUnreadablePackedValue(0x21, 1));  // true
        CHECK(kPackedFalse == 0x20);
    }
}

int main()
{
    TestTeams();
    TestStringsAndPaths();
    TestObjectTeams();
    TestCloaking();
    TestClasses();
    TestNearestWithoutPlayer();
    TestTable();
    TestPackedValues();
    TestTimerOwner();
    return OpenShimTest::ExitCode();
}
