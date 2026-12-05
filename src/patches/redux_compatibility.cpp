// redux_compatibility.cpp

#include "redux_compatibility.h"

#include "bzn_numeric_compat.h"
#include "numeric_locale_compat.h"
#include "patcher.h"
#include "trn_codec.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include "reference_build.h"
#include "startup_file_sha256.h"

#include <array>
#include <atomic>
#include <climits>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <limits>

namespace BZROpenShim
{
    namespace
    {
        constexpr char kLocalePatchName[] = "Redux Numeric Locale Compatibility Call";
        constexpr char kTrnModePatchName[] = "Redux TRN Binary Writer Mode";
        constexpr char kTrnWritePatchName[] = "Redux TRN Canonical Fwrite Hook";
        constexpr char kBznFloatPatchName[] = "Redux BZN Comma Decimal Float Read";
        constexpr char kBznDoublePatchName[] = "Redux BZN Comma Decimal Double Read";
        bool g_LocaleApplied = false;
        bool g_BznApplied = false;
        bool g_TrnApplied = false;

        using LanguageInitializer = int (__cdecl*)();
        using ReduxFwrite = size_t (__cdecl*)(const void*, size_t, size_t, void*);
        using ReduxSscanf = int (__cdecl*)(const char*, const char*, ...);

        LanguageInitializer g_OriginalLanguageInitializer = nullptr;
        SetLocaleFunction g_ReduxSetLocale = nullptr;
        ReduxFwrite g_ReduxFwrite = nullptr;
        ReduxSscanf g_ReduxSscanf = nullptr;
        std::atomic<unsigned> g_BznCommaRepairs { 0 };
        char g_TrnBinaryMode[] = "wb";

        bool BytesEqual(uint32_t address, const uint8_t* expected, size_t size)
        {
            std::vector<uint8_t> current(size);
            return HookEngine::ReadMemory(address, current.data(), current.size()) &&
                std::memcmp(current.data(), expected, size) == 0;
        }

        bool WaitForSettledCompatibilityBytes(uint32_t moduleBase, bool steam)
        {
            static constexpr uint8_t kLocaleContext[] = {
                0x00, 0x83, 0xC4, 0x04, 0xE8, 0x7F, 0x80, 0x20, 0x00, 0xE8,
                0xBA, 0x50, 0x20, 0x00, 0xE8, 0x95, 0x22, 0x07, 0x00, 0x68,
                0x18, 0x3C, 0x87, 0x00,
            };
            static constexpr uint8_t kTrnWriterContext[] = {
                0x68, 0x5C, 0x67, 0x87, 0x00, 0x8D, 0x85, 0x7C, 0xEF, 0xFF,
                0xFF, 0x50, 0xFF, 0x15, 0xE0, 0x94, 0x86, 0x00, 0x83, 0xC4,
                0x08, 0x89, 0x85, 0x70, 0xDF, 0xFF, 0xFF, 0x83, 0xBD, 0x70,
                0xDF, 0xFF, 0xFF, 0x00, 0x74, 0x4E, 0x8B, 0x8D, 0x70, 0xDF,
                0xFF, 0xFF, 0x51, 0x8B, 0x95, 0x3C, 0xDF, 0xFF, 0xFF, 0x52,
                0x6A, 0x01, 0x8B, 0x85, 0x44, 0xDF, 0xFF, 0xFF, 0x50, 0xFF,
                0x15, 0x84, 0x94, 0x86, 0x00,
            };

            const uint32_t localeAddress = moduleBase + 0x00218E38u;
            const uint32_t trnAddress = moduleBase + 0x00386E5Fu;
            const int attempts = steam ? 3000 : 1;
            for (int attempt = 0; attempt < attempts; ++attempt)
            {
                if (BytesEqual(localeAddress, kLocaleContext, sizeof(kLocaleContext)) &&
                    BytesEqual(trnAddress, kTrnWriterContext, sizeof(kTrnWriterContext)))
                {
                    return true;
                }
                if (attempt + 1 < attempts)
                    Sleep(10);
            }
            return false;
        }

        HookEngine::PatchDef* FindPatch(std::vector<HookEngine::PatchDef>& patches, const char* name)
        {
            for (auto& patch : patches)
            {
                if (patch.name == name)
                    return &patch;
            }
            return nullptr;
        }

