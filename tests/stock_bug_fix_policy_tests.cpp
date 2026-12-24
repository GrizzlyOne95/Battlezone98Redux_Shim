#define _CRT_SECURE_NO_WARNINGS // sscanf, with bounded fields
#include "stock_bug_fix_policy.h"

#include <cstdio>
#include <cstring>
#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::StockBugFix;

namespace
{
    void TestMapTime()
    {
        Check(DecimalMapTime("0900", 0) == 900, "0900 is nine in the morning");
        Check(DecimalMapTime("0745", 485) == 745, "0745 is not octal");
        Check(DecimalMapTime(" 0630 ; dawn", 408) == 630, "spaces and a comment are ignored");
        Check(DecimalMapTime("1200", 1200) == 1200, "no leading zero: stock value");
        Check(DecimalMapTime("0", 0) == 0, "midnight stays midnight");
        Check(DecimalMapTime("0x384", 900) == 900, "hexadecimal stays as stock read it");
        Check(DecimalMapTime("09abc", 0) == 0, "other text stays as stock read it");
        Check(DecimalMapTime("00000000009", 7) == 7, "an overlong number stays as stock read it");
        Check(DecimalMapTime("", 1200) == 1200, "empty text keeps the stock value");
        Check(DecimalMapTime(nullptr, 5) == 5, "no text keeps the stock value");
    }

    void TestDebriefings()
    {
        Check(std::strcmp(SubstituteDebriefing("bd02lsea.des"), "bd03lsea.des") == 0, "with extension");
        Check(std::strcmp(SubstituteDebriefing("MISN14L"), "misn14l3.des") == 0, "case does not matter");
        Check(SubstituteDebriefing("misn14l3.des") == nullptr, "a longer name is another file");
        Check(SubstituteDebriefing("misn14") == nullptr, "a shorter name is another file");
        Check(SubstituteDebriefing(nullptr) == nullptr, "no name");
    }

    void TestSpriteFormats()
    {
        char texture[33] = {}, material[16] = {};
        int a = 0, b = 0, c = 0, d = 0, e = 0, f = 0;
        unsigned color = 0;
        const char* const line = "\"tex\" 1234567890123456789 1 2 3 4 5 6 0xff";
        std::sscanf(line, kSpriteLineFull, texture, material, &a, &b, &c, &d, &e, &f, &color);
        Check(std::strcmp(material, "123456789012345") == 0, "the material name stops at 15 characters");
        const int got = std::sscanf("\"tex\" abc 1 2 3 4 5 6 0xff", kSpriteLineFull, texture, material,
                                    &a, &b, &c, &d, &e, &f, &color);
        Check(got == 9 && f == 6 && color == 0xFF, "a normal long line reads as before");
        unsigned short s[4] = {};
        const int gotShort = std::sscanf("\"tex\" abc 1 2 3 4 0xff", kSpriteLineShort, texture, material,
                                         &s[0], &s[1], &s[2], &s[3], &color);
        Check(gotShort == 7 && s[3] == 4, "a normal short line reads as before");
    }

    // The two stock blocks, from GOG 2.2.301.
    constexpr PlanBlock kMinimums = {
        0xC7, 0x45, 0xEC, 0x01, 0x00, 0x00, 0x00, 0x8B, 0x45, 0x08, 0x0F, 0xB6, 0x08, 0x51, 0x0F, 0xB7, 0x55, 0xFC, 0x52,
        0xE8, 0xC1, 0xEE, 0x00, 0x00, 0x83, 0xC4, 0x08, 0x0F, 0xB6, 0xC0, 0x85, 0xC0, 0x75, 0x16, 0x8B, 0x4D, 0x08, 0x8B,
        0x11, 0x52, 0x8B, 0x45, 0xFC, 0x50, 0xE8, 0xE8, 0xFE, 0xFF, 0xFF, 0x83, 0xC4, 0x08, 0x85, 0xC0, 0x74, 0x1F
    };

    int32_t Rel(const PlanBlock& block, size_t at)
    {
        int32_t value = 0;
        std::memcpy(&value, block.data() + at, sizeof(value));
        return value;
    }

    void TestPlanBlock()
    {
        PlanBlock out = {};
        Check(ReorderPlanBlock(kMinimums, out), "the stock block is recognised");
        Check(std::memcmp(out.data() + 49, kMinimums.data(), 7) == 0, "the mark comes last");
        // A call reaches: end of its operand + rel32.
        Check(0x18 + Rel(kMinimums, 0x14) == 0x11 + Rel(out, 0x0D), "the first call reaches the same function");
        Check(0x31 + Rel(kMinimums, 0x2D) == 0x2A + Rel(out, 0x26), "the second call reaches the same function");
        Check(out[0x19] == 0x75 && 0x1B + out[0x1A] == 49, "a buildable item goes to the mark");
        Check(out[0x2F] == 0x74 && 0x31 + out[0x30] == 0x38 + kMinimums[0x37],
              "an unbuildable item skips the mark and leaves where it did");
        PlanBlock other = kMinimums;
        other[0x21] = 0x17;
        Check(!ReorderPlanBlock(other, out), "another layout is refused");
        Check(!ReorderPlanBlock(out, out), "a moved block is refused");
    }
}

int main()
{
    TestMapTime();
    TestDebriefings();
    TestSpriteFormats();
    TestPlanBlock();
    if (OpenShimTest::FailureCount() != 0)
    {
        std::fprintf(stderr, "stock_bug_fix_policy_tests: %d check(s) failed\n", OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("stock_bug_fix_policy_tests: all checks passed\n");
    return 0;
}
