// german_text_files_policy.h
//
// Corrections to the game's German objective, briefing and unit info files,
// from the Workshop mod "German translation fix" (3081850199) by Maverick
// Zero, used with permission. A row applies only to the exact stock file (size
// and hash), so a mod's own version is left alone. Text is Windows-1252, as in
// the game's files.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>

namespace BZROpenShim::GermanTextFiles
{
    struct Fix
    {
        const char* file;
        size_t size;   // of the stock file
        uint32_t hash; // FNV-1a of the stock file
        size_t offset; // where `stock` starts
        const char* stock;
        const char* text;
    };

    inline constexpr Fix kFixes[] = {
        { "bd11004.otf", 92, 0x704EAB1B, 43,
          "unmittelbar bevorsteht",
          "steht unmittelbar bevor" },
        { "bd15002.otf", 50, 0x10BB2924, 38,
          "Transport.",
          "Transporter." },
        { "bd15lose.des", 247, 0x1291F046, 16,
          "Transport",
          "Transporter" },
        { "bdmisn06.des", 1444, 0xFADF8E8B, 1319,
          "Teufel Rote",
          "Roten Teufel" },
        { "bvrdev.inf", 191, 0xD043E5AA, 6,
          "DOG-ROTE",
          "DOG-ROTER" },
        { "bvrdeva.inf", 191, 0xD043E5AA, 6,
          "DOG-ROTE",
          "DOG-ROTER" },
        { "bvrmpa.inf", 192, 0x99CEC240, 6,
          "DOG-ROTE",
          "DOG-ROTER" },
        { "bvrmpb.inf", 192, 0x99CEC240, 6,
          "DOG-ROTE",
          "DOG-ROTER" },
        { "ch01004.otf", 147, 0x8331BDA0, 66,
          "Sammelt",
          "Sammeln" },
        { "ch04004.otf", 28, 0xF0E9A3B9, 18,
          "Tarnung!",
          "Tarnung! (Taste G)" },
        { "misn18l1.des", 303, 0x7326B6AA, 42,
          "Transport",
          "Transporter" },
        { "misns203.otf", 67, 0x853A950B, 53,
          "Nav-Boje.",
          "Nav-Boje" },
        { "misns700.otf", 60, 0xA9B22100, 39,
          "vom",
          "aus dem" },
        { "misns701.otf", 105, 0xAD095FBE, 43,
          "und \r\nbringen",
          "aus\r\nund bringen" },
        { "misns705.otf", 58, 0xFA776611, 15,
          "versteckte",
          "versteckten" },
        { "misns706.otf", 58, 0xFA776611, 15,
          "versteckte",
          "versteckten" },
    };
    constexpr size_t kFixCount = sizeof(kFixes) / sizeof(kFixes[0]);

    inline uint32_t Hash(const char* data, size_t size)
    {
        uint32_t hash = 0x811C9DC5u;
        for (size_t i = 0; i < size; ++i)
            hash = (hash ^ static_cast<unsigned char>(data[i])) * 0x01000193u;
        return hash;
    }

    // The row for a file name in any case, or kFixCount.
    inline size_t Find(const char* name)
    {
        for (size_t i = 0; name && i < kFixCount; ++i)
        {
            const char* a = name;
            const char* b = kFixes[i].file;
            while (*a && (*a >= 'A' && *a <= 'Z' ? *a + ('a' - 'A') : *a) == *b)
                ++a, ++b;
            if (!*a && !*b)
                return i;
        }
        return kFixCount;
    }

    // True, with the corrected bytes in `out`, when `data` is row `index`'s stock file.
    inline bool Correct(size_t index, const char* data, size_t size, std::string& out)
    {
        if (index >= kFixCount || !data)
            return false;
        const Fix& fix = kFixes[index];
        const size_t length = std::strlen(fix.stock);
        if (size != fix.size || fix.offset + length > size || Hash(data, size) != fix.hash ||
            std::memcmp(data + fix.offset, fix.stock, length) != 0)
            return false;
        out.assign(data, size);
        out.replace(fix.offset, length, fix.text);
        return true;
    }

    // Set once the game's language can be read; null means never German.
    using IsGermanFn = bool (*)();
    inline IsGermanFn volatile g_IsGerman = nullptr;

    // The corrected file to hand out instead of `data`, or null. The copy is
    // made once and kept, so the pointer stays valid whoever holds it.
    inline const std::string* Serve(size_t index, const char* data, size_t size)
    {
        static std::mutex s_mutex;
        static std::string s_served[kFixCount];
        std::string text;
        if (!Correct(index, data, size, text))
            return nullptr;
        std::lock_guard<std::mutex> lock(s_mutex);
        if (s_served[index].empty())
            s_served[index] = text;
        return &s_served[index];
    }
}
