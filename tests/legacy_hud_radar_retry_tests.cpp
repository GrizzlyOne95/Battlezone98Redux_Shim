#include "legacy_hud_radar_retry.h"

#include <cstdio>
#include <cstring>

using namespace BZROpenShim;

namespace
{
    int g_failures = 0;

    void Check(bool cond, const char* expr, int line)
    {
        if (!cond)
        {
            std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
            ++g_failures;
        }
    }

#define CHECK(expr) Check((expr), #expr, __LINE__)

    uint32_t AddrForRow(const char* name)
    {
        if (std::strcmp(name, "LegacyHudRadarBackdropCall") == 0) return 0x00494069u;
        if (std::strcmp(name, "LegacyHudRadarBackdrop") == 0) return 0x00493EA0u;
        if (std::strcmp(name, "RadarProjRadius") == 0) return 0x00900001u;
        if (std::strcmp(name, "RadarProjCentreX") == 0) return 0x00900002u;
        if (std::strcmp(name, "RadarProjCentreY") == 0) return 0x00900003u;
        return 0u;
    }

    void TestUsualOrderBindsAndInstallsImmediately()
    {
        LegacyHudRadarBinder binder;
        int resolveCalls = 0;
        int installCalls = 0;
        LegacyHudRadarAddresses installed{};
        const char* failedRow = "sentinel";

        const auto r1 = binder.TryBindAndInstall(
            1000,
            [&](const char* name, uint32_t& out) {
                ++resolveCalls;
                out = AddrForRow(name);
                return LegacyHudRadarRowStatus::Bound;
            },
            [&](const LegacyHudRadarAddresses& addrs) {
                ++installCalls;
                installed = addrs;
                return true;
            },
            &failedRow);

        CHECK(r1 == LegacyHudRadarStepResult::Installed);
        CHECK(binder.Installed());
        CHECK(!binder.PermanentlyFailed());
        CHECK(failedRow == nullptr);
        CHECK(resolveCalls == 5);
        CHECK(installCalls == 1);
        CHECK(installed.radarCall == 0x00494069u);
        CHECK(installed.radarBackdrop == 0x00493EA0u);
        CHECK(installed.radarRadius == 0x00900001u);
        CHECK(installed.radarCx == 0x00900002u);
        CHECK(installed.radarCy == 0x00900003u);

        // Subsequent calls are no-ops and do not re-resolve or re-install.
        const auto r2 = binder.TryBindAndInstall(
            2000,
            [&](const char*, uint32_t&) {
                ++resolveCalls;
                return LegacyHudRadarRowStatus::Bound;
            },
            [&](const LegacyHudRadarAddresses&) {
                ++installCalls;
                return true;
            });
        CHECK(r2 == LegacyHudRadarStepResult::NoOp);
        CHECK(resolveCalls == 5);
        CHECK(installCalls == 1);
    }

    void TestExuActiveFirstDefersThrottlesThenRecovers()
    {
        LegacyHudRadarBinder binder;
        bool exuActive = true;
        int installCalls = 0;
        int resolveCalls = 0;
        const char* failedRow = nullptr;

        auto resolver = [&](const char* name, uint32_t& out) {
            ++resolveCalls;
            if (exuActive && std::strcmp(name, "LegacyHudRadarBackdropCall") == 0)
            {
                out = 0;
                return LegacyHudRadarRowStatus::Mismatch;
            }
            out = AddrForRow(name);
            return LegacyHudRadarRowStatus::Bound;
        };
        auto installer = [&](const LegacyHudRadarAddresses&) {
            ++installCalls;
            return true;
        };

        // First attempt while EXU owns the call site -> deferred (log once), no write.
        const auto r1 = binder.TryBindAndInstall(1000, resolver, installer, &failedRow);
        CHECK(r1 == LegacyHudRadarStepResult::DeferredFirstTime);
        CHECK(!binder.Installed());
        CHECK(!binder.PermanentlyFailed());
        CHECK(installCalls == 0);
        CHECK(failedRow != nullptr && std::strcmp(failedRow, "LegacyHudRadarBackdropCall") == 0);
        CHECK(resolveCalls == 5);

        // Within retry interval -> throttled NoOp, no resolver or installer call.
        const auto r2 = binder.TryBindAndInstall(1499, resolver, installer, &failedRow);
        CHECK(r2 == LegacyHudRadarStepResult::NoOp);
        CHECK(resolveCalls == 5);
        CHECK(installCalls == 0);

        // At interval while EXU still active -> DeferredAgain (quiet), still no write.
        const auto r3 = binder.TryBindAndInstall(1500, resolver, installer, &failedRow);
        CHECK(r3 == LegacyHudRadarStepResult::DeferredAgain);
        CHECK(resolveCalls == 10);
        CHECK(installCalls == 0);

        // EXU restores stock bytes; still throttled at 1999.
        exuActive = false;
        const auto r4 = binder.TryBindAndInstall(1999, resolver, installer);
        CHECK(r4 == LegacyHudRadarStepResult::NoOp);
        CHECK(installCalls == 0);

        // Next retry at 2000 succeeds and installs immediately.
        const auto r5 = binder.TryBindAndInstall(2000, resolver, installer, &failedRow);
        CHECK(r5 == LegacyHudRadarStepResult::Installed);
        CHECK(binder.Installed());
        CHECK(installCalls == 1);
        CHECK(failedRow == nullptr);
    }

