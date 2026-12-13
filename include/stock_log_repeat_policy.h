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
// Only text that starts a line or arrives at the BZLogger.txt write sink is
// limited: StreamLineLimiter assembles raw WriteFile chunks into timestamped
// records (splitting on '\n' and on incoming stock timestamps), strips the
// leading timestamp before keying, and handles multi-<< ostream chains (e.g.
// Ogre exception catch blocks), Lua print() pairs (text + bare "\n"),
// back-to-back newline-less lines (#1352), and two-part prefix+tail lines.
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

        constexpr size_t kMaxBufferedLine = 4096;
        constexpr size_t kMaxPendingRecord = 1024;

        inline bool IsAsciiDigit(char ch)
        {
            return ch >= '0' && ch <= '9';
        }

        // Matches stock BZLogger timestamp prefixes written by FUN_0081e660:
        //   "YYYY-MM-DD HH:MM:SS.ffffff " (27 bytes, BZLogger.txt default)
        //   "YYYY-MM-DD HH:MM:SS "        (20 bytes)
        // Returns the matched byte length (27 or 20), or 0 if not a match.
        inline size_t MatchTimestampPrefix(const char* p, size_t len)
        {
            if (!p || len < 20)
                return 0;
            if (!IsAsciiDigit(p[0]) || !IsAsciiDigit(p[1]) || !IsAsciiDigit(p[2]) || !IsAsciiDigit(p[3]) ||
                p[4] != '-' ||
                !IsAsciiDigit(p[5]) || !IsAsciiDigit(p[6]) ||
                p[7] != '-' ||
                !IsAsciiDigit(p[8]) || !IsAsciiDigit(p[9]) ||
                p[10] != ' ' ||
                !IsAsciiDigit(p[11]) || !IsAsciiDigit(p[12]) ||
                p[13] != ':' ||
                !IsAsciiDigit(p[14]) || !IsAsciiDigit(p[15]) ||
                p[16] != ':' ||
                !IsAsciiDigit(p[17]) || !IsAsciiDigit(p[18]))
                return 0;
            if (p[19] == ' ')
                return 20;
            if (len >= 27 && p[19] == '.' &&
                IsAsciiDigit(p[20]) && IsAsciiDigit(p[21]) && IsAsciiDigit(p[22]) &&
                IsAsciiDigit(p[23]) && IsAsciiDigit(p[24]) && IsAsciiDigit(p[25]) &&
                p[26] == ' ')
                return 27;
            return 0;
        }

        // Sink-level byte-stream repeat limiter for BZLogger.txt.
        //
        // Every stock BZLogger writer (StockLogWriteLine and all direct
        // FUN_0081e660 ostream callers, including Ogre exception catch blocks)
        // writes into one unbuffered std::fstream -> msvcr120!WriteFile.
        // Feed() splits the raw byte stream into records on '\n' and on new
        // stock timestamps, strips the leading timestamp before keying, and
        // delegates to `table`:
        //   Decision table.Decide(const char* key, SummaryLine* out, size_t max, size_t& count)
        //   void     table.Uncount(const char* key)
        // `writeBytes(const char* data, size_t len)` writes raw bytes to the
        // underlying file handle. Nothing here allocates or throws.
        class StreamLineLimiter
        {
        public:
            template <typename Table, typename WriteBytes>
            void Feed(const char* data, size_t len, Table& table, WriteBytes&& writeBytes)
            {
                if (!data || len == 0)
                    return;
                size_t i = 0;
                while (i < len)
                {
                    if (m_passthrough)
                    {
                        const size_t start = i;
                        while (i < len && data[i] != '\n')
                            ++i;
                        if (i < len)
                        {
                            ++i;
                            m_passthrough = false;
                        }
                        writeBytes(data + start, i - start);
                        continue;
                    }

                    const char ch = data[i++];
                    if (m_len == kMaxBufferedLine)
                    {
                        FlushPendingToOutput(table, writeBytes);
                        m_hasOpenPrefix = false;
                        writeBytes(m_buf, m_len);
                        m_len = 0;
                        m_passthrough = (ch != '\n');
                        writeBytes(&ch, 1);
                        continue;
                    }

                    m_buf[m_len++] = ch;
                    if (ch == '\n')
                    {
                        ProcessRecord(m_buf, m_len, true, table, writeBytes);
                        m_len = 0;
                    }
                    else if (ch == ' ')
                    {
                        if (m_len > 27 && MatchTimestampPrefix(m_buf + m_len - 27, 27) == 27)
                        {
                            const size_t split = m_len - 27;
                            ProcessRecord(m_buf, split, false, table, writeBytes);
                            std::memmove(m_buf, m_buf + split, 27);
                            m_len = 27;
                        }
                        else if (m_len > 20 && MatchTimestampPrefix(m_buf + m_len - 20, 20) == 20)
                        {
                            const size_t split = m_len - 20;
                            ProcessRecord(m_buf, split, false, table, writeBytes);
                            std::memmove(m_buf, m_buf + split, 20);
                            m_len = 20;
                        }
                    }
                }
            }

            // Flushes any buffered bytes (for example when BZLogger.txt is
            // being closed on exit). A held suppressed repeat stays dropped.
            template <typename Table, typename WriteBytes>
            void Flush(Table& table, WriteBytes&& writeBytes)
            {
                if (m_len > 0)
                {
                    ProcessRecord(m_buf, m_len, false, table, writeBytes);
                    m_len = 0;
                }
                m_passthrough = false;
            }

        private:
            template <typename WriteBytes>
            static void EmitSummaryLine(const char* tsPrefix, size_t tsLen, const char* summaryText,
                                        WriteBytes&& writeBytes)
            {
                size_t len = std::strlen(summaryText);
                if (len == 0)
                    return;
                char out[kSummaryLineCap + 32];
                size_t pos = 0;
                if (tsPrefix && tsLen > 0 && tsLen <= 27)
                {
                    std::memcpy(out, tsPrefix, tsLen);
                    pos = tsLen;
                }
                // Write CRLF on Windows text logs to match stock BZLogger.txt.
                const bool endsLf = summaryText[len - 1] == '\n';
                const bool endsCrlf = len >= 2 && summaryText[len - 2] == '\r' && endsLf;
                const size_t copyLen = (endsLf && !endsCrlf) ? (len - 1) : len;
                if (pos + copyLen + 2 <= sizeof(out))
                {
                    std::memcpy(out + pos, summaryText, copyLen);
                    pos += copyLen;
                    if (endsLf && !endsCrlf)
                    {
                        out[pos++] = '\r';
                        out[pos++] = '\n';
                    }
                    writeBytes(out, pos);
                }
            }

            template <typename WriteBytes>
            static void EmitSummaries(const char* tsPrefix, size_t tsLen, const SummaryLine* summaries,
                                      size_t summaryCount, const Decision& d, const char* ownKey,
                                      WriteBytes&& writeBytes)
            {
                for (size_t i = 0; i < summaryCount; ++i)
                    EmitSummaryLine(tsPrefix, tsLen, summaries[i].text, writeBytes);
                if (d.summary)
                {
                    SummaryLine own;
                    FormatSummaryLine(own, ownKey, d.count, d.elapsedMs);
                    EmitSummaryLine(tsPrefix, tsLen, own.text, writeBytes);
                }
            }

            static size_t ExtractKey(const char* rec, size_t recLen, size_t tsLen, char* out, size_t cap)
            {
                const char* body = rec + tsLen;
                size_t keyLen = recLen - tsLen;
                while (keyLen > 0 && (body[keyLen - 1] == '\n' || body[keyLen - 1] == '\r'))
                    --keyLen;
                if (keyLen >= cap)
                    keyLen = cap - 1;
                std::memcpy(out, body, keyLen);
                out[keyLen] = '\0';
                return keyLen;
            }

            static size_t JoinKeys(const char* a, size_t aLen, const char* b, size_t bLen, char* out, size_t cap)
            {
                if (cap == 0)
                    return 0;
                const size_t n1 = (aLen < cap - 1) ? aLen : (cap - 1);
                std::memcpy(out, a, n1);
                const size_t rem = cap - 1 - n1;
                const size_t n2 = (bLen < rem) ? bLen : rem;
                std::memcpy(out + n1, b, n2);
                out[n1 + n2] = '\0';
                return n1 + n2;
            }

            template <typename Table, typename WriteBytes>
            void FlushPendingToOutput(Table& table, WriteBytes&& writeBytes)
            {
                if (!m_hasPending)
                    return;
                m_hasPending = false;
                char pendingKey[kMaxPendingRecord + 1];
                ExtractKey(m_pending, m_pendingLen, m_pendingTsLen, pendingKey, sizeof(pendingKey));
                table.Uncount(pendingKey);
                writeBytes(m_pending, m_pendingLen);
            }

            template <typename Table, typename WriteBytes>
            void ProcessRecord(const char* rec, size_t recLen, bool endsLine, Table& table, WriteBytes&& writeBytes)
            {
                const size_t tsLen = MatchTimestampPrefix(rec, recLen);
                char key[kMaxBufferedLine + 1];
                const size_t keyLen = ExtractKey(rec, recLen, tsLen, key, sizeof(key));

                // Bare newline (e.g. second call of Lua print(): "<ts> \r\n").
                if (endsLine && keyLen == 0)
                {
                    m_hasOpenPrefix = false;
                    if (m_hasPending)
                    {
                        m_hasPending = false;
                        return;
                    }
                    writeBytes(rec, recLen);
                    return;
                }

                // A previous non-newline record was held back.
                if (m_hasPending)
                {
                    char pendingKey[kMaxPendingRecord + 1];
                    const size_t pendingKeyLen =
                        ExtractKey(m_pending, m_pendingLen, m_pendingTsLen, pendingKey, sizeof(pendingKey));

                    // Back-to-back identical newline-less line (#1352): keep
                    // the held copy counted and evaluate this new copy.
                    if (!endsLine && keyLen == pendingKeyLen && std::memcmp(key, pendingKey, keyLen) == 0)
                    {
                        m_hasPending = false;
                    }
                    else if (endsLine && keyLen > 0)
                    {
                        // Held prefix + line-ending tail: key by prefix+tail.
                        m_hasPending = false;
                        m_hasOpenPrefix = false;
                        table.Uncount(pendingKey);

                        char combined[kMaxBufferedLine + 1];
                        JoinKeys(pendingKey, pendingKeyLen, key, keyLen, combined, sizeof(combined));
                        SummaryLine summaries[kMaxSummariesPerCall];
                        size_t summaryCount = 0;
                        const Decision d = table.Decide(combined, summaries, kMaxSummariesPerCall, summaryCount);
                        if (!d.write)
                            return;
                        EmitSummaries(rec, tsLen, summaries, summaryCount, d, combined, writeBytes);
                        writeBytes(m_pending, m_pendingLen);
                        writeBytes(rec, recLen);
                        return;
                    }
                    else
                    {
                        // Held fragment followed by a different non-newline fragment:
                        // write the held fragment first (uncounting it).
                        FlushPendingToOutput(table, writeBytes);
                    }
                }

                // A previous non-newline record was written; if this record
                // ends the line with a non-empty tail, register prefix+tail
                // and always write the tail to complete the open line.
                if (m_hasOpenPrefix)
                {
                    m_hasOpenPrefix = false;
                    if (endsLine && keyLen > 0)
                    {
                        char combined[kMaxBufferedLine + 1];
                        JoinKeys(m_openPrefix, m_openPrefixLen, key, keyLen, combined, sizeof(combined));
                        SummaryLine summaries[kMaxSummariesPerCall];
                        size_t summaryCount = 0;
                        const Decision d = table.Decide(combined, summaries, kMaxSummariesPerCall, summaryCount);
                        writeBytes(rec, recLen);
                        if (!d.write)
                            table.Uncount(combined);
                        else
                            EmitSummaries(rec, tsLen, summaries, summaryCount, d, combined, writeBytes);
                        return;
                    }
                }

                if (keyLen == 0)
                {
                    writeBytes(rec, recLen);
                    return;
                }

                if (!endsLine && recLen > kMaxPendingRecord)
                {
                    writeBytes(rec, recLen);
                    return;
                }

                SummaryLine summaries[kMaxSummariesPerCall];
                size_t summaryCount = 0;
                const Decision d = table.Decide(key, summaries, kMaxSummariesPerCall, summaryCount);
                if (!d.write)
                {
                    if (!endsLine)
                    {
                        std::memcpy(m_pending, rec, recLen);
                        m_pendingLen = recLen;
                        m_pendingTsLen = tsLen;
                        m_hasPending = true;
                    }
                    return;
                }

                EmitSummaries(rec, tsLen, summaries, summaryCount, d, key, writeBytes);
                writeBytes(rec, recLen);
                if (!endsLine && keyLen <= kMaxPendingRecord)
                {
                    std::memcpy(m_openPrefix, key, keyLen + 1);
                    m_openPrefixLen = keyLen;
                    m_hasOpenPrefix = true;
                }
            }

            char m_buf[kMaxBufferedLine] = {};
            size_t m_len = 0;
            bool m_passthrough = false;

            bool m_hasPending = false;
            char m_pending[kMaxPendingRecord] = {};
            size_t m_pendingLen = 0;
            size_t m_pendingTsLen = 0;

            bool m_hasOpenPrefix = false;
            char m_openPrefix[kMaxPendingRecord + 1] = {};
            size_t m_openPrefixLen = 0;
        };
    }
}
