#include "gas_record_guard.h"

#include <cstdint>
#include <cstring>
#include "test_check.h"

namespace
{
    using namespace BZROpenShim::GasRecordGuard;

    void PutDword(uint8_t* record, size_t offset, uint32_t value) { std::memcpy(record + offset, &value, 4); }
    uint32_t GetDword(const uint8_t* record, size_t offset)
    {
        uint32_t value = 0;
        std::memcpy(&value, record + offset, 4);
        return value;
    }

    void TestShortNamePassesThrough()
    {
        char buffer[kNameFieldSize] = {};
        bool truncated = true;
        const char* name = "abhange2.wav";
        CHECK(BoundName(name, buffer, truncated) == name);
        CHECK(!truncated);
    }

    void TestFifteenCharsFit()
    {
        char buffer[kNameFieldSize] = {};
        bool truncated = true;
        const char* name = "abcdefghijk.wav";  // 15 chars + NUL = the whole field
        CHECK(BoundName(name, buffer, truncated) == name);
        CHECK(!truncated);
    }

    void TestSixteenCharsTruncated()
    {
        char buffer[kNameFieldSize] = {};
        bool truncated = false;
        const char* out = BoundName("abcdefghijkl.wav", buffer, truncated);
        CHECK(truncated);
        CHECK(out == buffer);
        CHECK(std::strcmp(out, "abcdefghijkl.wa") == 0);
    }

    void TestLongNameNeverWritesPastField()
    {
        struct { char buffer[kNameFieldSize]; char guard[8]; } box;
        std::memset(&box, 0x5A, sizeof(box));
        bool truncated = false;
        const char* out = BoundName("a_very_long_mod_sound_name_of_forty_chars.wav", box.buffer, truncated);
        CHECK(truncated);
        CHECK(std::strlen(out) == kNameFieldSize - 1);
        for (char c : box.guard)
            CHECK(c == 0x5A);
    }

    void TestNullNameKept()
    {
        char buffer[kNameFieldSize] = {};
        bool truncated = true;
        CHECK(BoundName(nullptr, buffer, truncated) == nullptr);
        CHECK(!truncated);
    }

    void TestGoodAndNullCallbacksKept()
    {
        uint8_t record[kRecordSize] = {};
        PutDword(record, kEofOffset, 0x00438530u);  // stock AudioMessage eof
        uintptr_t cleared[3] = { 1, 1, 1 };
        const unsigned mask = ClearBadCallbacks(record, [](uintptr_t p) { return p == 0x00438530u; }, cleared);
        CHECK(mask == 0);
        CHECK(GetDword(record, kEofOffset) == 0x00438530u);
        CHECK(cleared[0] == 0 && cleared[1] == 0 && cleared[2] == 0);
    }

    void TestAnyBofOrModClearedEvenIfCode()
    {
        // A live run saw a garbage bof that landed inside the exe's .text:
        // bof/mod are never set by stock, so even "valid" code is cleared.
        uint8_t record[kRecordSize] = {};
        PutDword(record, kBofOffset, 0x007BE17Bu);
        PutDword(record, kModOffset, 0x00438530u);
        uintptr_t cleared[3] = {};
        const unsigned mask = ClearBadCallbacks(record, [](uintptr_t) { return true; }, cleared);
        CHECK(mask == (kBofBit | kModBit));
        CHECK(GetDword(record, kBofOffset) == 0);
        CHECK(GetDword(record, kModOffset) == 0);
        CHECK(cleared[0] == 0x007BE17Bu && cleared[1] == 0x00438530u);
    }

    void TestRejectedEofCleared()
    {
        uint8_t record[kRecordSize] = {};
        PutDword(record, kEofOffset, 0xB72CBB5Eu);
        uintptr_t cleared[3] = {};
        const unsigned mask = ClearBadCallbacks(record, [](uintptr_t p) { return p == 0x00438530u; }, cleared);
        CHECK(mask == kEofBit);
        CHECK(GetDword(record, kEofOffset) == 0);
        CHECK(cleared[2] == 0xB72CBB5Eu);
    }

    void TestGarbageCallbacksCleared()
    {
        // The crash dump's record: code bytes left in bof/mod by a bad template.
        uint8_t record[kRecordSize] = {};
        PutDword(record, kBofOffset, 0xFFFFFFFFu);
        PutDword(record, kModOffset, 0x830446FFu);
        PutDword(record, kEofOffset, 0x00438530u);
        PutDword(record, 0x20, 0x12345678u);  // pan: not a callback, untouched
        uintptr_t cleared[3] = {};
        const unsigned mask = ClearBadCallbacks(record, [](uintptr_t p) { return p == 0x00438530u; }, cleared);
        CHECK(mask == (kBofBit | kModBit));
        CHECK(GetDword(record, kBofOffset) == 0);
        CHECK(GetDword(record, kModOffset) == 0);
        CHECK(GetDword(record, kEofOffset) == 0x00438530u);
        CHECK(GetDword(record, 0x20) == 0x12345678u);
        CHECK(cleared[0] == 0xFFFFFFFFu && cleared[1] == 0x830446FFu && cleared[2] == 0);
    }
}

int main()
{
    TestShortNamePassesThrough();
    TestFifteenCharsFit();
    TestSixteenCharsTruncated();
    TestLongNameNeverWritesPastField();
    TestNullNameKept();
    TestGoodAndNullCallbacksKept();
    TestGarbageCallbacksCleared();
    TestAnyBofOrModClearedEvenIfCode();
    TestRejectedEofCleared();
    return OpenShimTest::ExitCode();
}
