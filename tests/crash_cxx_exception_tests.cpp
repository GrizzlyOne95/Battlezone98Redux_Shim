// crash_cxx_exception_tests.cpp
// Unit tests for MSVC C++ exception RTTI type-name decoding (#1525).

#include "crash_cxx_exception.h"

#include <cstdio>
#include <cstring>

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

    using namespace BZROpenShim::CrashCxxException;

    void TestBadAllocNormalization()
    {
        char out[64] = {};
        CHECK(FormatMsvcTypeName(".?AVbad_alloc@std@@", out, sizeof(out)));
        CHECK(std::strcmp(out, "bad_alloc") == 0);

        CHECK(FormatMsvcTypeName(".?AVbad_array_new_length@std@@", out, sizeof(out)));
        CHECK(std::strcmp(out, "bad_alloc") == 0);
    }

    void TestOtherCxxTypes()
    {
        char out[64] = {};
        CHECK(FormatMsvcTypeName(".?AVInternalErrorException@Ogre@@", out, sizeof(out)));
        CHECK(std::strcmp(out, "Ogre::InternalErrorException") == 0);

        CHECK(FormatMsvcTypeName(".?AUCustomError@Inner@Outer@@", out, sizeof(out)));
        CHECK(std::strcmp(out, "Outer::Inner::CustomError") == 0);

        CHECK(FormatMsvcTypeName(".?AVTopLevel@@", out, sizeof(out)));
        CHECK(std::strcmp(out, "TopLevel") == 0);
    }

    void TestMalformedAndTruncation()
    {
        char out[64] = {};
        CHECK(!FormatMsvcTypeName("", out, sizeof(out)));
        CHECK(!FormatMsvcTypeName("bad_alloc", out, sizeof(out)));
        CHECK(!FormatMsvcTypeName(".?AV@@", out, sizeof(out)));
        CHECK(!FormatMsvcTypeName(".?AVbad_alloc@std@@", nullptr, 64));
        CHECK(!FormatMsvcTypeName(".?AVbad_alloc@std@@", out, 1));

        char tiny[6] = {};
        CHECK(FormatMsvcTypeName(".?AVbad_alloc@std@@", tiny, sizeof(tiny)));
        CHECK(std::strcmp(tiny, "bad_a") == 0);
    }
} // namespace

int main()
{
    TestBadAllocNormalization();
    TestOtherCxxTypes();
    TestMalformedAndTruncation();

    if (g_Failed != 0)
    {
        std::fprintf(stderr, "crash_cxx_exception_tests: %d failure(s)\n", g_Failed);
        return 1;
    }
    std::printf("crash_cxx_exception_tests: PASS\n");
    return 0;
}
