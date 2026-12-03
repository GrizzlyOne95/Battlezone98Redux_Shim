// Host tests for include/ascii_save_precision.h ([Fixes] AsciiSavePrecision).
//
// The patched writers print with these formats and the stock readers parse
// with sscanf "%g" (float) and "%lg" (double). Every value must come back
// bit-identical; stock "%g" must not (that is the defect being fixed).

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "ascii_save_precision.h"

#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace
{
    int g_failures = 0;
    int g_checks = 0;

    void Check(bool ok, const std::string& what)
    {
        ++g_checks;
        if (!ok)
        {
            ++g_failures;
            std::printf("FAIL: %s\n", what.c_str());
        }
    }

    uint32_t Bits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
    uint64_t Bits(double d) { uint64_t u; std::memcpy(&u, &d, 8); return u; }

    // Writes as the patched out(float*) does (the float is widened to double
    // for the vararg call), reads as stock in(float*) does.
    float RoundTripFloat(const char* format, float value)
    {
        char line[64] = {};
        std::snprintf(line, sizeof(line), format, static_cast<double>(value));
        float parsed = 0.0f;
        if (std::sscanf(line, "%g", &parsed) != 1)
            return std::nanf("");
        return parsed;
    }

    double RoundTripDouble(const char* format, double value)
    {
        char line[64] = {};
        std::snprintf(line, sizeof(line), format, value);
        double parsed = 0.0;
        if (std::sscanf(line, "%lg", &parsed) != 1)
            return std::nan("");
        return parsed;
    }

    void TestFormatShape()
    {
        using namespace BZROpenShim::AsciiSavePrecision;
        Check(std::strcmp(kFloatFormat, "%.9g\r\n") == 0, "float format is %.9g CRLF");
        Check(std::strcmp(kDoubleFormat, "%.17g\r\n") == 0, "double format is %.17g CRLF");
        // The stock call sites push exactly one double argument.
        Check(std::strchr(kFloatFormat, '%') == std::strrchr(kFloatFormat, '%'), "float format has one conversion");
        Check(std::strchr(kDoubleFormat, '%') == std::strrchr(kDoubleFormat, '%'), "double format has one conversion");
    }

    void TestSentinel()
    {
        using namespace BZROpenShim::AsciiSavePrecision;
        const float sentinel = 999999.9f; // 0x497423FE
        Check(Bits(sentinel) == 0x497423FEu, "sentinel is 999999.875f");
        // The defect: stock %g reloads 1000000.0f, so == 999999.9f fails.
        Check(Bits(RoundTripFloat("%g\r\n", sentinel)) == 0x49742400u, "stock %g reloads the sentinel as 1e6");
        Check(RoundTripFloat(kFloatFormat, sentinel) == sentinel, "patched format reloads the sentinel exactly");
    }

    void TestFloatValues()
    {
        using namespace BZROpenShim::AsciiSavePrecision;
        const float values[] = {
            0.0f, -0.0f, 1.0f, -1.0f, 0.1f, 1.0f / 3.0f, 123456.789f, -8191.4375f,
            1234.5678f, 99999.0f, 1.0e10f, FLT_MAX, -FLT_MAX, FLT_MIN, FLT_EPSILON,
            1.0e-45f, // smallest denormal
        };
        for (float v : values)
            Check(Bits(RoundTripFloat(kFloatFormat, v)) == Bits(v), "float round-trip " + std::to_string(v));

        // A spread of bit patterns over every exponent (NaN/Inf excluded).
        int bad = 0;
        for (uint64_t i = 0; i < 0x100000000ull; i += 0x10001ull)
        {
            const uint32_t u = static_cast<uint32_t>(i);
            if ((u & 0x7F800000u) == 0x7F800000u)
                continue;
            float v; std::memcpy(&v, &u, 4);
            if (Bits(RoundTripFloat(kFloatFormat, v)) != u)
                ++bad;
        }
        Check(bad == 0, "float bit-pattern sweep round-trips (" + std::to_string(bad) + " bad)");
    }

    void TestDoubleValues()
    {
        using namespace BZROpenShim::AsciiSavePrecision;
        const double values[] = {
            0.0, -0.0, 0.1, 1.0 / 3.0, 999999.9, 123456789.123456789, DBL_MAX, DBL_MIN,
            DBL_EPSILON, 4.9406564584124654e-324,
        };
        for (double v : values)
            Check(Bits(RoundTripDouble(kDoubleFormat, v)) == Bits(v), "double round-trip " + std::to_string(v));
        Check(RoundTripDouble("%g\r\n", 0.1 + 0.2) != 0.1 + 0.2, "stock %g loses double precision");
    }
}

int main()
{
    TestFormatShape();
    TestSentinel();
    TestFloatValues();
    TestDoubleValues();
    if (g_failures)
    {
        std::printf("ascii_save_precision_tests: %d of %d checks failed\n", g_failures, g_checks);
        return 1;
    }
    std::printf("ascii_save_precision_tests: %d checks passed\n", g_checks);
    return 0;
}
