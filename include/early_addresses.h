#pragma once
// early_addresses.h
// BZR Open Shim - engine addresses for code that runs before patches.json loads.
//
// Four subsystems act from DllMain, under the loader lock, long before
// patches.json is read: the CLI delimiter fix, the log-path push rewrite, the
// editor view-order fix and the startup backend seam. Their addresses are
// patches.json engine_addresses rows flagged "early": true, and
// scripts/gen_early_addresses.py writes them to a small per-build INI that
// ships beside patches.json as openshim\early_addresses.ini:
//
//   [0x58D9D6CC]                      one section per exe link stamp
//   label=2.2.301
//   EarlyCliDelimiter=0x008F068C                       data row
//   EarlyCliNextTokenSite=0x007D5FD1 68 8C 06 8F 00 ... code row + guard bytes
//
// Lookup() reads the section named for the running exe's link stamp. A missing
// file, section or key, or a malformed value, returns false and the caller
// stands down (fail closed). Each subsystem asks for all of its rows first and
// stands down when any is missing.
//
// The parsing and matching below are pure and host-tested
// (tests/early_addresses_tests.cpp); Lookup and MatchesAt are the Windows part
// (src/engine/early_addresses.cpp), which avoids anything that creates folders
// or logs, so it is safe under the loader lock.
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace BZROpenShim::EarlyAddresses
{
    inline constexpr uint16_t kWildcard = 0x100;

    struct Entry
    {
        uint32_t address = 0;
        // Guard bytes of a code row (kWildcard = any byte); empty for a data row.
        std::vector<uint16_t> pattern;
    };

    namespace detail
    {
        inline int HexDigit(char c)
        {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        }
        inline bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
    }

    // Parses "0xADDRESS" or "0xADDRESS <hex byte | ? | ??> ...". The address is
    // 1-8 hex digits and non-zero. Any other token fails the whole value.
    inline bool ParseValue(const char* text, Entry& out)
    {
        if (!text) return false;
        const char* p = text;
        while (detail::IsSpace(*p)) ++p;
        if (p[0] != '0' || (p[1] != 'x' && p[1] != 'X')) return false;
        p += 2;
        uint32_t address = 0;
        int digits = 0;
        while (detail::HexDigit(*p) >= 0)
        {
            if (++digits > 8) return false;
            address = (address << 4) | static_cast<uint32_t>(detail::HexDigit(*p));
            ++p;
        }
        if (digits == 0 || address == 0) return false;
        if (*p != '\0' && !detail::IsSpace(*p)) return false;

        std::vector<uint16_t> pattern;
        for (;;)
        {
            while (detail::IsSpace(*p)) ++p;
            if (*p == '\0') break;
            if (*p == '?')
            {
                ++p;
                if (*p == '?') ++p;
                pattern.push_back(kWildcard);
            }
            else
            {
                const int hi = detail::HexDigit(p[0]);
                const int lo = hi < 0 ? -1 : detail::HexDigit(p[1]);
                if (lo < 0) return false;
                pattern.push_back(static_cast<uint16_t>(hi * 16 + lo));
                p += 2;
            }
            if (*p != '\0' && !detail::IsSpace(*p)) return false;
        }
        out.address = address;
        out.pattern = std::move(pattern);
        return true;
    }

    // True when `actual` holds the pattern: every literal byte equal, wildcards
    // ignored. An empty pattern never matches.
    inline bool PatternMatches(const std::vector<uint16_t>& pattern, const uint8_t* actual)
    {
        if (pattern.empty() || !actual) return false;
        for (size_t i = 0; i < pattern.size(); ++i)
            if (pattern[i] != kWildcard && pattern[i] != actual[i])
                return false;
        return true;
    }

    // Windows part. Lookup() reads openshim\early_addresses.ini beside the exe.
    bool Lookup(const char* name, Entry& out);

    // Compares the code row's guard bytes against live memory at entry.address
    // (SEH-guarded: unreadable memory is a mismatch).
    bool MatchesAt(const Entry& entry);
}
