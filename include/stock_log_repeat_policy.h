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
//
// Only text that starts a line on its thread is limited (ProcessCall): a
// whole line, or a fragment that a bare newline completes (Lua print()). The
// tail of an unfinished line always passes, so a limited copy does not cut a
// line apart unless two threads interleave their pieces of a line.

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

        // Lua print() writes a line as two calls on one thread: the text with
        // no newline, then a bare "\n". A fragment that starts a line is keyed
        // like a whole line. When its copy is held back, it is kept here
        // instead of written; a bare newline next swallows both (the repeat
        // was counted once, at the fragment), and anything else writes the
        // kept fragment first, then goes on as normal. A fragment longer than
        // kMaxDeferredFragment is always written. A kept fragment is lost only
        // if its thread never logs again. One kept copy that is later written
        // (no newline followed) still counts in the next summary.
        constexpr size_t kMaxDeferredFragment = 1024;

        struct ThreadLineState
        {
            bool atLineStart = true;
            bool hasPending = false;
            char pending[kMaxDeferredFragment + 1] = {};
        };

        inline bool IsBareNewline(const char* text)
        {
            return text && (std::strcmp(text, "\n") == 0 || std::strcmp(text, "\r\n") == 0);
        }

        // One logger call on one thread. `decide(text, summaries)` observes
        // the text in the shared table (under the caller's lock) and, when the
        // copy is written, collects other lines' expired summaries into
        // `summaries`; it returns the Decision. `write(text)` calls the stock
        // writer (text may be null).
        template <typename Decide, typename Write>
        void ProcessCall(ThreadLineState& st, const char* text, Decide&& decide, Write&& write)
        {
            if (st.hasPending)
            {
                st.hasPending = false;
                if (IsBareNewline(text))
                {
                    st.atLineStart = true;
                    return;
                }
                write(static_cast<const char*>(st.pending));
                st.atLineStart = false;
            }
            if (!text)
            {
                write(text);
                return;
            }
            const size_t len = std::strlen(text);
            if (len == 0)
            {
                write(text);
                return;
            }
            const bool endsLine = text[len - 1] == '\n';
            if (!st.atLineStart || (!endsLine && len > kMaxDeferredFragment))
            {
                write(text);
                st.atLineStart = endsLine;
                return;
            }

            std::vector<std::string> summaries;
            const Decision d = decide(text, summaries);
            if (!d.write)
            {
                if (!endsLine)
                {
                    std::memcpy(st.pending, text, len + 1);
                    st.hasPending = true;
                }
                return;
            }
            for (const std::string& summary : summaries)
                write(summary.c_str());
            if (d.summary)
            {
                const std::string own = FormatSummaryString(text, d.count, d.elapsedMs);
                write(own.c_str());
            }
            write(text);
            st.atLineStart = endsLine;
        }
    }
}
