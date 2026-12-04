// lua_api_fixes_tests.cpp -- unit tests for the pure byte/helper logic in
// include/lua_api_fixes.h.

#include "lua_api_fixes.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace
{
    int g_Failed = 0;

    void Check(bool cond, const char* msg, int line)
    {
        if (!cond)
        {
            std::fprintf(stderr, "FAIL (%d): %s\n", line, msg);
            ++g_Failed;
        }
    }

#define EXPECT(c) Check((c), #c, __LINE__)

    void TestBoundedCStringLength()
    {
        using BZROpenShim::LuaApiFixes::BoundedCStringLength;

        EXPECT(BoundedCStringLength(nullptr, 8) == 0);
        EXPECT(BoundedCStringLength("", 8) == 0);
        EXPECT(BoundedCStringLength("gminig\0\0", 8) == 6);
        EXPECT(BoundedCStringLength("aspilo\0\0", 8) == 6);
        EXPECT(BoundedCStringLength("avtank\0\0", 8) == 6);
        EXPECT(BoundedCStringLength("gminigun", 8) == 8);
        // No NUL terminator within 8 bytes: must stop at maxLen.
        const char full8[8] = { 'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h' };
        EXPECT(BoundedCStringLength(full8, 8) == 8);
        EXPECT(BoundedCStringLength("abcdef", 0) == 0);
        // Embedded NUL stops at first NUL.
        const char embedded[8] = { 'a', 'v', '\0', 'x', 'y', 'z', '\0', '\0' };
        EXPECT(BoundedCStringLength(embedded, 8) == 2);
    }

    void TestHoppedOutOfClassify()
    {
        using namespace BZROpenShim::LuaApiFixes;

        EXPECT(ClassifyHoppedOutOfReturn(kHoppedOutOfStock) == SiteState::Stock);
        EXPECT(ClassifyHoppedOutOfReturn(kHoppedOutOfPatched) == SiteState::Patched);

        uint8_t mutated[kHoppedOutOfWindowLen] = {};
        std::memcpy(mutated, kHoppedOutOfStock, sizeof(mutated));
        mutated[4] = 0xC1; // xor eax, ecx instead of xor eax, eax
        EXPECT(ClassifyHoppedOutOfReturn(mutated) == SiteState::Unknown);

        // Apply the 5-byte patch onto stock and verify it classifies as Patched.
        std::memcpy(mutated, kHoppedOutOfStock, sizeof(mutated));
        std::memcpy(mutated, kHoppedOutOfPatched, kHoppedOutOfPatchLen);
        EXPECT(ClassifyHoppedOutOfReturn(mutated) == SiteState::Patched);
    }

    void TestMatrixVecArgClassify()
    {
        using namespace BZROpenShim::LuaApiFixes;

        const uint8_t stock[kMatrixVecArgWindowLen] = { 0x6A, 0x02, 0x8B, 0x45, 0x08, 0x50, 0xE8 };
        const uint8_t patched[kMatrixVecArgWindowLen] = { 0x6A, 0x03, 0x8B, 0x45, 0x08, 0x50, 0xE8 };
        const uint8_t wrongArg[kMatrixVecArgWindowLen] = { 0x6A, 0x04, 0x8B, 0x45, 0x08, 0x50, 0xE8 };
        const uint8_t wrongTail[kMatrixVecArgWindowLen] = { 0x6A, 0x02, 0x8B, 0x45, 0x08, 0x50, 0xE9 };

        EXPECT(ClassifyMatrixVecArgSite(stock) == SiteState::Stock);
        EXPECT(ClassifyMatrixVecArgSite(patched) == SiteState::Patched);
        EXPECT(ClassifyMatrixVecArgSite(wrongArg) == SiteState::Unknown);
        EXPECT(ClassifyMatrixVecArgSite(wrongTail) == SiteState::Unknown);
    }

    void TestRel32CallHelpers()
    {
        using namespace BZROpenShim::LuaApiFixes;

        // GOG GetWeaponClass pushlstring call: 0x005000D3: E8 30 CC 32 00 -> 0x0082CD08.
        uint8_t encoded[5] = {};
        const uint32_t site = 0x005000D3u;
        const uint32_t target = 0x0082CD08u;
        EncodeRel32Call(site, target, encoded);
        const uint8_t expectedGog[5] = { 0xE8, 0x30, 0xCC, 0x32, 0x00 };
        EXPECT(std::memcmp(encoded, expectedGog, 5) == 0);

        uint32_t decoded = 0;
        EXPECT(DecodeRel32CallTarget(site, encoded, decoded));
        EXPECT(decoded == target);

        // Negative displacement (target < site).
        const uint32_t lowerTarget = 0x00401234u;
        EncodeRel32Call(site, lowerTarget, encoded);
        EXPECT(DecodeRel32CallTarget(site, encoded, decoded));
        EXPECT(decoded == lowerTarget);

        // Non-E8 opcode fails closed.
        encoded[0] = 0xE9;
        EXPECT(!DecodeRel32CallTarget(site, encoded, decoded));
        EXPECT(decoded == 0);
    }
}

int main()
{
    TestBoundedCStringLength();
    TestHoppedOutOfClassify();
    TestMatrixVecArgClassify();
    TestRel32CallHelpers();

    if (g_Failed != 0)
    {
        std::fprintf(stderr, "lua_api_fixes_tests: %d failure(s)\n", g_Failed);
        return 1;
    }
    std::printf("lua_api_fixes_tests: all passed\n");
    return 0;
}
