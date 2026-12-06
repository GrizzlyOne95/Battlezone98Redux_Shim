#include "log_rate_limit.h"

#include <cstdio>

int main()
{
    int failures = 0;
    auto check = [&](bool ok, const char* text) {
        if (!ok)
        {
            std::fprintf(stderr, "FAIL: %s\n", text);
            ++failures;
        }
    };

    BZROpenShim::LogRateLimit limit;
    unsigned dropped = 99;
    check(limit.Allow(1000, 500, dropped) && dropped == 0, "first call logs with nothing dropped");
    check(!limit.Allow(1100, 500, dropped), "inside the interval is dropped");
    check(!limit.Allow(1400, 500, dropped), "still inside the interval");
    check(limit.Allow(1500, 500, dropped) && dropped == 2, "after the interval it logs and reports 2 dropped");
    check(limit.Allow(3000, 500, dropped) && dropped == 0, "a quiet gap reports 0 dropped");
    BZROpenShim::LogRateLimit atZero;
    check(atZero.Allow(0, 500, dropped), "a clock starting at 0 still logs the first call");
    return failures ? 1 : 0;
}