        bool PatchHasExpectedBytes(const HookEngine::PatchDef* patch, const uint8_t* expected, size_t size)
        {
            return patch && patch->verified && patch->address != 0 &&
                patch->expected_original.size() == size &&
                std::memcmp(patch->expected_original.data(), expected, size) == 0 &&
                BytesEqual(patch->address, expected, size);
        }

        bool AddressBelongsToModule(const void* address, HMODULE expectedModule)
        {
            HMODULE owner = nullptr;
            return address && expectedModule &&
                GetModuleHandleExW(
                    GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    reinterpret_cast<LPCWSTR>(address), &owner) &&
                owner == expectedModule;
        }

        int __cdecl ReduxLanguageInitializerHook()
        {
            const int language = g_OriginalLanguageInitializer ? g_OriginalLanguageInitializer() : 0;
            char previousNumeric[96] = {};
            if (g_ReduxSetLocale)
            {
                if (const char* previous = g_ReduxSetLocale(LC_NUMERIC, nullptr))
                    strncpy_s(previousNumeric, previous, _TRUNCATE);
            }
            const bool applied = EnforceCNumericLocale(g_ReduxSetLocale);
            char numericAfter[96] = {};
            char allCategories[256] = {};
            if (g_ReduxSetLocale)
            {
                if (const char* numeric = g_ReduxSetLocale(LC_NUMERIC, nullptr))
                    strncpy_s(numericAfter, numeric, _TRUNCATE);
                if (const char* categories = g_ReduxSetLocale(LC_ALL, nullptr))
                    strncpy_s(allCategories, categories, _TRUNCATE);
            }
            Log(L"[LOCALE] Redux language=%d numericBefore=%hs numericAfter=%hs categories=%hs state=%hs\n",
                language,
                previousNumeric[0] ? previousNumeric : "<query-failed>",
                numericAfter[0] ? numericAfter : "<query-failed>",
                allCategories[0] ? allCategories : "<query-failed>",
                applied ? "applied" : "failed");
            return language;
        }

        // CanonicalizeTrnBytes is a whole-file transform (it decides the
        // encoding once and forces exactly one trailing LF), and this hook
        // applies it to a single fwrite payload. That is only correct because
        // the hooked writer (FUN_00786C80) raw-loads the whole existing TRN
        // into one buffer and emits it with exactly one
        // fwrite(buffer, 1, size, FILE*) between its fopen and fclose: the
        // disassembly of 0x00786E38-0x00786EF1 (GOG 8D71F56C, 2026-09-25)
        // shows loader call, fopen, this fwrite, a return check against the
        // size, fclose, free -- no loop, no second write. The patch entry's
        // identity text records the same proof, and the exact-hash build gate
        // in PrepareReduxCompatibilityGate is what keeps it true. A writer
        // that split a file across calls would get blank records or split
        // keys at the boundaries (trn_codec_tests pins that the codec is not
        // chunk-safe), so a build with a different writer needs the
        // accumulate-until-close design, not a copy of this hook.
        size_t __cdecl ReduxTrnCanonicalFwrite(
            const void* buffer, size_t elementSize, size_t elementCount, void* stream)
        {
            if (!g_ReduxFwrite || elementSize == 0 || elementCount == 0)
                return g_ReduxFwrite ? g_ReduxFwrite(buffer, elementSize, elementCount, stream) : 0;
            if (!buffer || elementCount > (std::numeric_limits<size_t>::max)() / elementSize)
                return g_ReduxFwrite(buffer, elementSize, elementCount, stream);

            try
            {
                const size_t byteCount = elementSize * elementCount;
                const auto* bytes = static_cast<const uint8_t*>(buffer);
                std::vector<uint8_t> input(bytes, bytes + byteCount);
                TrnCanonicalResult result = CanonicalizeTrnBytes(input);
                if (result.status != TrnCodecStatus::Ok)
                {
                    // Binary-mode raw preservation is the fail-closed behavior:
                    // unsupported Unicode is not silently reinterpreted or lost.
                    Log(L"[TRN] Producer serializer preserved raw input status=%hs bytes=%u\n",
                        TrnCodecStatusName(result.status), static_cast<unsigned>(byteCount));
                    return g_ReduxFwrite(buffer, elementSize, elementCount, stream);
                }

                const size_t written = g_ReduxFwrite(
                    result.serializedCrLf.data(), 1, result.serializedCrLf.size(), stream);
                Log(L"[TRN] Producer serializer encoding=%hs bytes=%u->%u state=%hs\n",
                    TrnSourceEncodingName(result.sourceEncoding),
                    static_cast<unsigned>(byteCount),
                    static_cast<unsigned>(result.serializedCrLf.size()),
                    written == result.serializedCrLf.size() ? "ok" : "short-write");
                return written == result.serializedCrLf.size() ? elementCount : 0;
            }
            catch (...)
            {
                Log(L"[TRN] Producer serializer exception; preserving raw bytes in binary mode\n");
                return g_ReduxFwrite(buffer, elementSize, elementCount, stream);
            }
        }

