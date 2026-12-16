#pragma once
// Blank numeric ODF values fall back to the caller's default.
// See src/patches/odf_blank_number.cpp.

namespace BZROpenShim
{
    namespace OdfBlankNumber
    {
        // True when the engine's sscanf would store a number from `text`:
        // optional whitespace and sign, then a digit (or ".digit" for floats).
        // Only decides whether to log; the default is written either way.
        inline bool HasNumber(const char* text, bool allowFraction)
        {
            if (!text)
                return false;
            while (*text == ' ' || (*text >= '\t' && *text <= '\r'))
                ++text;
            if (*text == '+' || *text == '-')
                ++text;
            if (allowFraction && *text == '.')
                ++text;
            return *text >= '0' && *text <= '9';
        }

        // Safe to call repeatedly. Each reader is byte-guarded on its own and
        // stays stock when its guard does not match.
        void InstallOdfBlankNumberDefaults();
    }
}
