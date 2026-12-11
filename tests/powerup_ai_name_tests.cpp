#include "powerup_ai_name.h"

#include <cstdint>
#include <cstring>
#include "test_check.h"

namespace
{
    using namespace BZROpenShim::PowerupAiName;

    struct FakeClass
    {
        uint8_t bytes[0x100] = {};
        FakeClass(int32_t kind, const char* aiName, const char* aiName2)
        {
            std::memcpy(bytes + kClassKind, &kind, sizeof(kind));
            std::memcpy(bytes + kClassAiName, aiName, std::strlen(aiName) + 1);
            std::memcpy(bytes + kClassAiName2, aiName2, std::strlen(aiName2) + 1);
        }
    };

    bool Picks(const FakeClass& cls, bool active, const char* want) { return std::strcmp(Pick(cls.bytes, active), want) == 0; }
}

int main()
{
    const FakeClass powerup(kKindPowerup, "PowerUpProcess", "");
    CHECK(Picks(powerup, true, "PowerUpProcess"));
    CHECK(Picks(powerup, false, ""));
    // An ODF that names its own enemy AI keeps it.
    CHECK(Picks(FakeClass(kKindPowerup, "PowerUpProcess", "Other"), true, "Other"));
    // avrec3: a Recycler with an aiName only must not gain the friendly AI.
    CHECK(Picks(FakeClass(1, "RecyclerFriend", ""), true, ""));
    CHECK(Picks(FakeClass(1, "TankFriend", "TankEnemy"), true, "TankEnemy"));

    uint8_t code[kSiteLength] = {};
    EncodeSite(0x1000, 0x3000, code);
    const uint8_t want[kSiteLength] = { 0xFF, 0x75, 0xF8, 0xE8, 0xF8, 0x1F, 0x00, 0x00, 0x59, 0x89, 0x45, 0xF0 };
    CHECK(std::memcmp(code, want, sizeof(want)) == 0);
    return OpenShimTest::ExitCode();
}