        std::vector<uint8_t> MakeCallPayload(uint32_t source, const void* destination, size_t length)
        {
            std::vector<uint8_t> payload(length, 0x90);
            payload[0] = 0xE8;
            const int32_t relative = static_cast<int32_t>(reinterpret_cast<uintptr_t>(destination)) -
                static_cast<int32_t>(source + 5);
            std::memcpy(payload.data() + 1, &relative, sizeof(relative));
            return payload;
        }

        void NoteBznCommaRepair(const char* kind, const char* line, double value)
        {
            const unsigned count = ++g_BznCommaRepairs;
            if (count <= 8)
            {
                Log(L"[BZN] Comma-decimal %hs line \"%.40hs\" read as %.9g (repair #%u)\n",
                    kind, line, value, count);
            }
            else if ((count & (count - 1)) == 0)
            {
                Log(L"[BZN] Comma-decimal repairs so far: %u\n", count);
            }
        }

        // The two hooks below replace the indirect "call [sscanf]" in
        // Redux's ASCII in(float*) 0x004CEB10 and in(double*) 0x004CEC20. Each
        // caller pushes (line, "%g" or "%lg", destination), cleans the stack
        // itself (add esp, 0Ch), and treats a return of 1 as success. When
        // that call runs, in_prep 0x004CE0B0 has put a NUL at the line's CR,
        // so "line" is exactly one value line. A line that is one
        // comma-decimal number (written by Redux's own fprintf("%g") under
        // setlocale(LC_ALL, "German"/"Spanish")) is parsed without the
        // locale. Every other line goes to the real MSVCR120 sscanf with the
        // original arguments, so stock behaviour is unchanged.
        int __cdecl ReduxBznFloatSscanf(const char* line, const char* format, float* destination)
        {
            double value = 0.0;
            if (destination && TryParseCommaDecimalLine(line, value))
            {
                *destination = static_cast<float>(value);
                NoteBznCommaRepair("float", line, value);
                return 1;
            }
            return g_ReduxSscanf ? g_ReduxSscanf(line, format, destination) : 0;
        }

        int __cdecl ReduxBznDoubleSscanf(const char* line, const char* format, double* destination)
        {
            double value = 0.0;
            if (destination && TryParseCommaDecimalLine(line, value))
            {
                *destination = value;
                NoteBznCommaRepair("double", line, value);
                return 1;
            }
            return g_ReduxSscanf ? g_ReduxSscanf(line, format, destination) : 0;
        }

        // Both reader sites or neither: a file read half one way and half
        // the other would be worse than stock.
        int ApplyBznCommaDecimalReaders(std::vector<HookEngine::PatchDef>& patches, HMODULE msvcr120)
        {
            static constexpr uint8_t kSscanfCallExpected[] = { 0xFF, 0x15, 0x0C, 0x95, 0x86, 0x00 };
            auto* floatPatch = FindPatch(patches, kBznFloatPatchName);
            auto* doublePatch = FindPatch(patches, kBznDoublePatchName);
            const bool ready =
                PatchHasExpectedBytes(floatPatch, kSscanfCallExpected, sizeof(kSscanfCallExpected)) &&
                PatchHasExpectedBytes(doublePatch, kSscanfCallExpected, sizeof(kSscanfCallExpected)) &&
                AddressBelongsToModule(reinterpret_cast<void*>(g_ReduxSscanf), msvcr120);
            if (!ready)
            {
                Log(L"[BZN] Comma-decimal reader not applied: unique signatures, bytes, or MSVCR120 ownership failed\n");
                return 0;
            }

            floatPatch->payload = MakeCallPayload(
                floatPatch->address, reinterpret_cast<void*>(ReduxBznFloatSscanf), 6);
            doublePatch->payload = MakeCallPayload(
                doublePatch->address, reinterpret_cast<void*>(ReduxBznDoubleSscanf), 6);

            if (!HookEngine::ApplyPatch(*floatPatch))
            {
                Log(L"[BZN] Comma-decimal reader not applied: float site write failed\n");
                return 0;
            }
            if (!HookEngine::ApplyPatch(*doublePatch))
            {
                const bool rolledBack = HookEngine::WriteMemory(
                    floatPatch->address, kSscanfCallExpected, sizeof(kSscanfCallExpected));
                Log(L"[BZN] Comma-decimal reader not applied: double site write failed; float rollback=%hs\n",
                    rolledBack ? "ok" : "failed");
                return 0;
            }

            g_BznApplied = true;
            Log(L"[BZN] Applied comma-decimal ASCII reader float=0x%08X double=0x%08X\n",
                floatPatch->address, doublePatch->address);
            return 2;
        }
    }

