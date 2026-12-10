#pragma once

// Pure part of [Fixes] ArmoryPowerupTargeting (src/patches/powerup_ai_name.cpp).

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace PowerupAiName
    {
        // GameObjectClass fields.
        constexpr std::size_t kClassKind = 0x1C;
        constexpr std::size_t kClassAiName = 0x84;
        constexpr std::size_t kClassAiName2 = 0xA4;
        constexpr int32_t kKindPowerup = 3;

        inline const char* AiName(const uint8_t* cls) { return reinterpret_cast<const char*>(cls + kClassAiName); }

        // The AI name for an object that is on neither team 0 nor the local player's.
        inline const char* Pick(const uint8_t* cls, bool active)
        {
            const char* enemy = reinterpret_cast<const char*>(cls + kClassAiName2);
            int32_t kind = 0;
            std::memcpy(&kind, cls + kClassKind, sizeof(kind));
            return active && enemy[0] == 0 && kind == kKindPowerup ? AiName(cls) : enemy;
        }

        // Stock: mov ecx,[ebp-8]; add ecx,0A4h; mov [ebp-10h],ecx. ecx, edx and
        // eax are all reloaded after it.
        constexpr std::size_t kSiteLength = 12;
        inline void EncodeSite(uint32_t site, uint32_t hook, uint8_t (&out)[kSiteLength])
        {
            const uint8_t code[kSiteLength] = {
                0xFF, 0x75, 0xF8,    // push dword ptr [ebp-8] ; class
                0xE8, 0, 0, 0, 0,    // call hook
                0x59,                // pop ecx
                0x89, 0x45, 0xF0,    // mov [ebp-10h], eax
            };
            std::memcpy(out, code, sizeof(code));
            const uint32_t rel = hook - (site + 8);
            std::memcpy(out + 4, &rel, sizeof(rel));
        }
    }
}
