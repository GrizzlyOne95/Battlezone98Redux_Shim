// log_rate_limit.h -- keep the first line of a repetitive log event, drop the
// rest of a burst, and report how many were dropped on the next line that does
// get through, so the log still says the event kept happening.
#pragma once

#include <atomic>
#include <cstdint>

namespace BZROpenShim
{
    class LogRateLimit
    {
    public:
        // True when the caller should log now. suppressedBefore receives the
        // number of calls dropped since the previous logged one.
        // nowMs: any monotonic millisecond clock. intervalMs: minimum gap
        // between logged lines.
        bool Allow(uint64_t nowMs, uint64_t intervalMs, unsigned& suppressedBefore)
        {
            const uint64_t last = m_last.load(std::memory_order_relaxed);
            if (m_everLogged.load(std::memory_order_relaxed) && nowMs - last < intervalMs)
            {
                m_suppressed.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            m_everLogged.store(true, std::memory_order_relaxed);
            m_last.store(nowMs, std::memory_order_relaxed);
            suppressedBefore = m_suppressed.exchange(0, std::memory_order_relaxed);
            return true;
        }

    private:
        std::atomic<uint64_t> m_last{ 0 };
        std::atomic<unsigned> m_suppressed{ 0 };
        std::atomic<bool> m_everLogged{ false };
    };
}
