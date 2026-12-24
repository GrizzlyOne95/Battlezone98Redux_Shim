#include "crash_filter_chain.h"

#include "test_check.h"

namespace
{
    using Filter = int (*)();
    int Ours() { return 1; }
    int Runtime() { return 2; }
    int Other() { return 3; }

    Filter g_Top = nullptr;
    Filter SetTop(Filter filter)
    {
        const Filter previous = g_Top;
        g_Top = filter;
        return previous;
    }

    BZROpenShim::CrashFilterChain::SetResult<Filter> Set(std::atomic<Filter>& next, Filter requested)
    {
        return BZROpenShim::CrashFilterChain::Set<Filter>(&Ours, next, requested, &SetTop);
    }

    void TestRuntimeStartingLaterIsChained()
    {
        g_Top = &Ours;
        std::atomic<Filter> next{ nullptr };
        const auto result = Set(next, &Runtime);
        CHECK(result.chained);
        CHECK(result.previous == nullptr);
        CHECK(g_Top == &Ours);
        CHECK(next.load() == &Runtime);
    }

    void TestTemporaryFilterAndRestore()
    {
        g_Top = &Ours;
        std::atomic<Filter> next{ &Runtime };
        const auto set = Set(next, &Other);
        CHECK(set.previous == &Runtime);
        CHECK(next.load() == &Other);
        Set(next, set.previous);
        CHECK(g_Top == &Ours);
        CHECK(next.load() == &Runtime);
    }

    void TestClearingKeepsOurs()
    {
        g_Top = &Ours;
        std::atomic<Filter> next{ &Runtime };
        CHECK(Set(next, nullptr).previous == &Runtime);
        CHECK(g_Top == &Ours);
        CHECK(next.load() == nullptr);
    }

    void TestNeverChainsOursToItself()
    {
        g_Top = &Ours;
        std::atomic<Filter> next{ &Runtime };
        CHECK(!Set(next, &Ours).chained);
        CHECK(g_Top == &Ours);
        CHECK(next.load() == &Runtime);
    }

    void TestUnseenFilterOnTopIsLeftAlone()
    {
        g_Top = &Other;
        std::atomic<Filter> next{ nullptr };
        const auto result = Set(next, &Runtime);
        CHECK(!result.chained);
        CHECK(result.previous == &Other);
        CHECK(g_Top == &Runtime);
        CHECK(next.load() == nullptr);
    }
}

int main()
{
    TestRuntimeStartingLaterIsChained();
    TestTemporaryFilterAndRestore();
    TestClearingKeepsOurs();
    TestNeverChainsOursToItself();
    TestUnseenFilterOnTopIsLeftAlone();
    return OpenShimTest::ExitCode();
}
