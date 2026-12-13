#pragma once

// Pure rule for recognising a co-op map from its INI: the `customtags`
// value names "coop" or "co-op", the tag CR's co-op ports and other
// co-op missions carry (Skirmish uses the same rule). The engine-side
// read of the queued map's INI lives in src/patches/coop_map.cpp.

#include <cstddef>
#include <string>
#include <string_view>

namespace BZROpenShim
{
    namespace CoopMapPolicy
    {
        inline bool IsCoopMapIni(std::string_view ini)
        {
            const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
            const auto trim = [](std::string_view s) {
                while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
                    s.remove_prefix(1);
                while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
                    s.remove_suffix(1);
                return s;
            };
            while (!ini.empty())
            {
                const size_t end = ini.find('\n');
                std::string_view line = ini.substr(0, end);
                ini = end == std::string_view::npos ? std::string_view{} : ini.substr(end + 1);
                const size_t eq = line.find('=');
                if (eq == std::string_view::npos)
                    continue;
                const std::string_view key = trim(line.substr(0, eq));
                constexpr std::string_view kKey = "customtags";
                if (key.size() != kKey.size())
                    continue;
                bool same = true;
                for (size_t i = 0; i < key.size() && same; ++i)
                    same = lower(key[i]) == kKey[i];
                if (!same)
                    continue;
                std::string value(trim(line.substr(eq + 1)));
                for (char& c : value)
                    c = lower(c);
                if (value.find("coop") != std::string::npos || value.find("co-op") != std::string::npos)
                    return true;
            }
            return false;
        }
    }
}
