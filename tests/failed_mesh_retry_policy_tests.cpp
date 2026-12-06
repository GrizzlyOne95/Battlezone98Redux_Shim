#include "failed_mesh_retry_policy.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::FailedMeshRetry;

namespace
{
    void TestUnknownNameCalls()
    {
        FailureTable t;
        const Decision d = t.Before(MakeName("observer"), 1000);
        Check(d.call && !d.firstLimit, "a name that never failed is built");
        Check(t.Size() == 0, "asking does not record anything");
    }

    void TestFailureLimitsForInterval()
    {
        FailureTable t;
        const MeshName n = MakeName("observer");
        t.After(n, false, 1000);
        Decision d = t.Before(n, 1001);
        Check(!d.call && d.firstLimit, "the first retry after a failure is skipped and reported");
        d = t.Before(n, 1000 + kRetryIntervalMs - 1);
        Check(!d.call && !d.firstLimit, "later skips in the window are not reported again");
        d = t.Before(n, 1000 + kRetryIntervalMs);
        Check(d.call, "the retry runs once the interval has passed");
    }

    void TestFailureAgainRestartsWindow()
    {
        FailureTable t;
        const MeshName n = MakeName("observer");
        t.After(n, false, 1000);
        t.After(n, false, 7000);
        Check(!t.Before(n, 7000 + kRetryIntervalMs - 1).call, "a second failure opens a new window");
        Check(t.Before(n, 7000 + kRetryIntervalMs).call, "and it ends after the interval");
        Check(t.Size() == 1, "one entry per name");
    }

    void TestReportedOncePerName()
    {
        FailureTable t;
        const MeshName n = MakeName("observer");
        t.After(n, false, 0);
        Check(t.Before(n, 1).firstLimit, "first skip reported");
        t.After(n, false, 6000);
        Check(!t.Before(n, 6001).firstLimit, "a name stays reported while it keeps failing");
    }

    void TestSuccessForgets()
    {
        FailureTable t;
        const MeshName n = MakeName("observer");
        t.After(n, false, 1000);
        t.After(n, true, 1500);
        Check(t.Size() == 0, "a success clears the name");
        Check(t.Before(n, 1600).call, "and the next build runs at once");
        t.After(n, false, 2000);
        Check(t.Before(n, 2001).firstLimit, "a name that fails again after a success is reported again");
    }

    void TestSuccessOfUnknownNameRecordsNothing()
    {
        FailureTable t;
        t.After(MakeName("avtank"), true, 1000);
        Check(t.Size() == 0, "a success of a name that never failed adds nothing");
    }

    void TestNamesAreIndependent()
    {
        FailureTable t;
        t.After(MakeName("observer"), false, 1000);
        Check(t.Before(MakeName("avtank"), 1001).call, "another name is not limited");
        Check(!t.Before(MakeName("observer"), 1001).call, "the failed name is");
    }

    void TestNameMatchesStockPrecision()
    {
        // Stock builds "%.*s.mesh" with precision 10: the name ends at a NUL
        // or after 10 bytes.
        const MeshName longName = MakeName("abcdefghijKLMN");
        Check(std::strcmp(longName.text, "abcdefghij") == 0, "names are cut at 10 bytes");
        const MeshName shortName = MakeName("obs\0garbage");
        Check(std::strcmp(shortName.text, "obs") == 0, "names end at the NUL");
        Check(MakeName(nullptr).text[0] == '\0', "null gives an empty name");

        FailureTable t;
        t.After(MakeName("abcdefghijXX"), false, 1000);
        Check(!t.Before(MakeName("abcdefghijYY"), 1001).call, "names equal in their first 10 bytes are one mesh");
        Check(t.Before(MakeName("abcdefghi"), 1001).call, "a shorter prefix is another name");
    }

    void TestEvictionReplacesOldestFailure()
    {
        auto t = std::make_unique<FailureTable>();
        char buf[16];
        for (size_t i = 0; i < kMaxNames; ++i)
        {
            std::snprintf(buf, sizeof(buf), "m%zu", i);
            t->After(MakeName(buf), false, 1000 + i);
        }
        Check(t->Size() == kMaxNames, "the table fills to kMaxNames");
        t->After(MakeName("newcomer"), false, 2000);
        Check(t->Size() == kMaxNames, "a full table stays bounded");
        Check(t->Before(MakeName("m0"), 2001).call, "the oldest failure was evicted");
        Check(!t->Before(MakeName("m1"), 2001).call, "the next oldest was kept");
        Check(!t->Before(MakeName("newcomer"), 2001).call, "the new failure is recorded");
    }

    void TestClear()
    {
        FailureTable t;
        t.After(MakeName("observer"), false, 1000);
        t.Clear();
        Check(t.Size() == 0, "clear empties the table");
        const Decision d = t.Before(MakeName("observer"), 1001);
        Check(d.call, "a cleared name is built again");
        t.After(MakeName("observer"), false, 1002);
        Check(t.Before(MakeName("observer"), 1003).firstLimit, "and is reported again in the new mission");
    }
}

int main()
{
    TestUnknownNameCalls();
    TestFailureLimitsForInterval();
    TestFailureAgainRestartsWindow();
    TestReportedOncePerName();
    TestSuccessForgets();
    TestSuccessOfUnknownNameRecordsNothing();
    TestNamesAreIndependent();
    TestNameMatchesStockPrecision();
    TestEvictionReplacesOldestFailure();
    TestClear();
    if (OpenShimTest::FailureCount() != 0)
    {
        std::fprintf(stderr, "failed_mesh_retry_policy_tests: %d check(s) failed\n", OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("failed_mesh_retry_policy_tests: all checks passed\n");
    return 0;
}
