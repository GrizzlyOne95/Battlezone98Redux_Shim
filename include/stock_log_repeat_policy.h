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
// and opens a new window. Whenever a whole line is written, other lines whose
// window has expired with repeats held back get their summaries written too
// (CollectExpired, at most kMaxSummariesPerCall per call; the rest wait for
// the next line), so a burst that never comes back is still counted. Counts
// are lost in two cases: an entry evicted from the full table, and the last
// count still held when the game exits or crashes.
//
// Only text that starts a line on its thread is limited (ProcessCall): a
// whole line, or a fragment that a bare newline completes (Lua print()). The
// tail of an unfinished line always passes, so a limited copy does not cut a
// line apart unless two threads interleave their pieces of a line.
//
// Nothing here allocates or throws: the logger also runs on crash and assert
// paths, where the heap may be corrupt. Summaries quote at most
// kSummaryTextCap bytes of their line.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace BZROpenShim
{
    namespace StockLogRepeatPolicy
    {
        constexpr uint64_t kWindowMs = 5000;
        constexpr size_t kMaxKeys = 256;
        constexpr size_t kSummaryTextCap = 256;
        constexpr size_t kSummaryLineCap = kSummaryTextCap + 96;
        constexpr size_t kMaxSummariesPerCall = 8;

        struct SummaryLine
        {
            char text[kSummaryLineCap];
        };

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

        // Summary of at most kSummaryTextCap bytes of `line`.
        inline void FormatSummaryLine(SummaryLine& out, const char* line, uint32_t count, uint64_t elapsedMs)
        {
            char quoted[kSummaryTextCap + 1];
            size_t len = std::strlen(line);
            if (len > kSummaryTextCap)
                len = kSummaryTextCap;
            std::memcpy(quoted, line, len);
            quoted[len] = '\0';
            FormatSummary(out.text, sizeof(out.text), quoted, count, elapsedMs);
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
                size_t len = std::strlen(text);
                if (len > kSummaryTextCap)
                    len = kSummaryTextCap;
                std::memcpy(slot->text, text, len);
                slot->text[len] = '\0';
                return d;
            }

            // A held copy that was written after all (a kept fragment whose
            // newline never came) is no longer a dropped repeat.
            void Uncount(const char* text)
            {
                const uint64_t key = HashText(text);
                for (Entry& e : m_entries)
                {
                    if (e.used && e.key == key)
                    {
                        if (e.suppressed > 0)
                            --e.suppressed;
                        return;
                    }
                }
            }

            // Formats up to `max` summary lines for entries whose window has
            // expired with repeats held back, zeroing each count and opening a
            // new window; the rest wait for a later call. Returns the number
            // written to `out`. Call it on the write path; the entry just
            // written was reset by Observe and so is never reported twice.
            size_t CollectExpired(uint64_t nowMs, SummaryLine* out, size_t max)
            {
                size_t n = 0;
                for (Entry& e : m_entries)
                {
                    if (n >= max)
                        break;
                    if (!e.used || e.suppressed == 0 || nowMs - e.windowStartMs < kWindowMs)
                        continue;
                    FormatSummary(out[n].text, sizeof(out[n].text), e.text, e.suppressed, nowMs - e.windowStartMs);
                    ++n;
                    e.suppressed = 0;
                    e.windowStartMs = nowMs;
                }
                return n;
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
                char text[kSummaryTextCap + 1] = {};
            };
            std::array<Entry, kMaxKeys> m_entries = {};
        };

        // Lua print() writes a line as two calls on one thread: the text with
        // no newline, then a bare "\n". A fragment that starts a line is keyed
        // like a whole line. When its copy is held back, it is kept here
        // instead of written; a bare newline next swallows both (the repeat
        // was counted once, at the fragment), and anything else writes the
        // kept fragment first (uncounting it), then goes on as normal. A
        // fragment longer than kMaxDeferredFragment is always written. A kept
        // fragment is lost only if its thread never logs again.
        //
        // Some stock lines have no newline at all ("Unit ... tried to leave
        // the world", #1352); the stock logger timestamps each call, so each
        // call is a whole line. A newline-less call whose text is exactly the
        // text that opened the unfinished line it follows is taken as another
        // copy of that line, not as its tail: it starts a line and is limited,
        // and a kept copy it follows stays counted instead of being written.
        // A different continuation ("Loading " then "abc\n") still passes.
        constexpr size_t kMaxDeferredFragment = 1024;

        struct ThreadLineState
        {
            bool atLineStart = true;
            bool hasPending = false;
            bool hasOpenerKey = false; // the unfinished line's first call is known
            uint64_t openerKey = 0;    // HashText of that first call
            char pending[kMaxDeferredFragment + 1] = {};
        };

        inline bool IsBareNewline(const char* text)
        {
            return text && (std::strcmp(text, "\n") == 0 || std::strcmp(text, "\r\n") == 0);
        }

        // One logger call on one thread. `table` is the shared table seen
        // through the caller's lock:
        //   Decision table.Decide(const char* text, SummaryLine* out, size_t max, size_t& count)
        //     observes `text` and, when the copy is written, collects up to
        //     `max` other lines' expired summaries into `out`;
        //   void table.Uncount(const char* text).
        // `write(text)` calls the stock writer (text may be null).
        template <typename Table, typename Write>
        void ProcessCall(ThreadLineState& st, const char* text, Table& table, Write&& write)
        {
            const bool endsLine = text && text[0] != '\0' && text[std::strlen(text) - 1] == '\n';
            const bool repeatsOpener = text && !endsLine && st.hasOpenerKey && HashText(text) == st.openerKey;
            if (st.hasPending)
            {
                st.hasPending = false;
                if (IsBareNewline(text))
                {
                    st.atLineStart = true;
                    st.hasOpenerKey = false;
                    return;
                }
                if (!repeatsOpener)
                {
                    table.Uncount(st.pending);
                    write(static_cast<const char*>(st.pending));
                    st.atLineStart = false;
                }
            }
            if (!text)
            {
                write(text);
                st.hasOpenerKey = false;
                return;
            }
            const size_t len = std::strlen(text);
            if (len == 0)
            {
                write(text);
                return;
            }
            if ((!st.atLineStart && !repeatsOpener) || (!endsLine && len > kMaxDeferredFragment))
            {
                if (st.atLineStart && !endsLine)
                {
                    st.hasOpenerKey = true;
                    st.openerKey = HashText(text);
                }
                else if (endsLine)
                    st.hasOpenerKey = false;
                write(text);
                st.atLineStart = endsLine;
                return;
            }
            st.hasOpenerKey = !endsLine;
            if (!endsLine)
                st.openerKey = HashText(text);

            SummaryLine summaries[kMaxSummariesPerCall];
            size_t summaryCount = 0;
            const Decision d = table.Decide(text, summaries, kMaxSummariesPerCall, summaryCount);
            if (!d.write)
            {
                if (!endsLine)
                {
                    std::memcpy(st.pending, text, len + 1);
                    st.hasPending = true;
                }
                return;
            }
            for (size_t i = 0; i < summaryCount; ++i)
                write(static_cast<const char*>(summaries[i].text));
            if (d.summary)
            {
                SummaryLine own;
                FormatSummaryLine(own, text, d.count, d.elapsedMs);
                write(static_cast<const char*>(own.text));
            }
            write(text);
            st.atLineStart = endsLine;
        }
    }
}
