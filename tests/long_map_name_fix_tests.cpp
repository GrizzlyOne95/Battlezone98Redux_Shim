// long_map_name_fix_tests.cpp
// Unit tests for include/long_map_name_fix.h policy and buffer-seeding helpers.

#include "long_map_name_fix.h"
#include "test_check.h"

#include <cstring>
#include <string>

using namespace BZROpenShim::LongMapNameFix;
using OpenShimTest::Check;

namespace
{
    void TestEffectiveLimits()
    {
        Check(EffectiveMaxMapNameChars(false) == 15, "inactive limit is 15");
        Check(EffectiveMaxMapNameChars(true) == 63, "active limit is 63");

        Check(IsMapFileNameWithinLimit("12345678901.bzn", false), "15-char name fits inactive");
        Check(!IsMapFileNameWithinLimit("123456789012.bzn", false), "16-char name rejected inactive");
        Check(!IsMapFileNameWithinLimit("ostest_longmapname.bzn", false), "22-char name rejected inactive");

        Check(IsMapFileNameWithinLimit("ostest_longmapname.bzn", true), "22-char name fits active");
        const std::string maxActive(63, 'a');
        const std::string overActive(64, 'a');
        Check(IsMapFileNameWithinLimit(maxActive, true), "63-char name fits active");
        Check(!IsMapFileNameWithinLimit(overActive, true), "64-char name rejected active");
    }

    void TestSeedWidenedQueuedName()
    {
        char dst[kWidenedBufferCapacity] = {};

        // Short name copies verbatim without touching path.
        SeedWidenedQueuedName(dst, "dm01.bzn", 16, "ostest_longmapname.bzn", 260);
        Check(std::strcmp(dst, "dm01.bzn") == 0, "short stock name preserved");

        // 15-char truncated name recovers full filename from QueuedLoadPathBuffer.
        SeedWidenedQueuedName(dst, "ostest_longmapn", 16, "ostest_longmapname.bzn", 260);
        Check(std::strcmp(dst, "ostest_longmapname.bzn") == 0, "CLI truncated name recovered from path buffer");

        // Path with separator is NOT treated as a bare filename.
        SeedWidenedQueuedName(dst, "ostest_longmapn", 16, "ostest_longmapn\\save.sav", 260);
        Check(std::strcmp(dst, "ostest_longmapn") == 0, "path with backslash not copied");

        SeedWidenedQueuedName(dst, "ostest_longmapn", 16, "ostest_longmapn/save.sav", 260);
        Check(std::strcmp(dst, "ostest_longmapn") == 0, "path with forward slash not copied");

        // Non-matching prefix in path buffer is ignored.
        SeedWidenedQueuedName(dst, "ostest_longmapn", 16, "other_longmapname.bzn", 260);
        Check(std::strcmp(dst, "ostest_longmapn") == 0, "mismatched path prefix not copied");

        // Over-63-char path is truncated safely to 63 chars + NUL.
        const std::string veryLong = "ostest_longmapn" + std::string(70, 'x');
        SeedWidenedQueuedName(dst, "ostest_longmapn", 16, veryLong.c_str(), veryLong.size() + 1);
        Check(std::strlen(dst) == 63, "over-63-char recovery clamped to 63 chars");
        Check(std::strncmp(dst, veryLong.c_str(), 63) == 0, "clamped prefix matches");
    }

    void TestSeedWidenedCrcName()
    {
        char dst[kWidenedBufferCapacity] = {};
        SeedWidenedCrcName(dst, "dm01.bzn", 20);
        Check(std::strcmp(dst, "dm01.bzn") == 0, "crc buffer copies short name");

        char unterminated[20];
        std::memset(unterminated, 'z', sizeof(unterminated));
        SeedWidenedCrcName(dst, unterminated, sizeof(unterminated));
        Check(std::strlen(dst) == 20, "unterminated stock crc buffer bounded to capacity");

        // Null and zero-capacity inputs safely clear dst.
        Check(BoundedCopyString(dst, nullptr, 16) == 0 && dst[0] == '\0', "nullptr src clears dst");
        Check(BoundedCopyString(dst, "dm01.bzn", 0) == 0 && dst[0] == '\0', "zero capacity clears dst");

        // Unterminated 16-byte stockQueued does not overrun and terminates safely.
        char unterminatedQueued[16];
        std::memset(unterminatedQueued, 'q', sizeof(unterminatedQueued));
        SeedWidenedQueuedName(dst, unterminatedQueued, sizeof(unterminatedQueued), "qqqqqqqqqqqqqqqq_long.bzn", 260);
        Check(std::strlen(dst) == 16, "unterminated 16-byte stockQueued bounded safely");
    }

    void TestIsLongFileName()
    {
        Check(!IsLongFileName(nullptr), "null is not a long filename");
        Check(!IsLongFileName(""), "empty is not a long filename");
        Check(!IsLongFileName("ostest_15ch.bzn"), "15-char filename stays on stock ZIX");
        Check(IsLongFileName("ostest_16cha.bzn"), "16-char filename triggers long ZIX path");
        Check(IsLongFileName("ostest_longmapname.bzn"), "22-char filename triggers long ZIX path");
        Check(!IsLongFileName("mods\\ostest_longmapname.bzn"), "backslash path rejected");
        Check(!IsLongFileName("mods/ostest_longmapname.bzn"), "forward-slash path rejected");
        Check(!IsLongFileName("C:ostest_longmapname.bzn"), "drive colon rejected");
        Check(!IsLongFileName("..ostest_longmapname.bzn"), "double-dot rejected");
        const std::string tooLong(256, 'a');
        Check(!IsLongFileName(tooLong.c_str()), "over-255-char filename rejected");
    }
}

int main()
{
    TestEffectiveLimits();
    TestSeedWidenedQueuedName();
    TestSeedWidenedCrcName();
    TestIsLongFileName();
    return OpenShimTest::ExitCode();
}
