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

    // One thread's logger calls through ProcessCall, recording what reaches
    // the stock writer.
    struct CallHarness
    {
        std::unique_ptr<RepeatTable> table = std::make_unique<RepeatTable>();
        std::unique_ptr<ThreadLineState> state = std::make_unique<ThreadLineState>();
        std::vector<std::string> written;
        uint64_t now = 0;

        void Call(const char* text)
        {
            ProcessCall(*state, text, *this, [this](const char* out) { written.push_back(out ? out : "<null>"); });
        }

        Decision Decide(const char* line, SummaryLine* out, size_t max, size_t& count)
        {
            const Decision d = table->Observe(line, now);
            count = d.write ? table->CollectExpired(now, out, max) : 0;
            return d;
        }

        void Uncount(const char* line) { table->Uncount(line); }

        bool Wrote(const std::vector<std::string>& expected) const { return written == expected; }
    };

    void TestPrintPairs()
    {
        CallHarness h;
        h.Call("[LOGSPAM] identical spam line");
        h.Call("\n");
        Check(h.Wrote({ "[LOGSPAM] identical spam line", "\n" }), "first print pair is written unchanged");

        for (int i = 1; i <= 3; ++i)
        {
            h.now = static_cast<uint64_t>(i) * 100;
            h.Call("[LOGSPAM] identical spam line");
            h.Call(i == 2 ? "\r\n" : "\n");
        }
        Check(h.written.size() == 2, "repeat pairs inside the window are swallowed (\\n and \\r\\n)");

        h.now = 6000;
        h.Call("[LOGSPAM] identical spam line");
        h.Call("\n");
        Check(h.Wrote({ "[LOGSPAM] identical spam line", "\n",
                        "[LOGSPAM] identical spam line x3 in the last 6s (OpenShim rate-limits repeats)\n",
                        "[LOGSPAM] identical spam line", "\n" }),
              "expired-window pair writes the summary (each pair counted once), then the pair");
    }

    void TestHeldFragmentThenContinuation()
    {
        CallHarness h;
        h.Call("value=");
        h.Call("\n");
        h.now = 100;
        h.Call("value=");
        Check(h.written.size() == 2, "a held fragment is not written yet");
        h.Call("42\n");
        Check(h.Wrote({ "value=", "\n", "value=", "42\n" }), "held fragment then its continuation, in order");

        h.Call("value=");
        h.Call(nullptr);
        Check(h.written.size() == 6 && h.written[4] == "value=" && h.written[5] == "<null>",
              "a null call writes the held fragment first");
    }

    void TestMultiPartLineIsNotCounted()
    {
        CallHarness h;
        const char* names[] = { "abc\n", "def\n", "ghi\n", "jkl\n" };
        for (int i = 0; i < 4; ++i)
        {
            h.now = static_cast<uint64_t>(i) * 3000;
            h.Call("Loading ");
            h.Call(names[i]);
        }
        h.now = 20000;
        h.Call("Loading ");
        h.Call("mno\n");
        Check(h.written.size() == 10, "every part of every multi-part line is written");
        for (const std::string& w : h.written)
            Check(w.find(" in the last ") == std::string::npos, "a written-out fragment is never summarised as dropped");
    }

    void TestLineStartRules()
    {
        CallHarness h;
        h.Call("abc\n");
        h.Call("abc\n");
        Check(h.written.size() == 1, "a repeated whole line is held");
        h.Call("prefix ");
        h.Call("abc\n");
        Check(h.Wrote({ "abc\n", "prefix ", "abc\n" }), "the tail of an unfinished line always passes");
        h.Call("");
        Check(h.written.size() == 4, "empty text passes");

        std::string longFragment(kMaxDeferredFragment + 1, 'x');
        h.Call(longFragment.c_str());
        h.Call("\n");
        h.Call(longFragment.c_str());
        Check(h.written.size() == 7 && h.written.back() == longFragment, "an over-long fragment is never held");
        Check(EndsWithNewline("x\n") && !EndsWithNewline("x"), "newline detection");
    }

    // #1352: a stock line with no newline at all, logged back to back
    // (each stock call is timestamped, so each call is a whole line).
    void TestNewlinelessRepeatsAreLimited()
    {
        const char* spam = "Unit \"avtank_wingman\" tried to leave the world: x=0.000000 z=0.000000";
        CallHarness h;
        for (int i = 0; i < 100; ++i)
        {
            h.now = static_cast<uint64_t>(i) * 25;
            h.Call(spam);
        }
        Check(h.Wrote({ spam }), "back-to-back newline-less copies write one copy");

        h.now = 2600;
        h.Call("[RECORD START]::geyser\n");
        Check(h.Wrote({ spam, spam, "[RECORD START]::geyser\n" }),
              "a different line after a kept copy writes that copy first, as before");

        for (int i = 0; i < 50; ++i)
        {
            h.now = 3000 + static_cast<uint64_t>(i) * 25;
            h.Call(spam);
        }
        Check(h.written.size() == 3, "copies after another whole line are limited again");

        h.now = 12000;
        h.Call(spam);
        Check(h.written.size() == 5 && h.written[3].find(" x148 in the last 12s") != std::string::npos &&
                  h.written[4] == spam,
              "after the window: one summary (the written-out copy uncounted), then the line");

        CallHarness m;
        m.Call("Loading ");
        m.Call("Loading ");
        m.Call("abc\n");
        Check(m.Wrote({ "Loading ", "Loading ", "abc\n" }),
              "an identical opener is the only text taken as a new copy");
        CallHarness c;
        c.Call("Loading ");
        c.Call("abc\n");
        c.now = 100;
        c.Call("Loading ");
        c.Call("def\n");
        Check(c.Wrote({ "Loading ", "abc\n", "Loading ", "def\n" }), "multi-part lines still write every part");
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
    TestPrintPairs();
    TestHeldFragmentThenContinuation();
    TestMultiPartLineIsNotCounted();
    TestNewlinelessRepeatsAreLimited();
    TestLineStartRules();
    TestSummaryText();
    if (OpenShimTest::FailureCount() != 0)
    {
        std::fprintf(stderr, "stock_log_repeat_policy_tests: %d check(s) failed\n",OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("stock_log_repeat_policy_tests: all checks passed\n");
    return 0;
}
