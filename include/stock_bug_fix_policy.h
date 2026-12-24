// stock_bug_fix_policy.h
// BZR Open Shim - pure rules for src/patches/stock_bug_fixes.cpp and
// src/patches/ai_plan_fixes.cpp (no engine access).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace StockBugFix
    {
        // [NormalView] Time in a .trn. Stock reads it with "%i", so a leading
        // zero makes it octal: 0900 is 0 and 0745 is 485. Returns the decimal
        // value for a plain digit string that starts with a zero, else the
        // value stock read.
        inline int DecimalMapTime(const char* text, int stockValue)
        {
            if (!text)
                return stockValue;
            while (*text == ' ' || *text == '\t')
                ++text;
            if (*text != '0')
                return stockValue;
            int value = 0;
            int digits = 0;
            for (; *text >= '0' && *text <= '9'; ++text)
            {
                if (++digits > 6)
                    return stockValue;
                value = value * 10 + (*text - '0');
            }
            const bool ends = *text == '\0' || *text == ' ' || *text == '\t' || *text == '\r' ||
                              *text == '\n' || *text == ';';
            return ends ? value : stockValue;
        }

        // Debriefings stock missions ask for that were never shipped, and the
        // shipped text (in every language) that says what happened.
        struct DebriefingSubstitute
        {
            const char* missing;
            const char* shipped;
        };
        inline constexpr DebriefingSubstitute kDebriefingSubstitutes[] = {
            { "bd02lsea", "bd03lsea.des" }, // the Recycler was lost
            { "bd04lose", "misn04l2.des" }, // the hauler or the portal was destroyed
            { "bd06lsed", "ch08lseb.des" }, // out of time
            { "ch01lsee", "misn04l2.des" }, // the relic was destroyed in the blast
            { "misn14l", "misn14l3.des" },  // the CCA scientists were lost
        };

        // `name` may carry an extension; the case does not matter.
        inline const char* SubstituteDebriefing(const char* name)
        {
            if (!name)
                return nullptr;
            for (const DebriefingSubstitute& entry : kDebriefingSubstitutes)
            {
                size_t i = 0;
                for (; entry.missing[i]; ++i)
                {
                    char c = name[i];
                    if (c >= 'A' && c <= 'Z')
                        c = static_cast<char>(c - 'A' + 'a');
                    if (c != entry.missing[i])
                        break;
                }
                if (!entry.missing[i] && (name[i] == '\0' || name[i] == '.'))
                    return entry.shipped;
            }
            return nullptr;
        }

        // The two line formats of the sprite table parser, with the material name
        // at 15 characters: "%16s" writes 17 bytes into a 16-byte field.
        inline constexpr char kSpriteLineFull[] = "\"%32[^\"]\" %15s %d %d %d %d %d %d 0x%8x";
        inline constexpr char kSpriteLineShort[] = "\"%32[^\"]\" %15s %hu %hu %hu %hu 0x%8x";

        // The two AI build-plan level checks mark a level unsatisfied, then ask
        // whether the team can make the item. The block is a 7-byte store
        // followed by the 49-byte question; this returns it with the question
        // first. Two call operands and the last jump are corrected for the
        // move; the jump over the second question then lands on the store.
        inline constexpr size_t kPlanBlockSize = 56;
        inline constexpr size_t kPlanMarkSize = 7;
        using PlanBlock = std::array<uint8_t, kPlanBlockSize>;

        inline bool ReorderPlanBlock(const PlanBlock& stock, PlanBlock& out)
        {
            // mov dword [ebp-xx],1 ... call ... jne +16h ... call ... je
            if (stock[0] != 0xC7 || stock[1] != 0x45 || stock[3] != 1 || stock[0x13] != 0xE8 ||
                stock[0x20] != 0x75 || stock[0x21] != 0x16 || stock[0x2C] != 0xE8 ||
                stock[0x36] != 0x74 || stock[0x37] > 0x7F - kPlanMarkSize)
                return false;
            constexpr size_t question = kPlanBlockSize - kPlanMarkSize;
            std::memcpy(out.data(), stock.data() + kPlanMarkSize, question);
            std::memcpy(out.data() + question, stock.data(), kPlanMarkSize);
            for (const size_t operand : { size_t{ 0x14 }, size_t{ 0x2D } })
            {
                uint32_t rel = 0;
                std::memcpy(&rel, stock.data() + operand, sizeof(rel));
                rel += static_cast<uint32_t>(kPlanMarkSize);
                std::memcpy(out.data() + operand - kPlanMarkSize, &rel, sizeof(rel));
            }
            out[0x37 - kPlanMarkSize] = static_cast<uint8_t>(stock[0x37] + kPlanMarkSize);
            return true;
        }
    }
}
