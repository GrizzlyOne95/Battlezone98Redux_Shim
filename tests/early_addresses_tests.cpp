// early_addresses_tests.cpp
// Host-side checks for the pure half of early_addresses.h (value parsing and
// guard matching) and for the shipped scripts/early_addresses.ini, which must
// carry every "early" row of patches.json for the reference build.
#include "early_addresses.h"

#include <cstring>
#include <fstream>
#include <iterator>
#include <set>
#include <string>

#include <nlohmann/json.hpp>

#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::EarlyAddresses;

namespace
{
    void ParsesDataValue()
    {
        Entry e;
        Check(ParseValue("0x008F068C", e), "a data value parses");
        Check(e.address == 0x008F068Cu && e.pattern.empty(), "data value has the address and no guard");
        Check(ParseValue("  0x8f068c  ", e) && e.address == 0x8F068Cu, "padding and lowercase are accepted");
    }

    void ParsesCodeValue()
    {
        Entry e;
        Check(ParseValue("0x007D5FD1 68 8C ?? 8F ? 6a 00", e), "a code value parses");
        Check(e.address == 0x007D5FD1u, "code value address");
        Check(e.pattern.size() == 7, "code value guard length");
        Check(e.pattern[0] == 0x68 && e.pattern[2] == kWildcard && e.pattern[4] == kWildcard &&
                  e.pattern[5] == 0x6A,
              "code value guard bytes and wildcards");
    }

    void RejectsMalformedValues()
    {
        Entry e;
        e.address = 0x1234;
        Check(!ParseValue(nullptr, e), "null is rejected");
        Check(!ParseValue("", e), "empty is rejected");
        Check(!ParseValue("008F068C", e), "missing 0x is rejected");
        Check(!ParseValue("0x", e), "no digits is rejected");
        Check(!ParseValue("0x0", e), "zero address is rejected");
        Check(!ParseValue("0x123456789", e), "nine digits are rejected");
        Check(!ParseValue("0x00401000 55 ZZ", e), "a bad byte token fails the whole value");
        Check(!ParseValue("0x00401000 555", e), "a three-digit token is rejected");
        Check(!ParseValue("0x00401000 5", e), "a one-digit token is rejected");
        Check(!ParseValue("0x00401000 ???", e), "a three-char wildcard is rejected");
        Check(!ParseValue("0x00401000zz", e), "trailing junk on the address is rejected");
        Check(e.address == 0x1234, "a rejected value leaves the output untouched");
    }

    void MatchesWithWildcards()
    {
        Entry e;
        Check(ParseValue("0x00401000 68 ?? 6A", e), "guard parses");
        const uint8_t same[] = { 0x68, 0x11, 0x6A, 0xFF };
        const uint8_t differs[] = { 0x68, 0x11, 0x6B, 0xFF };
        Check(PatternMatches(e.pattern, same), "literal bytes match, wildcard ignored");
        Check(!PatternMatches(e.pattern, differs), "one differing byte fails the guard");
        Check(!PatternMatches({}, same), "an empty guard never matches");
    }

    // Reads the shipped ini and patches.json: every "early" row must appear in
    // the reference-build section with the same address (and guard, for code).
    void ShippedIniCarriesEveryEarlyRow()
    {
#if defined(BZR_PATCHES_JSON) && defined(BZR_EARLY_INI)
        std::ifstream json(BZR_PATCHES_JSON, std::ios::binary);
        Check(json.is_open(), "scripts/patches.json must be readable");
        std::ifstream ini(BZR_EARLY_INI, std::ios::binary);
        Check(ini.is_open(), "scripts/early_addresses.ini must be readable");
        if (!json.is_open() || !ini.is_open()) return;

        const auto doc = nlohmann::json::parse(json);
        // Collect "[0x58D9D6CC]" section lines of the base build.
        const std::string stamp = doc["build"]["time_date_stamps"][0].get<std::string>();
        std::set<std::string> section;
        std::string line;
        bool inSection = false;
        while (std::getline(ini, line))
        {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty() && line[0] == '[')
                inSection = (line == "[" + stamp + "]");
            else if (inSection && !line.empty())
                section.insert(line);
        }

        size_t early = 0;
        for (const auto& row : doc["engine_addresses"])
        {
            if (!row.value("early", false)) continue;
            ++early;
            const std::string name = row["name"].get<std::string>();
            Check(name.rfind("Early", 0) == 0, "early rows are named Early*: " + name);
            const std::string prefix = name + "=";
            std::string found;
            for (const auto& s : section)
                if (s.rfind(prefix, 0) == 0) found = s.substr(prefix.size());
            Entry e;
            Check(!found.empty() && ParseValue(found.c_str(), e), "ini carries a parseable row: " + name);
            Check(e.address == std::stoul(row["address"].get<std::string>(), nullptr, 16),
                  "ini address matches patches.json: " + name);
            const bool isData = row.value("kind", std::string("code")) == "data";
            Check(isData == e.pattern.empty(), "guard presence matches the row kind: " + name);
        }
        Check(early >= 15, "patches.json carries the early rows");
#endif
    }
}

int main()
{
    ParsesDataValue();
    ParsesCodeValue();
    RejectsMalformedValues();
    MatchesWithWildcards();
    ShippedIniCarriesEveryEarlyRow();
    return OpenShimTest::ExitCode();
}