    void TestRedirectCallTargetRaceDefersAndRetries()
    {
        LegacyHudRadarBinder binder;
        bool redirectOk = false;
        int installCalls = 0;
        const char* failedRow = nullptr;

        auto resolver = [](const char* name, uint32_t& out) {
            out = AddrForRow(name);
            return LegacyHudRadarRowStatus::Bound;
        };
        auto installer = [&](const LegacyHudRadarAddresses&) {
            ++installCalls;
            return redirectOk;
        };

        // Guard check passed, but RedirectCallTarget saw non-stock bytes (race).
        const auto r1 = binder.TryBindAndInstall(100, resolver, installer, &failedRow);
        CHECK(r1 == LegacyHudRadarStepResult::DeferredFirstTime);
        CHECK(!binder.Installed());
        CHECK(!binder.PermanentlyFailed());
        CHECK(installCalls == 1);
        CHECK(failedRow != nullptr && std::strcmp(failedRow, "LegacyHudRadarBackdropCall") == 0);

        // Throttled before interval elapses.
        CHECK(binder.TryBindAndInstall(599, resolver, installer) == LegacyHudRadarStepResult::NoOp);
        CHECK(installCalls == 1);

        // Still busy at 600 -> DeferredAgain.
        CHECK(binder.TryBindAndInstall(600, resolver, installer) == LegacyHudRadarStepResult::DeferredAgain);
        CHECK(installCalls == 2);

        // Site returns to stock; next retry at 1100 installs.
        redirectOk = true;
        const auto r4 = binder.TryBindAndInstall(1100, resolver, installer, &failedRow);
        CHECK(r4 == LegacyHudRadarStepResult::Installed);
        CHECK(binder.Installed());
        CHECK(installCalls == 3);
        CHECK(failedRow == nullptr);
    }

    void TestPermanentFailureStopsRetryingEvenWithEarlierMismatch()
    {
        LegacyHudRadarBinder binder;
        int resolveCalls = 0;
        int installCalls = 0;
        const char* failedRow = nullptr;

        // First row mismatches, second row is Missing/Unreadable -> permanent failure.
        const auto r1 = binder.TryBindAndInstall(
            1000,
            [&](const char* name, uint32_t& out) {
                ++resolveCalls;
                if (std::strcmp(name, "LegacyHudRadarBackdropCall") == 0)
                    return LegacyHudRadarRowStatus::Mismatch;
                if (std::strcmp(name, "LegacyHudRadarBackdrop") == 0)
                    return LegacyHudRadarRowStatus::PermanentFailure;
                out = AddrForRow(name);
                return LegacyHudRadarRowStatus::Bound;
            },
            [&](const LegacyHudRadarAddresses&) {
                ++installCalls;
                return true;
            },
            &failedRow);

        CHECK(r1 == LegacyHudRadarStepResult::PermanentFailure);
        CHECK(binder.PermanentlyFailed());
        CHECK(!binder.Installed());
        CHECK(installCalls == 0);
        CHECK(failedRow != nullptr && std::strcmp(failedRow, "LegacyHudRadarBackdrop") == 0);

        // Never retries even after the retry interval has passed.
        const int beforeCalls = resolveCalls;
        const auto r2 = binder.TryBindAndInstall(
            5000,
            [&](const char* name, uint32_t& out) {
                ++resolveCalls;
                out = AddrForRow(name);
                return LegacyHudRadarRowStatus::Bound;
            },
            [&](const LegacyHudRadarAddresses&) {
                ++installCalls;
                return true;
            });
        CHECK(r2 == LegacyHudRadarStepResult::NoOp);
        CHECK(resolveCalls == beforeCalls);
        CHECK(installCalls == 0);
    }

