// music_restore_buffer_policy_tests.cpp
// Unit tests for the bounded DirectSound RestoreBuffer retry policy (#1068).

#include "music_restore_buffer_policy.h"

#include <cstdio>
#include <vector>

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

    using namespace BZROpenShim::MusicRestoreBuffer;

    void TestNullBuffer()
    {
        uint8_t restored = 0xAA;
        int statusCalls = 0;
        int restoreCalls = 0;
        int sleepCalls = 0;

        const auto out = RestoreLostBufferBounded(
            false,
            &restored,
            [&](uint32_t*) { ++statusCalls; return kSOk; },
            [&]() { ++restoreCalls; return kSOk; },
            [&](uint32_t) { ++sleepCalls; });

        CHECK(out.hr == kCoENotInitialized);
        CHECK(restored == 0xAA); // stock returns immediately before touching *pbWasRestored
        CHECK(statusCalls == 0);
        CHECK(restoreCalls == 0);
        CHECK(sleepCalls == 0);
        CHECK(!out.wasLost);
        CHECK(!out.exhausted);
    }

    void TestGetStatusFailure()
    {
        uint8_t restored = 1;
        int restoreCalls = 0;
        const auto out = RestoreLostBufferBounded(
            true,
            &restored,
            [](uint32_t*) { return static_cast<int32_t>(0x88780032u); },
            [&]() { ++restoreCalls; return kSOk; },
            [](uint32_t) {});

        CHECK(out.hr == kEFail);
        CHECK(restored == 0);
        CHECK(restoreCalls == 0);
        CHECK(!out.wasLost);
        CHECK(!out.exhausted);
    }

    void TestNotLostReturnsSFalse()
    {
        uint8_t restored = 1;
        int restoreCalls = 0;
        const auto out = RestoreLostBufferBounded(
            true,
            &restored,
            [](uint32_t* s) { *s = 0x1u; return kSOk; }, // playing, not lost
            [&]() { ++restoreCalls; return kSOk; },
            [](uint32_t) {});

        CHECK(out.hr == kSFalse);
        CHECK(restored == 0);
        CHECK(restoreCalls == 0);
        CHECK(!out.wasLost);
        CHECK(!out.exhausted);
    }

    void TestLostRestoresImmediately()
    {
        uint8_t restored = 0;
        int restoreCalls = 0;
        int sleepCalls = 0;
        const auto out = RestoreLostBufferBounded(
            true,
            &restored,
            [](uint32_t* s) { *s = kStatusBufferLost; return kSOk; },
            [&]() { ++restoreCalls; return kSOk; },
            [&](uint32_t) { ++sleepCalls; });

        CHECK(out.hr == kSOk);
        CHECK(restored == 1);
        CHECK(restoreCalls == 1);
        CHECK(out.attempts == 1);
        CHECK(sleepCalls == 0);
        CHECK(out.wasLost);
        CHECK(!out.exhausted);
    }

    void TestLostSucceedsAfterRetries()
    {
        uint8_t restored = 0;
        int restoreCalls = 0;
        std::vector<uint32_t> sleeps;
        const auto out = RestoreLostBufferBounded(
            true,
            &restored,
            [](uint32_t* s) { *s = kStatusBufferLost; return kSOk; },
            [&]() {
                ++restoreCalls;
                return restoreCalls < 3 ? kDsErrBufferLost : kSOk;
            },
            [&](uint32_t ms) { sleeps.push_back(ms); });

        CHECK(out.hr == kSOk);
        CHECK(restored == 1);
        CHECK(restoreCalls == 3);
        CHECK(out.attempts == 3);
        CHECK(sleeps.size() == 2);
        CHECK(sleeps[0] == kRetrySleepMs && sleeps[1] == kRetrySleepMs);
        CHECK(!out.exhausted);
    }

    void TestPermanentNonBufferLostErrorStopsAndSleeps()
    {
        // Stock spun forever without sleeping when Restore returned an error
        // other than DSERR_BUFFERLOST (e.g. DSERR_GENERIC on unplugged USB audio).
        constexpr int32_t kDsErrGeneric = static_cast<int32_t>(0x80004005u);
        uint8_t restored = 1;
        int restoreCalls = 0;
        std::vector<uint32_t> sleeps;

        const auto out = RestoreLostBufferBounded(
            true,
            &restored,
            [](uint32_t* s) { *s = kStatusBufferLost; return kSOk; },
            [&]() { ++restoreCalls; return kDsErrGeneric; },
            [&](uint32_t ms) { sleeps.push_back(ms); },
            5u,
            10u);

        CHECK(out.hr == kDsErrGeneric);
        CHECK(out.lastRestoreHr == kDsErrGeneric);
        CHECK(restored == 0);
        CHECK(restoreCalls == 5);
        CHECK(out.attempts == 5);
        CHECK(sleeps.size() == 4);
        CHECK(out.wasLost);
        CHECK(out.exhausted);
    }

    void TestNullOutWasRestoredSafe()
    {
        const auto out = RestoreLostBufferBounded(
            true,
            nullptr,
            [](uint32_t* s) { *s = kStatusBufferLost; return kSOk; },
            []() { return kSOk; },
            [](uint32_t) {});

        CHECK(out.hr == kSOk);
        CHECK(out.attempts == 1);
    }
} // namespace

int main()
{
    TestNullBuffer();
    TestGetStatusFailure();
    TestNotLostReturnsSFalse();
    TestLostRestoresImmediately();
    TestLostSucceedsAfterRetries();
    TestPermanentNonBufferLostErrorStopsAndSleeps();
    TestNullOutWasRestoredSafe();

    if (g_Failed != 0)
    {
        std::fprintf(stderr, "music_restore_buffer_policy_tests: %d failure(s)\n", g_Failed);
        return 1;
    }
    std::printf("music_restore_buffer_policy_tests: PASS\n");
    return 0;
}
