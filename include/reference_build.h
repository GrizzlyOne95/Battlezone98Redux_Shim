#pragma once
// reference_build.h
// BZR Open Shim - may code built on literal engine addresses run?
//
// Two kinds of OpenShim code touch engine addresses:
//
//  - patches.json-driven code (HookEngine::BindEngineRows, EngineAddress,
//    ResolveEngineAddress, ResolveNamedAddress, the patch list). A
//    build_overlays entry in patches.json moves those to a new exe build, and
//    a row the overlay does not carry reads as missing, so the feature stands
//    down on its own.
//  - code with an address written into it as a literal, or that identifies the
//    exe by its SHA-256. Nothing can move those: they are right for the
//    reference build (Redux 2.2.301, GOG and Steam share one link) and stale on
//    every other.
//
// This header is the one place that answers "may the second kind run". It
// answers from the exe's PE link timestamp only, so it can be asked at
// process attach, before patches.json is read:
//
//   base build (reference stamp)        -> yes
//   patches.json overlay build          -> no: patches.json features run with the
//                                          overlay's addresses, literal code stands down
//   unknown build                       -> no (RunPatcher already applies nothing)
//
// The pure part is host-tested (tests/reference_build_tests.cpp); the Windows
// part reads the running exe and logs one line per subsystem that stands down.
// scripts/check_engine_literals.py keeps new literals from appearing.
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace BZROpenShim::ReferenceBuild
{
    // Link timestamp of the build the literal addresses were taken from.
    inline constexpr uint32_t kLinkStamp = 0x58D9D6CCu;
    inline constexpr char kLabel[] = "2.2.301";
    // SHA-256 of the shipped reference exes (the Steam file is SteamStub-wrapped).
    inline constexpr char kGogSha256[] = "8D71F56C1314E69A8AD38F4EEAF20A8FF825965A84CF196E5F77EA4CC3377413";
    inline constexpr char kSteamSha256[] = "D298782FC9A13EDB0665DB934110440C45461031DB5F7FE1A76C8784B61CC90D";

    // The policy: literal addresses apply to the reference link and nothing else.
    constexpr bool LiteralAddressesApply(uint32_t exeStamp)
    {
        return exeStamp == kLinkStamp;
    }

    // Case-insensitive: the shim's two hashers emit different cases.
    constexpr bool Sha256Equals(std::string_view a, std::string_view b)
    {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
        {
            char x = a[i], y = b[i];
            if (x >= 'a' && x <= 'f') x = static_cast<char>(x - 'a' + 'A');
            if (y >= 'a' && y <= 'f') y = static_cast<char>(y - 'a' + 'A');
            if (x != y) return false;
        }
        return true;
    }

    constexpr bool IsReferenceSha256(std::string_view hex, bool steam)
    {
        return Sha256Equals(hex, steam ? kSteamSha256 : kGogSha256);
    }

    constexpr bool IsReferenceSha256(std::string_view hex)
    {
        return IsReferenceSha256(hex, false) || IsReferenceSha256(hex, true);
    }
}

#ifdef _WIN32
// Include after the file's own <Windows.h>, so its WIN32_LEAN_AND_MEAN and
// winsock choices stand.
#include <Windows.h>
#include <cstring>

#include "shim_log.h"

namespace BZROpenShim::ReferenceBuild
{
    // PE link timestamp of the running exe; 0 when its headers are unreadable.
    inline uint32_t RunningExeStamp()
    {
        const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
        if (!base) return 0;
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
        return nt->FileHeader.TimeDateStamp;
    }

    // Silent form, for callers that may not log (loader lock, per-frame paths).
    inline bool LiteralAddressesApply()
    {
        return LiteralAddressesApply(RunningExeStamp());
    }

    // The gate every literal-address or SHA-identity subsystem asks before it
    // installs. On a build it does not apply to, logs one line naming the
    // subsystem (once per subsystem per module) and returns false.
    inline bool LiteralAddressesApply(const char* subsystem)
    {
        const uint32_t stamp = RunningExeStamp();
        if (LiteralAddressesApply(stamp)) return true;

        static SRWLOCK lock = SRWLOCK_INIT;
        static const char* logged[64] = {};
        static size_t loggedCount = 0;
        bool first = true;
        AcquireSRWLockExclusive(&lock);
        for (size_t i = 0; i < loggedCount; ++i)
            if (std::strcmp(logged[i], subsystem) == 0) { first = false; break; }
        if (first && loggedCount < sizeof(logged) / sizeof(logged[0]))
            logged[loggedCount++] = subsystem;
        ReleaseSRWLockExclusive(&lock);
        if (first)
            LogShimA(LogLevel::Warn, "build",
                "[BUILD] %s stands down: it uses engine addresses written into OpenShim's code for Redux %s "
                "(link stamp 0x%08X), and this exe is linked 0x%08X; only patches.json addresses follow a build overlay",
                subsystem, kLabel, kLinkStamp, stamp);
        return false;
    }
}
#endif
