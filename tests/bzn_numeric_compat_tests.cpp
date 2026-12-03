#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "bzn_numeric_compat.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include "test_check.h"

using OpenShimTest::Check;

namespace
{
    bool Parses(const char* line, double expected)
    {
        double value = -12345.0;
        if (!BZROpenShim::TryParseCommaDecimalLine(line, value))
            return false;
        if (expected == 0.0)
            return value == 0.0 && std::signbit(value) == std::signbit(expected);
        return value == expected;
    }

    bool Rejects(const char* line)
    {
        double value = -12345.0;
        return !BZROpenShim::TryParseCommaDecimalLine(line, value) && value == -12345.0;
    }

    // The writer side, as a German-locale fprintf("%g") prints it: build the
    // C-locale %g text and swap the decimal point. glibc and MSVCR120 agree on
    // %g except the exponent width (e+006 vs e+06), which is tested
    // separately below.
    void RoundTripCommaG(double source, const char* label)
    {
        char text[64];
        std::snprintf(text, sizeof(text), "%g", source);
        char* dot = std::strchr(text, '.');
        if (!dot)
            return;  // Integers print without a separator. Stock reads them.
        *dot = ',';
        double value = 0.0;
        const bool ok = BZROpenShim::TryParseCommaDecimalLine(text, value);
        double expected = 0.0;
        std::snprintf(text, sizeof(text), "%g", source);
        std::sscanf(text, "%lg", &expected);
        Check(ok && value == expected, label);
    }
}

int main()
{
    // The values from issue #1076: what the stock reader made of them under a
    // comma locale, and what they should be.
    Check(Parses("0,996195", 0.996195), "fraction");
    Check(Parses("-0,0871557", -0.0871557), "negative fraction");
    Check(Parses("-4,37114e-008", -4.37114e-8), "MSVC three-digit exponent");
    Check(Parses("-4,37114e-08", -4.37114e-8), "two-digit exponent");
    Check(Parses("1,5E+003", 1500.0), "upper-case exponent with sign");
    Check(Parses("1234,56", 1234.56), "position");
    Check(Parses("+2,5", 2.5), "explicit plus");
    Check(Parses("-0,0", -0.0), "negative zero keeps its sign");
    Check(Parses("7,", 7.0), "trailing comma, no fraction digits");
    Check(Parses("  0,5\t ", 0.5), "surrounding blanks");

    // Everything else is left to stock sscanf unchanged.
    Check(Rejects(nullptr), "null");
    Check(Rejects(""), "empty");
    Check(Rejects("   "), "blank");
    Check(Rejects("0.996195"), "dot decimal");
    Check(Rejects("1"), "integer");
    Check(Rejects("-1"), "negative integer");
    Check(Rejects("1e+006"), "integer mantissa exponent");
    Check(Rejects("1,#QNAN"), "MSVC NaN text");
    Check(Rejects("-1,#IND"), "MSVC indefinite text");
    Check(Rejects("1,#INF"), "MSVC infinity text");
    Check(Rejects(",5"), "no integer digit");
    Check(Rejects("-,5"), "sign without integer digit");
    Check(Rejects("1,2,3"), "two commas");
    Check(Rejects("1.2,3"), "dot and comma");
    Check(Rejects("1,5e"), "exponent without digits");
    Check(Rejects("1,5e+"), "exponent sign without digits");
    Check(Rejects("1,5 x"), "trailing text");
    Check(Rejects("x 1,5"), "leading text");
    Check(Rejects("1, 5"), "blank inside number");
    Check(Rejects("--1,5"), "double sign");
    Check(Rejects("1,0e999"), "out of range");
    Check(Rejects("0x1,8"), "hex");
    Check(Rejects("right_x [1] ="), "record header");
    Check(Rejects("0000000000000000000000000000000000000000000000000000000000000001,5"),
        "longer than the normalisation buffer");

    // A whole spread of %g outputs, as a comma locale writes them, must give
    // what a C-locale %lg read of the dot text gives.
    const double samples[] = {
        0.996195, -0.0871557, -4.37114e-8, 1234.56, 12.5, -0.5, 999999.875,
        3.4e38, 1.17549435e-38, 6.02214076e23, -2.5e-5, 0.1, 1e-300,
    };
    for (double sample : samples)
        RoundTripCommaG(sample, "comma %g round trip");
    for (int i = -2000; i <= 2000; ++i)
        RoundTripCommaG(i / 7.0, "comma %g sweep");

    // Narrowing to float, as the in(float*) hook does, matches what a
    // C-locale %g read into a float would produce for the dot text.
    double wide = 0.0;
    Check(BZROpenShim::TryParseCommaDecimalLine("0,996195", wide), "float source");
    float narrowed = static_cast<float>(wide);
    float stock = 0.0f;
    std::sscanf("0.996195", "%g", &stock);
    Check(narrowed == stock, "float narrowing matches a C-locale %g read");

    return OpenShimTest::ExitCode();
}