    bool ReduxCompatibilityPatchApplied(const char* name)
    {
        if (!name) return false;
        if (std::strcmp(name, kLocalePatchName) == 0) return g_LocaleApplied;
        if (std::strcmp(name, kBznFloatPatchName) == 0 || std::strcmp(name, kBznDoublePatchName) == 0)
            return g_BznApplied;
        if (std::strcmp(name, kTrnModePatchName) == 0 || std::strcmp(name, kTrnWritePatchName) == 0)
            return g_TrnApplied;
        return false;
    }

    bool IsReduxCompatibilityPatchName(const char* name)
    {
        return name && (std::strcmp(name, kLocalePatchName) == 0 ||
            std::strcmp(name, kTrnModePatchName) == 0 ||
            std::strcmp(name, kTrnWritePatchName) == 0 ||
            std::strcmp(name, kBznFloatPatchName) == 0 ||
            std::strcmp(name, kBznDoublePatchName) == 0);
    }

    ReduxCompatibilityGate PrepareReduxCompatibilityGate(bool steam)
    {
        ReduxCompatibilityGate gate;
        gate.steam = steam;
        // The sites below are RVAs of the reference build and the hash names
        // its exact files; on any other build neither can be right.
        if (!ReferenceBuild::LiteralAddressesApply("Redux compatibility (locale/TRN/BZN)"))
            return gate;
        HMODULE module = GetModuleHandleW(nullptr);
        gate.moduleBase = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(module));
        if (module)
        {
            const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
            if (dos->e_magic == IMAGE_DOS_SIGNATURE)
            {
                const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(
                    reinterpret_cast<const uint8_t*>(module) + dos->e_lfanew);
                if (nt->Signature == IMAGE_NT_SIGNATURE)
                    gate.imageSize = nt->OptionalHeader.SizeOfImage;
            }
        }

        wchar_t path[MAX_PATH] = {};
        const DWORD pathLength = GetModuleFileNameW(nullptr, path, MAX_PATH);
        if (pathLength > 0 && pathLength < MAX_PATH)
            TryHashStartupFile(path, gate.sha256, gate.fileSize);
        gate.supportedHash = !gate.sha256.empty() && ReferenceBuild::IsReferenceSha256(gate.sha256, steam);
        gate.settledBytes = gate.supportedHash &&
            WaitForSettledCompatibilityBytes(gate.moduleBase, steam);

