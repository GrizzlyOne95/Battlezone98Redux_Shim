#include "stock_log_repeat_policy.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::StockLogRepeatPolicy;

namespace
{
    void TestFirstAndRepeats()
    {
        auto table = std::make_unique<RepeatTable>();
        const uint64_t key = HashText("OggManager::Play index 0 Play() failed\n");
        Decision d = table->Observe(key, 1000);
        Check(d.write && !d.summary, "first occurrence is written");
        d = table->Observe(key, 1100);
        Check(!d.write && !d.summary, "repeat inside the window is held back");
        for (int i = 0; i < 38; ++i)
            table->Observe(key, 1200 + i * 100);
        d = table->Observe(key, 5999);
        Check(!d.write, "repeat 1 ms before the window ends is held back");
        d = table->Observe(key, 6000);
        Check(d.write && d.summary, "first repeat after the window writes summary and line");
        Check(d.count == 40, "summary counts every held-back repeat");
        Check(d.elapsedMs == 5000, "summary spans the window");
        d = table->Observe(key, 6001);
        Check(!d.write, "the written repeat opens a new window");
    }

    void TestQuietLineHasNoSummary()
    {
        auto table = std::make_unique<RepeatTable>();
        const uint64_t key = HashText("Couldn't find file \"x.sdf\"\n");
        table->Observe(key, 0);
        const Decision d = table->Observe(key, 9000);
        Check(d.write && !d.summary, "a repeat after a quiet window writes no summary");
    }

    void TestDifferentLinesNeverMerge()
    {
        auto table = std::make_unique<RepeatTable>();
        const uint64_t a = HashText("ERROR: could not preload observer.mesh\n");
        const uint64_t b = HashText("ERROR: could not preload observer2.mesh\n");
        Check(a != b, "different text hashes differently");
        Check(table->Observe(a, 10).write, "line a written");
        Check(table->Observe(b, 20).write, "line b written despite a's window");
        Check(!table->Observe(a, 30).write, "a repeat held");
        Check(!table->Observe(b, 40).write, "b repeat held");
    }

    void TestEviction()
    {
        auto table = std::make_unique<RepeatTable>();
        char line[32];
        for (size_t i = 0; i < kMaxKeys; ++i)
        {
            std::snprintf(line, sizeof(line), "line %zu\n", i);
            table->Observe(HashText(line), 100 + i);
        }
        Check(table->Size() == kMaxKeys, "table fills to its bound");
        // Touch line 0 so line 1 is now the least recently seen.
        table->Observe(HashText("line 0\n"), 1000);
        Check(table->Observe(HashText("new line\n"), 1001).write, "a new key is written when full");
        Check(table->Size() == kMaxKeys, "table stays bounded");
        Check(!table->Observe(HashText("line 0\n"), 1002).write, "recently seen key survived");
        Check(table->Observe(HashText("line 1\n"), 1003).write, "least recently seen key was evicted");
    }

    void TestWholeLine()
    {
        Check(IsWholeLine("abc\n", true), "a line at line start is whole");
        Check(!IsWholeLine("abc\n", false), "the tail of an unfinished line is not");
        Check(!IsWholeLine("]=", true), "a fragment without newline is not");
        Check(!IsWholeLine("", true), "empty text is not");
        Check(EndsWithNewline("x\n") && !EndsWithNewline("x"), "newline detection");
    }

    void TestSummaryText()
    {
        char out[256];
        size_t n = FormatSummary(out, sizeof(out), "LinkCopy out of copies\r\n", 12, 5300);
        Check(std::string(out) == "LinkCopy out of copies x12 in the last 5s (OpenShim rate-limits repeats)\n",
              "summary format");
        Check(n == std::strlen(out), "summary length");

        char small[64];
        n = FormatSummary(small, sizeof(small), "a very long line that cannot fit beside the suffix\n", 3, 7000);
        Check(n == std::strlen(small) && n == sizeof(small) - 1, "long line is cut to fit");
        const std::string s(small);
        Check(s.size() >= 2 && s.back() == '\n', "cut summary still ends the line");
        Check(s.find(" x3 in the last 7s") != std::string::npos, "cut summary keeps the count");

        char tiny[8];
        Check(FormatSummary(tiny, sizeof(tiny), "x\n", 1, 0) == 0 && tiny[0] == '\0', "too small buffer writes nothing");
    }
}

int main()
{
    TestFirstAndRepeats();
    TestQuietLineHasNoSummary();
    TestDifferentLinesNeverMerge();
    TestEviction();
    TestWholeLine();
    TestSummaryText();
    if (OpenShimTest::FailureCount() != 0)
    {
        std::fprintf(stderr, "stock_log_repeat_policy_tests: %d check(s) failed\n",OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("stock_log_repeat_policy_tests: all checks passed\n");
    return 0;
}
