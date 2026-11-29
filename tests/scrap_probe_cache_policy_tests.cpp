// Tests for the scavenger path-probe cost bound (include/scrap_probe_cache_policy.h).

#include "scrap_probe_cache_policy.h"

#include "test_check.h"

#include <limits>

using OpenShimTest::Check;

namespace
{
    using namespace BZROpenShim::ScrapProbeCachePolicy;

    Entry At(float time, float cx, float cz, float sx, float sz)
    {
        Entry e;
        e.time = time;
        e.craftX = cx;
        e.craftZ = cz;
        e.scrapX = sx;
        e.scrapZ = sz;
        e.pathLength = 100.0f;
        e.badPath = false;
        return e;
    }

    void TestReuse()
    {
        const Entry e = At(10.0f, 0, 0, 50, 50);
        Check(Reusable(e, 10.0f, 0, 0, 50, 50), "same step reuses");
        Check(Reusable(e, 39.9f, 100, 10, 50.5f, 50), "young, moved 100 m reuses");
        Check(!Reusable(e, 40.1f, 0, 0, 50, 50), "too old");
        Check(!Reusable(e, 9.0f, 0, 0, 50, 50), "time went backwards (load)");
        Check(!Reusable(e, 11.0f, 150, 0, 50, 50), "craft moved 150 m");
        Check(!Reusable(e, 11.0f, 0, 0, 51, 50), "scrap moved 1 m");
        Check(!Reusable(e, std::numeric_limits<float>::quiet_NaN(), 0, 0, 50, 50), "nan time");

        Entry bad = e;
        bad.badPath = true;
        Check(Reusable(bad, 11.0f, 20, 0, 50, 50), "bad path reused near probe spot");
        Check(!Reusable(bad, 11.0f, 40, 0, 50, 50), "bad path dropped after 40 m move");
    }

    void TestStale()
    {
        Entry e = At(10.0f, 0, 0, 50, 50);
        Check(StaleUsable(e, 65.0f, 50, 50), "expired good entry usable over budget");
        Check(!StaleUsable(e, 71.0f, 50, 50), "past evict age");
        Check(!StaleUsable(e, 20.0f, 52, 50), "scrap moved");
        e.badPath = true;
        Check(StaleUsable(e, 20.0f, 50, 50), "stale bad path keeps the penalty");
        Check(UnprobedLength(100.0f) > 100.0f, "unprobed pads straight distance");
    }

    void TestEstimate()
    {
        Entry e = At(10.0f, 0, 0, 50, 50);
        e.straightAtProbe = 70.0f;
        e.pathLength = 100.0f;
        Check(EstimatedLength(e, 40.0f) == 70.0f, "detour kept as craft closes in");
        e.pathLength = 60.0f;
        Check(EstimatedLength(e, 40.0f) == 40.0f, "negative detour clamps to straight");
    }

    void TestBudget()
    {
        Budget b;
        for (int i = 0; i < kProbesPerStep; ++i)
            Check(b.TryTake(1.0f), "within budget");
        Check(!b.TryTake(1.0f), "over budget in same step");
        for (int i = 0; i < kProbesPerStep; ++i)
            Check(b.TryTake(1.1f), "new step refills");
        Check(!b.TryTake(1.1f), "new step also capped");
    }

    void TestTimeBudget()
    {
        Budget b;
        Check(b.TryTake(1.0f), "first probe allowed");
        b.Spend(2.5f);
        Check(!b.TryTake(1.0f), "second refused after 2.5 ms");
        Check(b.TryTake(1.1f), "new step resets time");

        Budget c;
        for (int i = 0; i < kProbesPerStep; ++i)
        {
            Check(c.TryTake(2.0f), "cheap probe allowed");
            c.Spend(0.1f);
        }
        Check(!c.TryTake(2.0f), "count cap still applies");
    }

    void TestDistance()
    {
        const float inf = std::numeric_limits<float>::infinity();
        Check(WithinProbeDistance(0.0f), "zero within");
        Check(WithinProbeDistance(kMaxProbeDistance), "cap itself within");
        Check(!WithinProbeDistance(kMaxProbeDistance + 0.1f), "over cap");
        Check(!WithinProbeDistance(inf), "inf");
        Check(!WithinProbeDistance(std::numeric_limits<float>::quiet_NaN()), "nan");
    }

    void TestEvict()
    {
        const Entry e = At(10.0f, 0, 0, 0, 0);
        Check(!Evictable(e, 60.0f), "50 s old kept");
        Check(Evictable(e, 70.5f), "60 s old swept");
        Check(Evictable(e, 5.0f), "future entry swept");
    }
}

int main()
{
    TestReuse();
    TestEstimate();
    TestStale();
    TestBudget();
    TestTimeBudget();
    TestDistance();
    TestEvict();
    return OpenShimTest::ExitCode();
}
