// bzn_numeric_compat.cpp

#include "bzn_numeric_compat.h"

#include <array>
#include <charconv>
#include <cstddef>
#include <system_error>

namespace BZROpenShim
{
    namespace
    {
        bool IsDigit(char c) { return c >= '0' && c <= '9'; }
        bool IsBlank(char c) { return c == ' ' || c == '\t'; }
    }

    bool TryParseCommaDecimalLine(const char* line, double& value)
    {
        if (!line)
            return false;

        // Longest %g output is about 14 characters, and Redux's line buffer
        // has no length limit. 64 bytes is plenty; longer lines go to stock.
        std::array<char, 64> normalized {};
        size_t out = 0;
        const char* p = line;

        while (IsBlank(*p))
            ++p;

        if (*p == '+')
            ++p;
        else if (*p == '-')
            normalized[out++] = *p++;

        if (!IsDigit(*p))
            return false;
        while (IsDigit(*p))
        {
            if (out + 1 >= normalized.size())
                return false;
            normalized[out++] = *p++;
        }

        if (*p != ',')
            return false;
        ++p;
        normalized[out++] = '.';

        while (IsDigit(*p))
        {
            if (out + 1 >= normalized.size())
                return false;
            normalized[out++] = *p++;
        }

        if (*p == 'e' || *p == 'E')
        {
            if (out + 1 >= normalized.size())
                return false;
            normalized[out++] = *p++;
            if (*p == '+' || *p == '-')
            {
                if (out + 1 >= normalized.size())
                    return false;
                normalized[out++] = *p++;
            }
            if (!IsDigit(*p))
                return false;
            while (IsDigit(*p))
            {
                if (out + 1 >= normalized.size())
                    return false;
                normalized[out++] = *p++;
            }
        }

        while (IsBlank(*p))
            ++p;
        if (*p != '\0')
            return false;

        double parsed = 0.0;
        const char* begin = normalized.data();
        const char* end = begin + out;
        const auto result = std::from_chars(begin, end, parsed, std::chars_format::general);
        // out_of_range: "1,0e999" is not something %g writes. Leave it to stock.
        if (result.ec != std::errc() || result.ptr != end)
            return false;

        value = parsed;
        return true;
    }
}
