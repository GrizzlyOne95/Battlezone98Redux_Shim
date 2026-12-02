#include "net_send_interval_policy.h"

#include <cstdio>

namespace
{
    using namespace BZROpenShim::NetSendInterval;

    int g_failures = 0;
    void check(bool ok, const char* text)
    {
        if (!ok)
        {
            std::fprintf(stderr, "FAIL: %s\n", text);
            ++g_failures;
        }
    }
}

int main()
{
    // Configured floor: 0 is off, the rest lands on [16, 48] in 4 ms steps.
    check(ClampConfiguredIntervalMs(0) == 0, "0 leaves the game alone");
    check(ClampConfiguredIntervalMs(32) == 32, "32 is kept");
    check(ClampConfiguredIntervalMs(33) == 32, "rounds down to a multiple of 4");
    check(ClampConfiguredIntervalMs(1) == 16, "clamps up to 16");
    check(ClampConfiguredIntervalMs(50) == 48, "50 masks to 48 like the engine");
    check(ClampConfiguredIntervalMs(500) == 48, "clamps down to 50, then masks");
    for (uint32_t ms = 1; ms < 1000; ++ms)
    {
        const uint32_t v = ClampConfiguredIntervalMs(ms);
        check(v % 4 == 0 && v >= 16 && v <= 50, "always a 4 ms multiple in range");
    }

    // Divisor: 0 is off, never 0 otherwise.
    check(ClampPingDivisor(0) == 0, "divisor 0 leaves the game alone");
    check(ClampPingDivisor(6) == 6, "divisor 6 kept");
    check(ClampPingDivisor(100) == kMaxPingDivisor, "divisor clamped high");

    // Off: stock result untouched.
    check(ReclampClientSendInterval(50, 48, 0, 0) == 50, "off keeps stock");

    // Stock host on its floor (broadcasts 48, client clamps to 50): use ours.
    // Our client's own LimitLow is 32, so the stock apply keeps the host's 48.
    check(ReclampClientSendInterval(48, 48, 32, 0) == 32, "stock host floor -> our floor");
    check(ReclampClientSendInterval(50, 48, 32, 0) == 32, "stock-clamped 50 -> our floor");
    check(kStockHostFloorWireMs == 48, "stock floor on the wire is 50 & ~3");

    // The engine's jitter floor still wins over ours.
    check(ReclampClientSendInterval(50, 48, 32, 40) == 40, "jitter floor respected");
    check(ReclampClientSendInterval(50, 48, 32, 80) == 50, "never raised above stock");

    // Host value above the stock floor came from ping: keep it.
    check(ReclampClientSendInterval(64, 64, 32, 0) == 64, "ping-derived host value kept");
    check(ReclampClientSendInterval(333, 332, 32, 0) == 333, "slow host kept");

    check(ReclampClientSendInterval(52, 52, 32, 0) == 52, "lowest ping-derived stock value kept");

    // 36..44 can only come from an OpenShim host with a lower LimitLow, derived
    // from its ping: keep whatever the stock apply made of it.
    for (uint32_t host = 36; host <= 44; host += 4)
        check(ReclampClientSendInterval(host, host, 32, 0) == host, "OpenShim host 36..44 kept");
    check(ReclampClientSendInterval(48, 40, 32, 0) == 48, "host 40 kept even if our clamp raised it");

    // Below our floor, or a degenerate broadcast: untouched, never raised.
    check(ReclampClientSendInterval(32, 32, 32, 0) == 32, "OpenShim host at our floor");
    check(ReclampClientSendInterval(32, 16, 32, 0) == 32, "never below the engine's own clamp");
    check(ReclampClientSendInterval(24, 24, 32, 0) == 24, "never raises the stock result");
    check(ReclampClientSendInterval(50, 0, 32, 0) == 50, "zero broadcast kept");

    // Interval default follows the effective MinBandwidth.
    check(DefaultIntervalForBandwidth(32, 48000) == 32, "48000 allows the tuned floor");
    check(DefaultIntervalForBandwidth(32, 320000) == 32, "higher cap allows it");
    check(DefaultIntervalForBandwidth(32, 16000) == 0, "old 16000 keeps stock");
    check(DefaultIntervalForBandwidth(32, 0) == 0, "game's own value keeps stock");

    if (g_failures == 0)
        std::printf("net_send_interval_policy_tests: all passed\n");
    return g_failures == 0 ? 0 : 1;
}
