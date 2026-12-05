#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

// Guard for the GAS sound record creator (0x0043AF00, see gas_record_guard.cpp).
// Engine-independent so the host tests can drive it.
//
// The record's name field (+0x04) is 16 bytes; stock copies the caller's name
// into it with an unbounded strcpy, so a 32+ character name reaches the bof
// (+0x24) and mod (+0x28) callbacks the per-frame sound update calls (if the
// sound loads), and one of 132+ characters runs past the 0x88-byte record.
// The callbacks themselves come from the caller's GAS_CTRL template; a caller
// that hands over a bad template (an OpenShim call with too few arguments did,
// PR #1154) leaves garbage there and the update calls it.
namespace BZROpenShim::GasRecordGuard
{
    constexpr size_t kNameFieldSize = 16;
    constexpr size_t kBofOffset = 0x24;
    constexpr size_t kModOffset = 0x28;
    constexpr size_t kEofOffset = 0x2C;
    constexpr size_t kRecordSize = 0x88;
    // GAS_CTRL template the creator copies to +0x04 (11 dwords).
    constexpr size_t kCtrlSize = 0x2C;

    // Bit per callback slot, in the order bof, mod, eof.
    constexpr unsigned kBofBit = 1u;
    constexpr unsigned kModBit = 2u;
    constexpr unsigned kEofBit = 4u;

    // Returns the name to hand the stock creator: `name` itself when it fits
    // the field (or is null), else `buffer` holding its first 15 characters.
    // `truncated` reports which.
    inline const char* BoundName(const char* name, char (&buffer)[kNameFieldSize], bool& truncated)
    {
        truncated = false;
        if (!name)
            return name;
        size_t length = 0;
        while (length < kNameFieldSize && name[length] != '\0')
            ++length;
        if (length < kNameFieldSize)
            return name;
        std::memcpy(buffer, name, kNameFieldSize - 1);
        buffer[kNameFieldSize - 1] = '\0';
        truncated = true;
        return buffer;
    }

    // Clears the callback slots of `record` that cannot be genuine. The game
    // never sets bof or mod (no stock template writes them), so any non-null
    // value there is cleared; a non-null eof is kept only when `isValidEof`
    // accepts it. A plain "points at code" test is not enough: a live run saw
    // a garbage bof that happened to land inside the exe's .text.
    // Returns the bits of the slots it cleared; `cleared[i]` receives the
    // rejected value of slot i (bof, mod, eof), 0 when kept.
    template <typename IsValidEof>
    unsigned ClearBadCallbacks(uint8_t* record, IsValidEof isValidEof, uintptr_t (&cleared)[3])
    {
        const size_t offsets[3] = { kBofOffset, kModOffset, kEofOffset };
        unsigned mask = 0;
        for (size_t i = 0; i < 3; ++i)
        {
            cleared[i] = 0;
            uint32_t value = 0;
            std::memcpy(&value, record + offsets[i], sizeof(value));
            if (value == 0 || (offsets[i] == kEofOffset && isValidEof(static_cast<uintptr_t>(value))))
                continue;
            cleared[i] = value;
            const uint32_t zero = 0;
            std::memcpy(record + offsets[i], &zero, sizeof(zero));
            mask |= 1u << i;
        }
        return mask;
    }
}
