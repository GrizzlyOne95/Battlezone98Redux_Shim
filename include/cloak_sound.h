#pragma once

#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>

namespace BZROpenShim
{
    struct CloakSoundOverrides
    {
        std::string onSound;
        std::string offSound;
    };

    namespace CloakSoundDetail
    {
        inline std::string_view TrimAscii(std::string_view s)
        {
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
                s.remove_prefix(1);
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
                s.remove_suffix(1);
            return s;
        }

        inline bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b)
        {
            if (a.size() != b.size())
                return false;
            for (size_t i = 0; i < a.size(); ++i)
            {
                if (std::tolower(static_cast<unsigned char>(a[i])) !=
                    std::tolower(static_cast<unsigned char>(b[i])))
                {
                    return false;
                }
            }
            return true;
        }

        inline std::string CleanOdfStringValue(std::string_view raw)
        {
            // Strip inline // or ; comments outside quotes.
            bool inQuotes = false;
            size_t end = raw.size();
            for (size_t i = 0; i < raw.size(); ++i)
            {
                const char c = raw[i];
                if (c == '"')
                {
                    inQuotes = !inQuotes;
                }
                else if (!inQuotes)
                {
                    if (c == ';')
                    {
                        end = i;
                        break;
                    }
                    if (c == '/' && i + 1 < raw.size() && raw[i + 1] == '/')
                    {
                        end = i;
                        break;
                    }
                }
            }
            std::string_view val = TrimAscii(raw.substr(0, end));
            if (val.size() >= 2 && val.front() == '"' && val.back() == '"')
            {
                val = TrimAscii(val.substr(1, val.size() - 2));
            }
            return std::string(val);
        }
    }

    // Parses TRO 1.3's [CraftClass] cloakOnSound and cloakOffSound ODF keys.
    inline CloakSoundOverrides ParseCloakSoundsFromOdfText(std::string_view text)
    {
        CloakSoundOverrides out;
        bool inCraftClass = false;

        size_t pos = 0;
        while (pos < text.size())
        {
            size_t nl = text.find('\n', pos);
            std::string_view line = (nl == std::string_view::npos)
                ? text.substr(pos)
                : text.substr(pos, nl - pos);
            pos = (nl == std::string_view::npos) ? text.size() : (nl + 1);

            if (!line.empty() && line.back() == '\r')
                line.remove_suffix(1);
            line = CloakSoundDetail::TrimAscii(line);
            if (line.empty() || line.front() == ';' ||
                (line.size() >= 2 && line[0] == '/' && line[1] == '/'))
            {
                continue;
            }

            if (line.front() == '[')
            {
                const size_t close = line.find(']');
                if (close != std::string_view::npos)
                {
                    const std::string_view sec =
                        CloakSoundDetail::TrimAscii(line.substr(1, close - 1));
                    inCraftClass = CloakSoundDetail::EqualsIgnoreCaseAscii(sec, "CraftClass");
                }
                continue;
            }

            if (!inCraftClass)
                continue;

            const size_t eq = line.find('=');
            if (eq == std::string_view::npos)
                continue;

            const std::string_view key = CloakSoundDetail::TrimAscii(line.substr(0, eq));
            const std::string_view rhs = line.substr(eq + 1);
            if (CloakSoundDetail::EqualsIgnoreCaseAscii(key, "cloakOnSound"))
            {
                out.onSound = CloakSoundDetail::CleanOdfStringValue(rhs);
            }
            else if (CloakSoundDetail::EqualsIgnoreCaseAscii(key, "cloakOffSound"))
            {
                out.offSound = CloakSoundDetail::CleanOdfStringValue(rhs);
            }
        }
        return out;
    }

    // Prepares the call-site thunk for Craft::Cloak (isCloakOn=true) or
    // Craft::Decloak (isCloakOn=false) calling PlaySound3D. Returns nullptr
    // (failing closed) if PlaySound3D or the call target cannot be verified.
    void* PrepareCloakSoundHook(uint32_t callAddress, bool isCloakOn);

    // Clears the cached per-ODF cloak sound overrides (e.g. on asset refresh).
    void ClearCloakSoundCache();
}
