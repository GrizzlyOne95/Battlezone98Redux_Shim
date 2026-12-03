// ascii_save_precision.h
// BZR Open Shim - full-precision float/double text in ASCII saves
// ([Fixes] AsciiSavePrecision; patches "ASCII Save Float Precision" and
// "ASCII Save Double Precision").
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Stock out(float*) and out(double*) print each value with "%g\r\n" when
// binarySave is 0 (/asciisave). %g keeps 6 significant digits, so a text save
// does not reload the values it wrote: 999999.875f, the 999999.9f "unset"
// sentinel the mission scripts compare against, is written as "1e+06" and
// reads back as 1000000.0f. BlackDog11Mission (Red Odyssey "Stranded") tests
// explodeTime == 999999.9f to start its portal detonation, so after such a
// load the mission can never end.
//
// The patches point the two push imm32 operands at these strings instead.
// 9 and 17 significant digits are the shortest that round-trip every IEEE
// single and double. The stock readers (sscanf "%g" / "%lg") accept them, so
// stock Redux loads the saves too.

#pragma once

namespace BZROpenShim::AsciiSavePrecision
{
    // Each format takes one double argument, as the stock call sites push it
    // (out(float*) widens with cvtss2sd first).
    inline constexpr char kFloatFormat[] = "%.9g\r\n";
    inline constexpr char kDoubleFormat[] = "%.17g\r\n";
}
