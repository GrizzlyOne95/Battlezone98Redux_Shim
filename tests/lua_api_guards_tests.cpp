#include "lua_api_guards.h"

#include <cstdint>
#include <cstring>
#include <vector>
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
        bool powerup;
    };
    FakeEngine g;

    const Engine kFake = {
        [](void*, int i) { return g.args[i].type; },
        [](void*, int i) { return g.args[i].integer; },
        [](void*, int i) { return g.args[i].text; },
        [](const char*) { return g.pathExists; },
        [](void*, int) { return g.sig; },
        []() { return g.user; },
        [](void*, int) { return g.powerup; },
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
        for (const char* name : { "SetTeamNum", "SetAIP" })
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

    void TestWeaponSlots()
    {
        Reset();
        g.args[2].integer = 4;
        CHECK(Bad("GetWeaponClass") == 0);
        for (int slot : { -32, 5, 32 })
        {
            g.args[2].integer = slot;
            CHECK(Bad("GetWeaponClass") == 2);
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

    void TestDeletedObjectAndPowerups()
    {
        Reset();
        CHECK(Bad("SetIndependence") == 0);
        g.powerup = true;
        CHECK(Bad("SetIndependence") == 1);
        for (const char* name : { "GetOdf", "GetLabel", "GetTeamNum", "GetPosition" })
        {
            CHECK(Row(name).extra == Extra::ReadDeleted);
            CHECK(Bad(name) == 0);
        }
        // Scripts use these in DeleteObject to tell killed from removed.
        for (const GuardRow& row : kGuards)
            for (const char* name : { "IsValid", "IsAlive", "IsCraft", "RemoveObject" })
                CHECK(std::strcmp(row.name, name) != 0);
    }

    void TestTextLimits()
    {
        for (const char* name : { "StartSound", "StopSound", "AudioMessage" })
        {
            CHECK(MaxTextLength(Row(name).extra) == 15);
            CHECK(TextArgIndex(Row(name).extra) == 1);
        }
        for (const char* name : { "SetName", "SetObjectiveName" })
        {
            CHECK(MaxTextLength(Row(name).extra) == 31);
            CHECK(TextArgIndex(Row(name).extra) == 2);
        }
        CHECK(MaxTextLength(Row("SetLabel").extra) == 39);
        CHECK(TextArgIndex(Row("SetLabel").extra) == 2);
        CHECK(MaxTextLength(Row("DisplayMessage").extra) == 1023);
        CHECK(TextArgIndex(Row("DisplayMessage").extra) == 1);
        CHECK(MaxTextLength(Row("MakeExplosion").extra) == 0);
        CHECK(MaxTextLength(Row("GetScrap").extra) == 0);
    }

    void TestUtf8FitLength()
    {
        CHECK(Utf8FitLength(nullptr, 5, 3) == 0);
        CHECK(Utf8FitLength("", 0, 31) == 0);
        CHECK(Utf8FitLength("abc", 3, 0) == 0);
        CHECK(Utf8FitLength("abc", 3, 3) == 3);
        CHECK(Utf8FitLength("abc", 3, 31) == 3);

        // Issue #1969 exact repro strings (34 and 36 ASCII bytes -> 31).
        const char* qsg = "Locker: QSG-4 quad shotgun (yours)";
        CHECK(std::strlen(qsg) == 34);
        CHECK(Utf8FitLength(qsg, std::strlen(qsg), 31) == 31);

        // 2-byte UTF-8 ("ab\xC3\xA9" = "abé", 4 bytes)
        const char* two = "ab\xC3\xA9x";
        CHECK(Utf8FitLength(two, 5, 3) == 2); // would split é
        CHECK(Utf8FitLength(two, 5, 4) == 4); // keeps é whole

        // 3-byte UTF-8 ("a\xE2\x80\x94" = "a—", 4 bytes)
        const char* three = "a\xE2\x80\x94x";
        CHECK(Utf8FitLength(three, 5, 2) == 1);
        CHECK(Utf8FitLength(three, 5, 3) == 1);
        CHECK(Utf8FitLength(three, 5, 4) == 4);

        // 4-byte UTF-8 ("a\xF0\x9F\x98\x80" = "a😀", 5 bytes)
        const char* four = "a\xF0\x9F\x98\x80x";
        CHECK(Utf8FitLength(four, 6, 2) == 1);
        CHECK(Utf8FitLength(four, 6, 3) == 1);
        CHECK(Utf8FitLength(four, 6, 4) == 1);
        CHECK(Utf8FitLength(four, 6, 5) == 5);

        // 4-byte sequence at index 0 with maxBytes < 4 -> 0 (not partial)
        const char* leadFour = "\xF0\x9F\x98\x80";
        CHECK(Utf8FitLength(leadFour, 4, 2) == 0);

        // Invalid / legacy single-byte high bytes keep maxBytes instead of emptying.
        const char* latin1 = "\x80\x80\x80\x80\x80";
        CHECK(Utf8FitLength(latin1, 5, 2) == 2);
        CHECK(Utf8FitLength(latin1, 5, 4) == 4);
    }

    void TestTimerOwner()
    {
        CockpitTimerOwner owner;
        CHECK(owner.ClockMayWrite());
        owner.Apply(Row("StartCockpitTimer").extra, 60);
        CHECK(!owner.ClockMayWrite());
        owner.Apply(Row("GetScrap").extra);
        CHECK(!owner.ClockMayWrite());
        owner.Apply(Row("HideCockpitTimer").extra);
        CHECK(owner.ClockMayWrite());
        owner.Apply(Row("StartCockpitTimerUp").extra);
        owner.OnMissionStart();
        CHECK(owner.ClockMayWrite());

        // BZP shows the timer with StartCockpitTimer(0) and lets the match clock run it.
        owner.Apply(Row("StartCockpitTimer").extra, 0);
        CHECK(owner.ClockMayWrite());
        owner.Apply(Row("StartCockpitTimer").extra, 300);
        CHECK(!owner.ClockMayWrite());
        // A 0 countdown after a real one leaves the script's timer in place.
        owner.Apply(Row("StartCockpitTimer").extra, 0);
        CHECK(!owner.ClockMayWrite());
        owner.OnMissionStart();
        owner.Apply(Row("StartCockpitTimerUp").extra, 0);
        CHECK(!owner.ClockMayWrite());
    }

    // Every rejection raises a Lua error with a reason, except a missing local
    // player, which is a game state and reads nil.
    void TestRejections()
    {
        for (const GuardRow& row : kGuards)
            for (const ArgCheck& c : row.checks)
                if (c.check != Check::None && c.check != Check::LocalUser)
                {
                    CHECK(RaisesError(c.check));
                    CHECK(std::strcmp(RejectReason(c), "not usable") != 0);
                }
        CHECK(!RaisesError(Check::LocalUser));
        CHECK(std::strcmp(RejectReason(Row("GetScrap").checks[0]), "team number must be 0-15") == 0);
        CHECK(std::strcmp(RejectReason(Row("GetTeamSlot").checks[0]), "team slot must be 0-90") == 0);
        CHECK(std::strcmp(RejectReason(Row("GetWeaponClass").checks[0]), "weapon slot must be 0-4") == 0);
        CHECK(std::strcmp(RejectReason(Row("GetCargo").checks[0]), "object is not a tug") == 0);
        CHECK(std::strcmp(RejectReason(Row("ActivatePortal").checks[0]), "object is not a portal") == 0);

        Reset();
        g.args[1].integer = 1;
        g.args[2].integer = 16;
        const ArgCheck* bad = FirstFailedCheck(Row("GetTeamSlot"), nullptr, kFake);
        CHECK(bad && bad->arg == 2 && bad->check == Check::Below);
        g.args[2].integer = 15;
        CHECK(FirstFailedCheck(Row("GetTeamSlot"), nullptr, kFake) == nullptr);
    }

    void TestPackedValues()
    {
        CHECK(IsUnreadablePackedValue(0xC0, 1));  // function
        CHECK(IsUnreadablePackedValue(0xE0, 1));  // userdata with no subtype
        CHECK(!IsUnreadablePackedValue(0xE1, 13)); // vector
        CHECK(!IsUnreadablePackedValue(0xE2, 15)); // matrix
        CHECK(!IsUnreadablePackedValue(0x00, 1));  // nil
        CHECK(!IsUnreadablePackedValue(0x21, 1));  // true
    }

    bool WellFormed(std::vector<uint8_t> values, int maxExtension = 255)
    {
        values.insert(values.begin(), { '#', '~' });
        return IsWellFormedMessage(values.data(), values.size(), maxExtension);
    }

    std::vector<uint8_t> Sized(std::vector<uint8_t> head, std::size_t total)
    {
        head.resize(total, 0);
        return head;
    }

    void TestReceivedMessages()
    {
        const uint8_t header[2] = { '#', '~' };
        CHECK(!IsWellFormedMessage(header, 1, 255));
        CHECK(IsWellFormedMessage(header, 2, 255));

        // Every form takes exactly the bytes the receiver reads: whole it
        // passes, one byte short it does not.
        const struct { uint8_t tag; std::size_t size; } forms[] = {
            { 0x00, 1 }, { 0x21, 1 }, { 0x40, 1 }, { 0x44, 5 }, { 0x60, 1 },  { 0x61, 2 },  { 0x62, 3 },
            { 0x64, 5 }, { 0x68, 9 }, { 0x63, 1 }, { 0x85, 6 }, { 0xC0, 1 },  { 0xE0, 1 },  { 0xE1, 13 },
            { 0xE2, 15 },
        };
        for (const auto& form : forms)
        {
            CHECK(WellFormed(Sized({ form.tag }, form.size)));
            if (form.size > 1)
                CHECK(!WellFormed(Sized({ form.tag }, form.size - 1)));
        }

        CHECK(WellFormed(Sized({ 0x9F, 200 }, 202)));
        CHECK(!WellFormed(Sized({ 0x9F, 200 }, 201)));
        CHECK(!WellFormed(Sized({ 0x9F, 200 }, 202), 127));
        CHECK(WellFormed(Sized({ 0x9F, 127 }, 129), 127));
        CHECK(!WellFormed({ 0x9F }));

        CHECK(WellFormed({ 0xA1, 0x61, 1, 0x21 }));
        CHECK(!WellFormed({ 0xA1, 0x61, 1 }));
        CHECK(!WellFormed({ 0xBF }));
        CHECK(WellFormed({ 0xA1, 0x68, 0, 0, 0, 0, 0, 0, 0xF0, 0x7F, 0x21 }));  // infinity as a key
        CHECK(!WellFormed({ 0xA1, 0x68, 0, 0, 0, 0, 0, 0, 0xF8, 0x7F, 0x21 })); // NaN as a key
        CHECK(WellFormed({ 0xA1, 0x21, 0x68, 0, 0, 0, 0, 0, 0, 0xF8, 0x7F }));  // NaN as a value

        // { true = { true = ... {} } }, nested to and past the limit.
        for (int extra = 0; extra < 2; ++extra)
        {
            std::vector<uint8_t> nested;
            for (int i = 0; i < kMaxMessageDepth + extra; ++i)
                nested.insert(nested.end(), { 0xA1, 0x21 });
            nested.push_back(0xA0);
            CHECK(WellFormed(nested) == (extra == 0));
        }
        CHECK(WellFormed(std::vector<uint8_t>(kMaxMessageValues, 0x21)));
        CHECK(!WellFormed(std::vector<uint8_t>(kMaxMessageValues + 1, 0x21)));

        // A 300-byte string from a stock sender: length 44, then loose text.
        std::vector<uint8_t> wrapped(302, 0x9E);
        wrapped[0] = 0x9F;
        wrapped[1] = 300 & 0xFF;
        CHECK(!WellFormed(wrapped));

        // Known limit (#1288, won't fix): with ASCII text the loose bytes read
        // as valid tags ('a' is a one-byte number), so the message parses and
        // arrives as wrong values. The true length is gone from the wire.
        std::vector<uint8_t> ascii(302, 'a');
        ascii[0] = 0x9F;
        ascii[1] = 300 & 0xFF;
        CHECK(WellFormed(ascii));
    }
}

int main()
{
    TestTeams();
    TestStringsAndPaths();
    TestObjectTeams();
    TestWeaponSlots();
    TestClasses();
    TestNearestWithoutPlayer();
    TestTable();
    TestRejections();
    TestPackedValues();
    TestReceivedMessages();
    TestTextLimits();
    TestUtf8FitLength();
    TestDeletedObjectAndPowerups();
    TestTimerOwner();
    return OpenShimTest::ExitCode();
}
