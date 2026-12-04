// lua_api_fixes.h -- pure byte/helper logic for four stock BZR Lua API fixes:
//
//   1. GetWeaponClass / GetBase / GetPilotClass null-padded strings:
//      Stock calls lua_pushlstring(L, buf, 8) with a hardcoded length of 8,
//      returning embedded NUL bytes for ODF/class names shorter than 8 chars.
//      (Stock GetOdf already scans for '\0' up to 8 chars.) Retargeting the
//      three call sites to PushBoundedCString restores strnlen(s, maxLen).
//
//   2. HoppedOutOf(h) returning 0 results instead of 1:
//      Stock pushes the vehicle handle via PushHandle(L, h), executes
//      `add esp, 8; xor eax, eax; mov esp, ebp; pop ebp; ret`, discarding the
//      pushed handle. Replacing `83 C4 08 33 C0` (5 bytes; `add esp, 8` is
//      redundant right before `mov esp, ebp`) with `B8 01 00 00 00` (`mov eax, 1`)
//      returns the pushed handle cleanly without touching padding.
//
//   3. MAT_3D.__newindex whole-vector assignment (right/up/front/posit):
//      Stock pushes Lua stack index 2 (the key string) instead of index 3 (the
//      value) when calling TestVector3D(L, idx), so `mat.posit = vec` is a
//      silent no-op. Changing `6A 02` -> `6A 03` at all four sites fixes it.
//
//   4. GetPlayerHandle(team) always returning nil:
//      Stock delegates to GetTeamSlot(TEAM_SLOT_PLAYER=0, team), reading
//      Team::slots[0], which the engine never populates. Resolving the local
//      player first and otherwise scanning GameObject::objectList for a live
//      object on `team` with `isUser` (+0x78) set returns the player handle.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace LuaApiFixes
    {
        enum class SiteState : uint8_t
        {
            Unknown = 0,
            Stock = 1,
            Patched = 2,
        };

        // Complete-object relative offset of GameObject/NetGameObject::isUser
        // on GOG Redux 2.2.301 (proven by FUN_00581850 `mov al,[ecx+0x78]`,
        // called from 0x00581B45 and 0x00599F4F for " %s User (%d) Type (%c)").
        static constexpr std::size_t kGameObjectIsUserOffset = 0x78;
        static constexpr std::size_t kObj76FlagsOffset = 0x14;
        static constexpr uint32_t kObj76RemovedFlag = 0x200u;

        // Computes bounded C-string length stopping at the first NUL byte or
        // maxLen, matching stock GetOdf's loop.
        inline std::size_t BoundedCStringLength(const char* s, std::size_t maxLen) noexcept
        {
            if (!s)
                return 0;
            std::size_t len = 0;
            while (len < maxLen && s[len] != '\0')
                ++len;
            return len;
        }

        // --- HoppedOutOf epilogue (0x00504D0B..0x00504D13, 9 bytes) ----------
        static constexpr std::size_t kHoppedOutOfWindowLen = 9;
        static constexpr std::size_t kHoppedOutOfPatchLen = 5;

        // Stock: 83 C4 08 33 C0 8B E5 5D C3
        //   add esp, 8 ; xor eax, eax ; mov esp, ebp ; pop ebp ; ret
        static constexpr uint8_t kHoppedOutOfStock[kHoppedOutOfWindowLen] = {
            0x83, 0xC4, 0x08, 0x33, 0xC0, 0x8B, 0xE5, 0x5D, 0xC3
        };
        // Patched: B8 01 00 00 00 8B E5 5D C3
        //   mov eax, 1 ; mov esp, ebp ; pop ebp ; ret
        static constexpr uint8_t kHoppedOutOfPatched[kHoppedOutOfWindowLen] = {
            0xB8, 0x01, 0x00, 0x00, 0x00, 0x8B, 0xE5, 0x5D, 0xC3
        };

        inline SiteState ClassifyHoppedOutOfReturn(const uint8_t bytes[kHoppedOutOfWindowLen]) noexcept
        {
            if (std::memcmp(bytes, kHoppedOutOfStock, kHoppedOutOfWindowLen) == 0)
                return SiteState::Stock;
            if (std::memcmp(bytes, kHoppedOutOfPatched, kHoppedOutOfWindowLen) == 0)
                return SiteState::Patched;
            return SiteState::Unknown;
        }

        // --- MAT_3D.__newindex vector arg push (7-byte guard window) ---------
        // Stock:   6A 02 8B 45 08 50 E8  (push 2 ; mov eax,[ebp+8] ; push eax ; call TestVector3D)
        // Patched: 6A 03 8B 45 08 50 E8  (push 3 ; mov eax,[ebp+8] ; push eax ; call TestVector3D)
        static constexpr std::size_t kMatrixVecArgWindowLen = 7;
        static constexpr std::size_t kMatrixVecArgPatchLen = 2;

        static constexpr uint8_t kMatrixVecArgTail[5] = { 0x8B, 0x45, 0x08, 0x50, 0xE8 };
        static constexpr uint8_t kMatrixVecArgStock[kMatrixVecArgPatchLen] = { 0x6A, 0x02 };
        static constexpr uint8_t kMatrixVecArgPatched[kMatrixVecArgPatchLen] = { 0x6A, 0x03 };

        inline SiteState ClassifyMatrixVecArgSite(const uint8_t bytes[kMatrixVecArgWindowLen]) noexcept
        {
            if (std::memcmp(bytes + 2, kMatrixVecArgTail, sizeof(kMatrixVecArgTail)) != 0)
                return SiteState::Unknown;
            if (bytes[0] == 0x6A && bytes[1] == 0x02)
                return SiteState::Stock;
            if (bytes[0] == 0x6A && bytes[1] == 0x03)
                return SiteState::Patched;
            return SiteState::Unknown;
        }

        // --- Direct rel32 call site helpers ----------------------------------
        inline bool DecodeRel32CallTarget(uint32_t siteAddr, const uint8_t callBytes[5], uint32_t& outTarget) noexcept
        {
            outTarget = 0;
            if (!siteAddr || callBytes[0] != 0xE8)
                return false;
            int32_t rel = 0;
            std::memcpy(&rel, callBytes + 1, sizeof(rel));
            outTarget = static_cast<uint32_t>(static_cast<int64_t>(siteAddr) + 5 + rel);
            return true;
        }

        inline void EncodeRel32Call(uint32_t siteAddr, uint32_t targetAddr, uint8_t outBytes[5]) noexcept
        {
            outBytes[0] = 0xE8;
            const int32_t rel = static_cast<int32_t>(targetAddr - (siteAddr + 5u));
            std::memcpy(outBytes + 1, &rel, sizeof(rel));
        }
    }
}
