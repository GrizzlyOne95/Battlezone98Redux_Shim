#pragma once

// Pure part of the BzE `cloak` weapon class (src/patches/cloak_class.cpp,
// Docs/CLOAK_CLASS.md, #1590). No Windows or engine headers, so
// tests/cloak_class_policy_tests.cpp runs it anywhere.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace CloakClassPolicy
    {
        // [WeaponClass] classLabel values. Redux registers 20 weapon
        // classes; `cloak` is BzE's own (4CC 'CLOK' there).
        constexpr char kCloakLabel[] = "cloak";
        constexpr char kImageRefractLabel[] = "imagerefract";

        // The word both stock specials write: owner obj76 + 0x14, where the
        // owner is *(weapon + 0x18).
        constexpr std::size_t kWeaponOwnerOffset = 0x18;
        constexpr std::size_t kOwnerFlagsOffset = 0x14;
        // WeaponClass: +0x10 is the classLabel pointer the class constructor
        // copies from its prototype (WeaponClass ctor 0x00611AA0).
        constexpr std::size_t kWeaponClassLabelOffset = 0x10;

        // Redux 2.2.301 (GOG), read from the shipped image:
        //   ImageRefract::Activate   0x004F2D20  sets 0x1 on every child part,
        //                                        clears 0x1 on the root, then
        //                                        root |= 0x40000400
        //   ImageRefract::Deactivate 0x004F2D70  clears 0x1 on every part,
        //                                        root &= ~0x40000400
        //   ImageRefract::IsActive   0x004F2CE0  root & 0x40000000
        //   RadarDamper::Activate    0x005B1D30  root |= 0x20000001
        //   RadarDamper::Deactivate  0x005B1D60  root &= ~0x20000001
        // BzE 1.3.9.1's cloak (Activate 0x00587760) sets 0x1 on every part
        // and root |= 0x400 | 0x1: the two stock states together.
        constexpr std::uint32_t kImageRefractActiveBits = 0x40000400u;
        constexpr std::uint32_t kRadarDamperActiveBits = 0x20000001u;
        constexpr std::uint32_t kImageRefractActiveMarker = 0x40000000u;

        inline char LowerAscii(char c)
        {
            return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
        }

        inline bool EqualsIgnoreCase(const char* a, const char* b)
        {
            if (!a || !b)
                return false;
            for (;; ++a, ++b)
            {
                if (LowerAscii(*a) != LowerAscii(*b))
                    return false;
                if (*a == '\0')
                    return true;
            }
        }

        // The label compare inside WeaponClass::Find asks, for each registered
        // class in turn, whether its label is the ODF's. A `cloak` ODF is
        // built by the stock imagerefract class and by no other.
        inline bool IsCloakAlias(const char* registeredLabel, const char* odfLabel)
        {
            return EqualsIgnoreCase(registeredLabel, kImageRefractLabel) &&
                EqualsIgnoreCase(odfLabel, kCloakLabel);
        }

        // The owner's flags once the stock Phantom VIR activation has run on
        // a cloak: the RED Field bits join them.
        constexpr std::uint32_t AfterActivate(std::uint32_t flagsAfterStockActivate)
        {
            return flagsAfterStockActivate | kRadarDamperActiveBits;
        }

        // The owner's flags once the stock Phantom VIR deactivation has run.
        constexpr std::uint32_t AfterDeactivate(std::uint32_t flagsAfterStockDeactivate)
        {
            return flagsAfterStockDeactivate & ~kRadarDamperActiveBits;
        }

        // A cloak is on exactly when its Phantom VIR half is: the inherited
        // IsActive is the stock one.
        constexpr bool IsActive(std::uint32_t ownerFlags)
        {
            return (ownerFlags & kImageRefractActiveMarker) != 0;
        }

        // Balance-changing, so a network game needs the mission's opt-in or
        // the lifted gates (every peer on the same OpenShim build). A peer
        // without OpenShim does not know the class at all.
        constexpr bool ShouldCloakRun(bool singlePlayer, bool missionOptIn, bool mpGateLift)
        {
            return singlePlayer || missionOptIn || mpGateLift;
        }

        // ---- the two call sites inside WeaponClass::Find (0x00611E30) ------

        // 0x0061200E: call dword ptr [_stricmp] (FF 15 imm32), cdecl, the
        // caller pops both arguments.
        constexpr std::size_t kLabelCompareSiteLength = 6;

        inline bool IsStockLabelCompareSite(const std::uint8_t (&bytes)[kLabelCompareSiteLength])
        {
            return bytes[0] == 0xFF && bytes[1] == 0x15;
        }

        // call hook; nop
        inline void EncodeLabelCompareSite(std::uint32_t site, std::uint32_t hook,
                                           std::uint8_t (&out)[kLabelCompareSiteLength])
        {
            const std::uint32_t rel = hook - (site + 5);
            out[0] = 0xE8;
            std::memcpy(out + 1, &rel, sizeof(rel));
            out[5] = 0x90;
        }

        // 0x00612028: mov ecx,[ebp-44h]; mov eax,[edx+4]; call eax. Entry
        // contract (bytes before the site, read from the shipped image):
        // 0x0061201B-0x00612022 push hi then lo, 0x00612023 mov ecx,[ebp-44h]
        // (the matched class prototype), 0x00612026 mov edx,[ecx] (its
        // vtable). Slot 1 is __thiscall(prototype, lo, hi), ret 8.
        constexpr std::size_t kBuildDispatchSiteLength = 8;
        constexpr std::uint8_t kStockBuildDispatchSite[kBuildDispatchSiteLength] = {
            0x8B, 0x4D, 0xBC, // mov ecx, [ebp-44h]
            0x8B, 0x42, 0x04, // mov eax, [edx+4]
            0xFF, 0xD0,       // call eax
        };

        inline bool IsStockBuildDispatchSite(const std::uint8_t (&bytes)[kBuildDispatchSiteLength])
        {
            return std::memcmp(bytes, kStockBuildDispatchSite, kBuildDispatchSiteLength) == 0;
        }

        // mov ecx,[ebp-44h]; call hook. The hook is __fastcall(prototype in
        // ecx, vtable in edx, lo, hi): it pops the same 8 bytes slot 1 does
        // and returns the class in eax.
        inline void EncodeBuildDispatchSite(std::uint32_t site, std::uint32_t hook,
                                            std::uint8_t (&out)[kBuildDispatchSiteLength])
        {
            const std::uint32_t rel = hook - (site + 8);
            out[0] = 0x8B;
            out[1] = 0x4D;
            out[2] = 0xBC;
            out[3] = 0xE8;
            std::memcpy(out + 4, &rel, sizeof(rel));
        }

        // ---- vtables --------------------------------------------------------

        // ImageRefractClass vtable 0x0087B000: scalar deleting destructor,
        // Build(lo, hi) 0x004F2AF0, BuildWeapon(owner) 0x004F2B80. The word
        // after slot 2 is the float 100.0, not code.
        constexpr std::size_t kClassVtableSlots = 3;
        constexpr std::size_t kClassBuildWeaponSlot = 2;

        // ImageRefract vtable 0x0087AFB8: 17 slots; the word after slot 16 is
        // the next class's RTTI locator.
        constexpr std::size_t kWeaponVtableSlots = 17;
        constexpr std::size_t kWeaponDestructorSlot = 0;  // 0x004F2C40, (flags), ret 4
        constexpr std::size_t kWeaponIsActiveSlot = 13;   // 0x004F2CE0
        constexpr std::size_t kWeaponActivateSlot = 14;   // 0x004F2D20, no arguments
        constexpr std::size_t kWeaponDeactivateSlot = 16; // 0x004F2D70, no arguments
    }
}