        Log(L"[COMPAT] build=%hs sha256=%hs fileSize=%llu base=0x%08X imageSize=%u hashGate=%hs settledBytes=%hs\n",
            steam ? "Steam-2.2.301" : "GOG-2.2.301",
            gate.sha256.empty() ? "<unavailable>" : gate.sha256.c_str(),
            static_cast<unsigned long long>(gate.fileSize),
            gate.moduleBase,
            gate.imageSize,
            gate.supportedHash ? "pass" : "fail",
            gate.settledBytes ? "pass" : "fail");
        return gate;
    }

    int ApplyReduxCompatibilityPatches(
        std::vector<HookEngine::PatchDef>& patches,
        const ReduxCompatibilityGate& gate)
    {
        if (!gate.supportedHash || !gate.settledBytes)
        {
            Log(L"[COMPAT] Locale/TRN patches not applied: build gate failed closed\n");
            return 0;
        }

        auto* localePatch = FindPatch(patches, kLocalePatchName);
        auto* modePatch = FindPatch(patches, kTrnModePatchName);
        auto* writePatch = FindPatch(patches, kTrnWritePatchName);
        static constexpr uint8_t kLocaleExpected[] = { 0xE8, 0xBA, 0x50, 0x20, 0x00 };
        static constexpr uint8_t kModeExpected[] = { 0x68, 0x5C, 0x67, 0x87, 0x00 };
        static constexpr uint8_t kWriteExpected[] = { 0xFF, 0x15, 0x84, 0x94, 0x86, 0x00 };

        HMODULE msvcr120 = GetModuleHandleW(L"msvcr120.dll");
        auto* setLocaleIat = reinterpret_cast<SetLocaleFunction*>(gate.moduleBase + 0x00469544u);
        auto* fwriteIat = reinterpret_cast<ReduxFwrite*>(gate.moduleBase + 0x00469484u);
        g_ReduxSetLocale = setLocaleIat ? *setLocaleIat : nullptr;
        g_ReduxFwrite = fwriteIat ? *fwriteIat : nullptr;
        auto* sscanfIat = reinterpret_cast<ReduxSscanf*>(gate.moduleBase + 0x0046950Cu);
        g_ReduxSscanf = sscanfIat ? *sscanfIat : nullptr;

        int applied = 0;
        if (PatchHasExpectedBytes(localePatch, kLocaleExpected, sizeof(kLocaleExpected)))
        {
            g_OriginalLanguageInitializer = reinterpret_cast<LanguageInitializer>(
                HookEngine::ResolveRelCallTarget(localePatch->address));
            if (g_OriginalLanguageInitializer &&
                reinterpret_cast<uintptr_t>(g_OriginalLanguageInitializer) == gate.moduleBase + 0x0041DF00u &&
                AddressBelongsToModule(reinterpret_cast<void*>(g_ReduxSetLocale), msvcr120))
            {
                localePatch->payload = MakeCallPayload(
                    localePatch->address, reinterpret_cast<void*>(ReduxLanguageInitializerHook), 5);
                if (HookEngine::ApplyPatch(*localePatch))
                {
                    ++applied;
                    g_LocaleApplied = true;
                    Log(L"[LOCALE] Applied guarded post-language LC_NUMERIC=C call hook at 0x%08X\n",
                        localePatch->address);
                }
                else
                {
                    Log(L"[LOCALE] Not applied: expected bytes changed before write\n");
                }
            }
            else
            {
                Log(L"[LOCALE] Not applied: initializer or MSVCR120 ownership check failed\n");
            }
        }
        else
        {
            Log(L"[LOCALE] Not applied: unique signature/expected-byte check failed\n");
        }

        applied += ApplyBznCommaDecimalReaders(patches, msvcr120);

        const bool trnReady =
            PatchHasExpectedBytes(modePatch, kModeExpected, sizeof(kModeExpected)) &&
            PatchHasExpectedBytes(writePatch, kWriteExpected, sizeof(kWriteExpected)) &&
            AddressBelongsToModule(reinterpret_cast<void*>(g_ReduxFwrite), msvcr120);
        if (!trnReady)
        {
            Log(L"[TRN] Producer correction not applied: unique signatures, bytes, or MSVCR120 ownership failed\n");
            return applied;
        }

        modePatch->payload.assign(std::begin(kModeExpected), std::end(kModeExpected));
        const uint32_t binaryModeAddress = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_TrnBinaryMode));
        std::memcpy(modePatch->payload.data() + 1, &binaryModeAddress, sizeof(binaryModeAddress));
        writePatch->payload = MakeCallPayload(
            writePatch->address, reinterpret_cast<void*>(ReduxTrnCanonicalFwrite), 6);

        if (!HookEngine::ApplyPatch(*modePatch))
        {
            Log(L"[TRN] Producer correction not applied: binary-mode write failed\n");
            return applied;
        }
        if (!HookEngine::ApplyPatch(*writePatch))
        {
            const bool rolledBack = HookEngine::WriteMemory(
                modePatch->address, kModeExpected, sizeof(kModeExpected));
            Log(L"[TRN] Producer correction not applied: serializer hook failed; mode rollback=%hs\n",
                rolledBack ? "ok" : "failed");
            return applied;
        }

        applied += 2;
        g_TrnApplied = true;
        Log(L"[TRN] Applied guarded binary-mode/canonical serializer producer correction mode=0x%08X write=0x%08X\n",
            modePatch->address, writePatch->address);
        return applied;
    }
}
