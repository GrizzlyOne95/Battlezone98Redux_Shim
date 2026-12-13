#include "stock_log_repeat_policy.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::StockLogRepeatPolicy;

namespace
{
    void TestFirstAndRepeats()
    {
        auto table = std::make_unique<RepeatTable>();
        const char* key = "OggManager::Play index 0 Play() failed\n";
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
        const char* key = "Couldn't find file \"x.sdf\"\n";
        table->Observe(key, 0);
        const Decision d = table->Observe(key, 9000);
        Check(d.write && !d.summary, "a repeat after a quiet window writes no summary");
    }

    void TestDifferentLinesNeverMerge()
    {
        auto table = std::make_unique<RepeatTable>();
        const char* a = "ERROR: could not preload observer.mesh\n";
        const char* b = "ERROR: could not preload observer2.mesh\n";
        Check(HashText(a) != HashText(b), "different text hashes differently");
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
            table->Observe(line, 100 + i);
        }
        Check(table->Size() == kMaxKeys, "table fills to its bound");
        // Touch line 0 so line 1 is now the least recently seen.
        table->Observe("line 0\n", 1000);
        Check(table->Observe("new line\n", 1001).write, "a new key is written when full");
        Check(table->Size() == kMaxKeys, "table stays bounded");
        Check(!table->Observe("line 0\n", 1002).write, "recently seen key survived");
        Check(table->Observe("line 1\n", 1003).write, "least recently seen key was evicted");
    }

    void CollectAll(RepeatTable& table, uint64_t nowMs, std::vector<std::string>& out, size_t max = kMaxSummariesPerCall)
    {
        SummaryLine lines[kMaxSummariesPerCall];
        const size_t n = table.CollectExpired(nowMs, lines, max);
        for (size_t i = 0; i < n; ++i)
            out.push_back(lines[i].text);
    }

    void TestOtherLinesExpiredCountsAreFlushed()
    {
        auto table = std::make_unique<RepeatTable>();
        const char* burst = "ERROR: could not preload observer.mesh\n";
        table->Observe(burst, 0);
        for (int i = 1; i <= 400; ++i)
            table->Observe(burst, static_cast<uint64_t>(i) * 7);
        std::vector<std::string> out;
        CollectAll(*table, 4000, out);
        Check(out.empty(), "nothing is flushed before the window expires");
        const Decision d = table->Observe("a different line\n", 6000);
        Check(d.write && !d.summary, "the different line is written");
        CollectAll(*table, 6000, out);
        Check(out.size() == 1, "the burst's summary is flushed by another written line");
        Check(!out.empty() &&
                  out[0] == "ERROR: could not preload observer.mesh x400 in the last 6s (OpenShim rate-limits repeats)\n",
              "flushed summary text");
        out.clear();
        CollectAll(*table, 20000, out);
        Check(out.empty(), "a flushed count is not reported twice");
        Check(table->Observe(burst, 20001).write, "the burst line is written again after its flush");
    }

    void TestNoSummaryWithoutHeldRepeats()
    {
        auto table = std::make_unique<RepeatTable>();
        table->Observe("seen once\n", 0);
        std::vector<std::string> out;
        CollectAll(*table, 60000, out);
        Check(out.empty(), "an expired entry with nothing held back writes no summary");
    }

    // Documented loss: a count held by an entry that is evicted from the
    // full table is dropped, never summarised.
    void TestEvictionDropsHeldCount()
    {
        auto table = std::make_unique<RepeatTable>();
        table->Observe("victim\n", 0);
        table->Observe("victim\n", 1);
        char line[32];
        for (size_t i = 1; i < kMaxKeys; ++i)
        {
            std::snprintf(line, sizeof(line), "filler %zu\n", i);
            table->Observe(line, 10 + i);
        }
        Check(table->Observe("newcomer\n", 1000).write, "a new key evicts the least recently seen one");
        std::vector<std::string> out;
        CollectAll(*table, 60000, out);
        for (const std::string& summary : out)
            Check(summary.find("victim") == std::string::npos, "the evicted entry's count is dropped");
        Check(table->Observe("victim\n", 60001).write, "the evicted line is new again");
    }

    void TestSummaryCapPerCall()
    {
        auto table = std::make_unique<RepeatTable>();
        char line[32];
        for (int i = 0; i < 10; ++i)
        {
            std::snprintf(line, sizeof(line), "burst %d\n", i);
            table->Observe(line, 0);
            table->Observe(line, 1);
        }
        std::vector<std::string> out;
        CollectAll(*table, 6000, out);
        Check(out.size() == kMaxSummariesPerCall, "one call writes at most kMaxSummariesPerCall summaries");
        out.clear();
        CollectAll(*table, 6001, out);
        Check(out.size() == 10 - kMaxSummariesPerCall, "the rest wait for the next call");

        std::string longLine(1000, 'y');
        longLine += "\n";
        table->Observe(longLine.c_str(), 7000);
        table->Observe(longLine.c_str(), 7001);
        out.clear();
        CollectAll(*table, 13000, out);
        Check(out.size() == 1 && out[0].size() < kSummaryLineCap && out[0].find(" x1 in the last 6s") != std::string::npos,
              "a long line's summary quotes a capped copy");
    }

    // Feeds raw bytes through StreamLineLimiter, recording everything written
    // to the underlying file sink.
    struct StreamHarness
    {
        std::unique_ptr<RepeatTable> table = std::make_unique<RepeatTable>();
        std::unique_ptr<StreamLineLimiter> limiter = std::make_unique<StreamLineLimiter>();
        std::string output;
        uint64_t now = 0;

        void Feed(const char* text)
        {
            FeedBytes(text, std::strlen(text));
        }

        void FeedBytes(const char* data, size_t len)
        {
            limiter->Feed(data, len, *this, [this](const char* out, size_t outLen) {
                output.append(out, outLen);
            });
        }

        void FeedOneByOne(const char* text)
        {
            const size_t len = std::strlen(text);
            for (size_t i = 0; i < len; ++i)
                FeedBytes(text + i, 1);
        }

        void Flush()
        {
            limiter->Flush(*this, [this](const char* out, size_t outLen) {
                output.append(out, outLen);
            });
        }

        std::string MakeTs() const
        {
            char buf[32];
            const unsigned secs = static_cast<unsigned>((now / 1000) % 60);
            const unsigned mins = static_cast<unsigned>((now / 60000) % 60);
            const unsigned usec = static_cast<unsigned>((now % 1000) * 1000);
            std::snprintf(buf, sizeof(buf), "2026-12-13 10:%02u:%02u.%06u ", mins, secs, usec);
            return std::string(buf);
        }

        // Simulates one StockLogWriteLine(text) call (timestamp + text).
        void StockCall(const char* text)
        {
            const std::string ts = MakeTs();
            FeedBytes(ts.data(), ts.size());
            Feed(text);
        }

        Decision Decide(const char* line, SummaryLine* out, size_t max, size_t& count)
        {
            const Decision d = table->Observe(line, now);
            count = d.write ? table->CollectExpired(now, out, max) : 0;
            return d;
        }

        void Uncount(const char* line) { table->Uncount(line); }

        size_t CountOccurrences(const std::string& needle) const
        {
            size_t count = 0;
            size_t pos = 0;
            while ((pos = output.find(needle, pos)) != std::string::npos)
            {
                ++count;
                pos += needle.size();
            }
            return count;
        }
    };

    void TestTimestampMatching()
    {
        Check(MatchTimestampPrefix("2026-12-13 10:41:05.997580 hi", 29) == 27, "27-byte microsecond timestamp");
        Check(MatchTimestampPrefix("2026-12-13 10:41:05 hi", 22) == 20, "20-byte second timestamp");
        Check(MatchTimestampPrefix("2026-12-13 10:41:05.99", 22) == 0, "truncated fractional timestamp does not match");
        Check(MatchTimestampPrefix("not a timestamp at all here", 27) == 0, "plain text does not match");
        Check(EndsWithNewline("x\n") && !EndsWithNewline("x"), "newline detection");
    }

    // Direct FUN_0081e660 ostream multi-<< chain (Catch_0068326e Ogre exception).
    void TestDirectOstreamMultiPartLine()
    {
        const char* prefix = "Ogre Rendering Exception Seen: ";
        const char* body =
            "OGRE EXCEPTION(3:RenderingAPIException): Unable to set D3D11 vertex declaration in D3D11VertexDeclaration::getILayoutByShader";

        StreamHarness h;
        for (int i = 0; i < 1000; ++i)
        {
            h.now = static_cast<uint64_t>(i) * 4; // 0..3996 ms (all inside 5s window)
            const std::string ts = h.MakeTs();
            h.FeedBytes(ts.data(), ts.size());
            h.Feed(prefix);
            h.Feed(body);
            h.Feed("\r\n");
        }
        Check(h.CountOccurrences("Ogre Rendering Exception Seen: ") == 1,
              "1000 identical multi-<< ostream lines inside window write one copy");

        h.now = 6000;
        {
            const std::string ts = h.MakeTs();
            h.FeedBytes(ts.data(), ts.size());
            h.Feed(prefix);
            h.Feed(body);
            h.Feed("\r\n");
        }
        Check(h.CountOccurrences(" x999 in the last 6s (OpenShim rate-limits repeats)\r\n") == 1,
              "after window: one summary counting 999 repeats");
        // Summary line + 2 actual lines = 3 occurrences of the prefix.
        Check(h.CountOccurrences("Ogre Rendering Exception Seen: ") == 3,
              "after window: original + summary + new copy");

        // Same sequence delivered 1 byte at a time must behave identically.
        StreamHarness byteByByte;
        for (int i = 0; i < 10; ++i)
        {
            byteByByte.now = static_cast<uint64_t>(i) * 100;
            const std::string full = byteByByte.MakeTs() + prefix + body + "\r\n";
            byteByByte.FeedOneByOne(full.c_str());
        }
        Check(byteByByte.CountOccurrences("Ogre Rendering Exception Seen: ") == 1,
              "1-byte-at-a-time WriteFile delivery still limits repeats");
    }

    // Two-part StockLogWriteLine calls: prefix (no newline), then tail ending in \r\n.
    void TestTwoPartStockLines()
    {
        // Same prefix+tail 1,000 times inside window -> 1 pair written, 1 summary after window.
        StreamHarness h;
        for (int i = 0; i < 1000; ++i)
        {
            h.now = static_cast<uint64_t>(i) * 4;
            h.StockCall("Ogre Rendering Exception Seen: ");
            h.StockCall("Unable to set D3D11 vertex declaration\r\n");
        }
        Check(h.CountOccurrences("Ogre Rendering Exception Seen: ") == 1,
              "1000 identical two-part pairs inside window write one prefix");
        Check(h.CountOccurrences("Unable to set D3D11 vertex declaration\r\n") == 1,
              "1000 identical two-part pairs inside window write one tail");

        h.now = 6000;
        h.StockCall("Ogre Rendering Exception Seen: ");
        h.StockCall("Unable to set D3D11 vertex declaration\r\n");
        Check(h.CountOccurrences("Ogre Rendering Exception Seen: Unable to set D3D11 vertex declaration x999 in the last 6s") == 1,
              "after window: one summary for the combined two-part line");
        Check(h.CountOccurrences("Unable to set D3D11 vertex declaration\r\n") == 2,
              "after window: new pair written once");

        // Alternating two different tails -> each pair limited independently.
        StreamHarness alt;
        for (int i = 0; i < 20; ++i)
        {
            alt.now = static_cast<uint64_t>(i) * 100;
            alt.StockCall("Loading ");
            alt.StockCall((i % 2 == 0) ? "abc\r\n" : "def\r\n");
        }
        Check(alt.CountOccurrences("abc\r\n") == 1 && alt.CountOccurrences("def\r\n") == 1,
              "alternating two-part tails each write once inside window");
        alt.now = 6000;
        alt.StockCall("Loading ");
        alt.StockCall("abc\r\n");
        alt.now = 6010;
        alt.StockCall("Loading ");
        alt.StockCall("def\r\n");
        Check(alt.CountOccurrences("Loading abc x9 in the last 6s") == 1,
              "first alternating pair summarised with its own count");
        // def's window opened at 100 ms and was flushed by CollectExpired at 6000 ms (5900 ms -> 5s).
        Check(alt.CountOccurrences("Loading def x9 in the last 5s") == 1,
              "second alternating pair summarised with its own count");
        Check(alt.CountOccurrences("Loading  x") == 0,
              "shared prefix never leaks its own summary");
    }

    void TestPrintPairs()
    {
        StreamHarness h;
        h.StockCall("[LOGSPAM] identical spam line");
        h.StockCall("\r\n");
        Check(h.CountOccurrences("[LOGSPAM] identical spam line") == 1, "first print pair is written");
        const size_t firstSize = h.output.size();

        for (int i = 1; i <= 3; ++i)
        {
            h.now = static_cast<uint64_t>(i) * 100;
            h.StockCall("[LOGSPAM] identical spam line");
            h.StockCall(i == 2 ? "\n" : "\r\n");
        }
        Check(h.output.size() == firstSize, "repeat print pairs inside the window are swallowed");

        h.now = 6000;
        h.StockCall("[LOGSPAM] identical spam line");
        h.StockCall("\r\n");
        Check(h.CountOccurrences("[LOGSPAM] identical spam line x3 in the last 6s (OpenShim rate-limits repeats)\r\n") == 1,
              "expired-window print pair writes one summary");
        Check(h.CountOccurrences("[LOGSPAM] identical spam line") == 3,
              "original + summary + new copy");
    }

    void TestMultiPartLineIsNotCounted()
    {
        StreamHarness h;
        const char* names[] = { "abc\r\n", "def\r\n", "ghi\r\n", "jkl\r\n" };
        for (int i = 0; i < 4; ++i)
        {
            h.now = static_cast<uint64_t>(i) * 3000;
            h.StockCall("Loading ");
            h.StockCall(names[i]);
        }
        h.now = 20000;
        h.StockCall("Loading ");
        h.StockCall("mno\r\n");
        Check(h.CountOccurrences("Loading ") == 5, "every prefix of distinct multi-part lines is written");
        Check(h.CountOccurrences("abc\r\n") == 1 && h.CountOccurrences("mno\r\n") == 1,
              "every tail of distinct multi-part lines is written");
        Check(h.CountOccurrences(" in the last ") == 0,
              "a written-out fragment is never summarised as dropped");
    }

    // #1352: a stock line with no newline at all, logged back to back
    // (each stock call is timestamped, so each timestamp starts a new record).
    void TestNewlinelessRepeatsAreLimited()
    {
        const char* spam = "Unit \"avtank_wingman\" tried to leave the world: x=0.000000 z=0.000000";
        StreamHarness h;
        for (int i = 0; i < 100; ++i)
        {
            h.now = static_cast<uint64_t>(i) * 25;
            h.StockCall(spam);
        }
        Check(h.CountOccurrences(spam) == 1, "back-to-back newline-less copies write one copy");

        h.now = 2600;
        h.StockCall("[RECORD START]::geyser\r\n");
        Check(h.CountOccurrences(spam) == 2 && h.CountOccurrences("[RECORD START]::geyser\r\n") == 1,
              "a different line after a kept copy writes that copy first");

        for (int i = 0; i < 50; ++i)
        {
            h.now = 3000 + static_cast<uint64_t>(i) * 25;
            h.StockCall(spam);
        }
        Check(h.CountOccurrences(spam) == 2, "copies after another whole line are limited again");

        h.now = 12000;
        h.StockCall(spam);
        h.Flush();
        // Copy 0 flushed at 25 ms (windowStart = 25), copy 99 was written out
        // and uncounted at 2600 ms (98 held), copies 0..48 of the second burst
        // were held (49 held -> 147 total), and copy 49 flushed at 12000 ms
        // (11975 ms -> 11s), writing the summary and itself.
        Check(h.CountOccurrences(" x147 in the last 11s (OpenShim rate-limits repeats)\r\n") == 1,
              "after the window: one summary (the written-out copy uncounted)");
        Check(h.CountOccurrences(spam) == 4, "2 prior + 1 summary + 1 new copy");
    }

    void TestOverlongLineAndFlush()
    {
        StreamHarness h;
        std::string huge(kMaxBufferedLine + 500, 'x');
        huge += "\r\n";
        const std::string ts = h.MakeTs();
        h.FeedBytes(ts.data(), ts.size());
        h.FeedBytes(huge.data(), huge.size());
        Check(h.output == ts + huge, "over-long line passes through intact without truncation");

        StreamHarness f;
        f.StockCall("final line without newline");
        Check(f.output.empty(), "unterminated trailing line waits in buffer until newline, next ts, or flush");
        f.Flush();
        Check(f.CountOccurrences("final line without newline") == 1, "Flush emits buffered trailing line");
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
    TestOtherLinesExpiredCountsAreFlushed();
    TestNoSummaryWithoutHeldRepeats();
    TestEvictionDropsHeldCount();
    TestSummaryCapPerCall();
    TestTimestampMatching();
    TestDirectOstreamMultiPartLine();
    TestTwoPartStockLines();
    TestPrintPairs();
    TestMultiPartLineIsNotCounted();
    TestNewlinelessRepeatsAreLimited();
    TestOverlongLineAndFlush();
    TestSummaryText();
    if (OpenShimTest::FailureCount() != 0)
    {
        std::fprintf(stderr, "stock_log_repeat_policy_tests: %d check(s) failed\n",OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("stock_log_repeat_policy_tests: all checks passed\n");
    return 0;
}
