// bzrnet_json_utf8_policy_tests.cpp
// Unit tests for the BZRNet JSON UTF-8 pass-through predicate (#1077).

#include "bzrnet_json_utf8_policy.h"

#include <cstdio>
#include <string>

namespace
{
    int g_Failed = 0;

    void Check(bool cond, const char* expr, int line)
    {
        if (!cond)
        {
            std::fprintf(stderr, "FAIL (line %d): %s\n", line, expr);
            ++g_Failed;
        }
    }

#define CHECK(expr) Check((expr), #expr, __LINE__)

    using BZROpenShim::BzrNetJsonUtf8::IsJsonPassThroughByte;

    void TestControlCharactersRejected()
    {
        for (int c = 0; c < 0x20; ++c)
            CHECK(!IsJsonPassThroughByte(c));
        CHECK(!IsJsonPassThroughByte(0x7F));
    }

    void TestJsonSpecialCharactersRejected()
    {
        CHECK(!IsJsonPassThroughByte('"'));
        CHECK(!IsJsonPassThroughByte('\\'));
    }

    void TestPrintableAsciiAccepted()
    {
        for (int c = 0x20; c <= 0x7E; ++c)
        {
            if (c == '"' || c == '\\')
                continue;
            CHECK(IsJsonPassThroughByte(c));
        }
    }

    void TestSignExtendedUtf8Accepted()
    {
        // "DFØ:" in UTF-8 is 44 46 C3 98 3A; "Æ:" is C3 86 3A.
        // MSVC passes signed char promoted to int, so 0xC3 -> -61, 0x98 -> -104, 0x86 -> -122.
        const std::string dfo = "DF\xC3\x98:";
        for (char c : dfo)
            CHECK(IsJsonPassThroughByte(static_cast<int>(c)));

        const std::string ae = "\xC3\x86:";
        for (char c : ae)
            CHECK(IsJsonPassThroughByte(static_cast<int>(c)));

        // Every high byte 0x80..0xFF, both unsigned and sign-extended.
        for (int b = 0x80; b <= 0xFF; ++b)
        {
            CHECK(IsJsonPassThroughByte(b));
            CHECK(IsJsonPassThroughByte(static_cast<int>(static_cast<signed char>(b))));
        }
    }
} // namespace

int main()
{
    TestControlCharactersRejected();
    TestJsonSpecialCharactersRejected();
    TestPrintableAsciiAccepted();
    TestSignExtendedUtf8Accepted();

    if (g_Failed != 0)
    {
        std::fprintf(stderr, "bzrnet_json_utf8_policy_tests: %d failure(s)\n", g_Failed);
        return 1;
    }
    std::printf("bzrnet_json_utf8_policy_tests: PASS\n");
    return 0;
}
