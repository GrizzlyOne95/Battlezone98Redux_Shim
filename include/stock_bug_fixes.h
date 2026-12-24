// stock_bug_fixes.h -- installers for src/patches/stock_bug_fixes.cpp.
#pragma once

#include <cstdint>

namespace BZROpenShim
{
    namespace Hooks
    {
        bool IsStockBugFixPatchName(const char* name);
        // The detour for one of the REL32 fixes, or 0 to leave the stock call.
        // originalTarget is what the stock call at `site` reaches.
        uint32_t PrepareStockBugFix(const char* name, uint32_t site, void* originalTarget);

        inline constexpr char kAipCommentPatchName[] = "AIP Comment At End Of File";
        // Detour for the .aip comment stripper's end-of-file store at `site`
        // (seven stolen bytes).
        uint32_t PrepareAipCommentEndHook(uint32_t site);
    }
}
