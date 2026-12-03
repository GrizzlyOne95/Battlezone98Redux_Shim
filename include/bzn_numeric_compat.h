// bzn_numeric_compat.h
// Reading comma-decimal floats in ASCII BZN/SAV text written under a German or
// Spanish C locale.

#pragma once

namespace BZROpenShim
{
    // Redux's ASCII reader parses each float line with MSVCR120
    // sscanf("%g") or sscanf("%lg") (in(float*) 0x004CEB10 and
    // in(double*) 0x004CEC20). The writer uses fprintf("%g"). Under
    // setlocale(LC_ALL, "German"/"Spanish") the writer printed
    // "0,996195" and "-4,37114e-008". Any later reader with a '.' locale
    // stops at the comma and gets 0 and -4. sscanf still returns 1, so
    // the load continues with a corrupted transform.
    //
    // This accepts only a line that is exactly one comma-decimal number:
    //   [space/tab]* [+|-] digit+ ',' digit* ([eE] [+|-] digit+)? [space/tab]*
    // and parses it without using the locale. Returns false for every
    // other line, including dot-decimal numbers, integers, "1,#QNAN",
    // "1,234,5" and empty lines. The caller then leaves the stock
    // sscanf result unchanged.
    //
    // No float line in a '.'-locale file contains a comma, so a true
    // result can only come from a comma-locale write.
    bool TryParseCommaDecimalLine(const char* line, double& value);
}
