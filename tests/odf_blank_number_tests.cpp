// Host tests for include/odf_blank_number.h.
#include "../include/odf_blank_number.h"

#include <cstdio>

using BZROpenShim::OdfBlankNumber::HasNumber;

static int g_Failures = 0;

static void Check(bool ok, const char* what)
{
    if (!ok)
    {
        ++g_Failures;
        std::printf("FAIL: %s\n", what);
    }
}

int main()
{
    Check(!HasNumber(nullptr, false), "null");
    Check(!HasNumber("", false), "blank integer");
    Check(!HasNumber("", true), "blank float");
    Check(!HasNumber(" \t\r\n", true), "whitespace only");
    Check(!HasNumber("-", true), "sign only");
    Check(!HasNumber(".", true), "point only");
    Check(!HasNumber("abc", false), "text");
    Check(HasNumber("0", false), "zero");
    Check(HasNumber(" -12", false), "signed with leading space");
    Check(HasNumber("0x1F", false), "hex");
    Check(!HasNumber("0xZZ", false), "malformed hex");
    Check(HasNumber("3 // note", false), "number then text");
    Check(HasNumber("1.5f", true), "float suffix");
    Check(HasNumber("-.5", true), "fraction without a leading digit");
    Check(!HasNumber(".5", false), "%d stores nothing from .5");
    if (g_Failures == 0)
        std::printf("odf_blank_number_tests passed\n");
    return g_Failures ? 1 : 0;
}