    void TestTickWraparoundHandledCleanly()
    {
        LegacyHudRadarBinder binder;
        bool exuActive = true;
        int installCalls = 0;

        auto resolver = [&](const char* name, uint32_t& out) {
            if (exuActive && std::strcmp(name, "LegacyHudRadarBackdropCall") == 0)
                return LegacyHudRadarRowStatus::Mismatch;
            out = AddrForRow(name);
            return LegacyHudRadarRowStatus::Bound;
        };
        auto installer = [&](const LegacyHudRadarAddresses&) {
            ++installCalls;
            return true;
        };

        // Start near uint32_t wraparound.
        CHECK(binder.TryBindAndInstall(0xFFFFFF00u, resolver, installer) ==
              LegacyHudRadarStepResult::DeferredFirstTime);

        // Delta is 0x1F3 (499 ms) across wrap -> still throttled.
        exuActive = false;
        CHECK(binder.TryBindAndInstall(0x000000F3u, resolver, installer) ==
              LegacyHudRadarStepResult::NoOp);
        CHECK(installCalls == 0);

        // Delta is 0x1F4 (500 ms) across wrap -> retries and installs.
        CHECK(binder.TryBindAndInstall(0x000000F4u, resolver, installer) ==
              LegacyHudRadarStepResult::Installed);
        CHECK(binder.Installed());
        CHECK(installCalls == 1);
    }

    void TestZeroAddressFailsClosedPermanently()
    {
        LegacyHudRadarBinder binder;
        int installCalls = 0;
        const char* failedRow = nullptr;

        // Initial tick == 0 must not be throttled; Bound with addr == 0 fails closed.
        const auto r = binder.TryBindAndInstall(
            0u,
            [](const char* name, uint32_t& out) {
                if (std::strcmp(name, "RadarProjRadius") == 0)
                {
                    out = 0;
                    return LegacyHudRadarRowStatus::Bound;
                }
                out = AddrForRow(name);
                return LegacyHudRadarRowStatus::Bound;
            },
            [&](const LegacyHudRadarAddresses&) {
                ++installCalls;
                return true;
            },
            &failedRow);

        CHECK(r == LegacyHudRadarStepResult::PermanentFailure);
        CHECK(binder.PermanentlyFailed());
        CHECK(!binder.Installed());
        CHECK(installCalls == 0);
        CHECK(failedRow != nullptr && std::strcmp(failedRow, "RadarProjRadius") == 0);
    }

    void TestDeferredTransitionsToPermanentFailureOnRetry()
    {
        LegacyHudRadarBinder binder;
        int attempt = 0;
        int installCalls = 0;
        const char* failedRow = nullptr;

        auto resolver = [&](const char* name, uint32_t& out) {
            if (std::strcmp(name, "LegacyHudRadarBackdropCall") == 0)
                return attempt == 0 ? LegacyHudRadarRowStatus::Mismatch
                                    : LegacyHudRadarRowStatus::PermanentFailure;
            out = AddrForRow(name);
            return LegacyHudRadarRowStatus::Bound;
        };
        auto installer = [&](const LegacyHudRadarAddresses&) {
            ++installCalls;
            return true;
        };

        CHECK(binder.TryBindAndInstall(1000, resolver, installer, &failedRow) ==
              LegacyHudRadarStepResult::DeferredFirstTime);
        CHECK(failedRow != nullptr && std::strcmp(failedRow, "LegacyHudRadarBackdropCall") == 0);

        attempt = 1;
        CHECK(binder.TryBindAndInstall(1500, resolver, installer, &failedRow) ==
              LegacyHudRadarStepResult::PermanentFailure);
        CHECK(binder.PermanentlyFailed());
        CHECK(!binder.Installed());
        CHECK(installCalls == 0);
        CHECK(failedRow != nullptr && std::strcmp(failedRow, "LegacyHudRadarBackdropCall") == 0);

        // Subsequent calls are NoOp.
        CHECK(binder.TryBindAndInstall(5000, resolver, installer) == LegacyHudRadarStepResult::NoOp);
    }
}

int main()
{
    TestUsualOrderBindsAndInstallsImmediately();
    TestExuActiveFirstDefersThrottlesThenRecovers();
    TestRedirectCallTargetRaceDefersAndRetries();
    TestPermanentFailureStopsRetryingEvenWithEarlierMismatch();
    TestTickWraparoundHandledCleanly();
    TestZeroAddressFailsClosedPermanently();
    TestDeferredTransitionsToPermanentFailureOnRetry();

    if (g_failures != 0)
    {
        std::fprintf(stderr, "%d test check(s) failed\n", g_failures);
        return 1;
    }
    return 0;
}
