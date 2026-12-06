#pragma once
// stock_log_repeat_policy.h
// Pure decision rules for the stock BZLogger.txt repeat limiter
// (src/patches/stock_log_throttle.cpp). No Windows calls, so
// tests/stock_log_repeat_policy_tests.cpp can exercise them directly.
//
// Every stock log line is one synchronous WriteFile on the calling thread.
// A line is keyed by a 64-bit FNV-1a hash of its exact text (the stock
// timestamp is written separately, so it is not part of the key); two
// different lines that collide on 64 bits would share one entry, which is
// accepted. The first occurrence is always written. Identical repeats within
// kWindowMs of the last written copy are counted, not written. The next
// occurrence after the window writes one summary line, then the line itself,
// and opens a new window. Whenever a whole line is written, every other line
// whose window has expired with repeats held back gets its summary written
// too (CollectExpired), so a burst that never comes back is still counted.
// Counts are lost in two cases: an entry evicted from the full table, and the
// last count still held when the game exits or crashes.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace BZROpenShim
{
    namespace StockLogRepeatPolicy
    {
        constexpr uint64_t kWindowMs = 5000;
        constexpr size_t kMaxKeys = 256;

        inline uint64_t HashText(const char* text)
        {
            uint64_t hash = 14695981039346656037ull;
            for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p; ++p)
            {
                hash ^= *p;
                hash *= 1099511628211ull;
            }
            return hash;
        }

        inline bool EndsWithNewline(const char* text)
        {
            const size_t len = std::strlen(text);
            return len > 0 && text[len - 1] == '\n';
        }

        // Only whole lines are limited: text that ends in a newline and was
        // not written, on the same thread, as the tail of an unfinished line.
        // A fragment (a token of a line built from several calls) always
        // passes, so a limited copy does not cut a line apart unless two
        // threads interleave their pieces of a line.
        inline bool IsWholeLine(const char* text, bool atLineStart)
        {
            return atLineStart && EndsWithNewline(text);
        }

        struct Decision
        {
            bool write = true;      // write the line itself
            bool summary = false;   // write the repeat summary first
            uint32_t count = 0;     // repeats held back (when summary)
            uint64_t elapsedMs = 0; // span they were held over (when summary)
        };

        // "<line> x<N> in the last <S>s (OpenShim rate-limits repeats)\n",
        // with the line's own trailing CR/LF dropped. A line too long for
        // `out` is cut so the suffix always fits. Returns the length written.
        inline size_t FormatSummary(char* out, size_t cap, const char* line, uint32_t count, uint64_t elapsedMs)
        {
            if (!out || cap == 0)
                return 0;
            char suffix[96];
            const int suffixLen = std::snprintf(suffix, sizeof(suffix), " x%u in the last %llus (OpenShim rate-limits repeats)\n",
                                                count, static_cast<unsigned long long>(elapsedMs / 1000));
            if (suffixLen <= 0 || static_cast<size_t>(suffixLen) >= cap)
            {
                out[0] = '\0';
                return 0;
            }
            size_t lineLen = std::strlen(line);
            while (lineLen > 0 && (line[lineLen - 1] == '\n' || line[lineLen - 1] == '\r'))
                --lineLen;
            const size_t room = cap - 1 - static_cast<size_t>(suffixLen);
            if (lineLen > room)
                lineLen = room;
            std::memcpy(out, line, lineLen);
            std::memcpy(out + lineLen, suffix, static_cast<size_t>(suffixLen) + 1);
            return lineLen + static_cast<size_t>(suffixLen);
        }

        inline std::string FormatSummaryString(const char* line, uint32_t count, uint64_t elapsedMs)
        {
            std::vector<char> buffer(std::strlen(line) + 128);
            const size_t n = FormatSummary(buffer.data(), buffer.size(), line, count, elapsedMs);
            return std::string(buffer.data(), n);
        }

        class RepeatTable
        {
        public:
            // `text` is the line; its key is HashText(text).
            Decision Observe(const char* text, uint64_t nowMs)
            {
                const uint64_t key = HashText(text);
                Decision d;
                Entry* free = nullptr;
                Entry* oldest = nullptr;
                for (Entry& e : m_entries)
                {
                    if (!e.used)
                    {
                        if (!free)
                            free = &e;
                        continue;
                    }
                    if (e.key == key)
                    {
                        e.lastSeenMs = nowMs;
                        if (nowMs - e.windowStartMs < kWindowMs)
                        {
                            ++e.suppressed;
                            d.write = false;
                            return d;
                        }
                        if (e.suppressed > 0)
                        {
                            d.summary = true;
                            d.count = e.suppressed;
                            d.elapsedMs = nowMs - e.windowStartMs;
                        }
                        e.windowStartMs = nowMs;
                        e.suppressed = 0;
                        return d;
                    }
                    if (!oldest || e.lastSeenMs < oldest->lastSeenMs)
                        oldest = &e;
                }
                // New key: take a free slot, else evict the least recently
                // seen line (its held-back count is dropped).
                Entry* slot = free ? free : oldest;
                slot->used = true;
                slot->key = key;
                slot->windowStartMs = nowMs;
                slot->lastSeenMs = nowMs;
                slot->suppressed = 0;
                slot->text = text;
                return d;
            }

            // Appends one summary line for every entry whose window has
            // expired with repeats held back, then zeroes its count and opens
            // a new window. Call it on the write path; the entry just written
            // was reset by Observe and so is never reported twice.
            void CollectExpired(uint64_t nowMs, std::vector<std::string>& out)
            {
                for (Entry& e : m_entries)
                {
                    if (!e.used || e.suppressed == 0 || nowMs - e.windowStartMs < kWindowMs)
                        continue;
                    out.push_back(FormatSummaryString(e.text.c_str(), e.suppressed, nowMs - e.windowStartMs));
                    e.suppressed = 0;
                    e.windowStartMs = nowMs;
                }
            }

            size_t Size() const
            {
                size_t n = 0;
                for (const Entry& e : m_entries)
                    n += e.used ? 1 : 0;
                return n;
            }

        private:
            struct Entry
            {
                uint64_t key = 0;
                uint64_t windowStartMs = 0;
                uint64_t lastSeenMs = 0;
                uint32_t suppressed = 0;
                bool used = false;
                std::string text;
            };
            std::array<Entry, kMaxKeys> m_entries = {};
        };
    }
}
