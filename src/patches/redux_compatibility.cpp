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
        // Bound by PrepareReduxCompatibilityGate (engine_addresses rows).
        uint32_t g_LanguageInitializerRow = 0;
        uint32_t g_SetLocaleIatRow = 0;

        bool BytesEqual(uint32_t address, const uint8_t* expected, size_t size)
        {
            std::vector<uint8_t> current(size);
            return HookEngine::ReadMemory(address, current.data(), current.size()) &&
                std::memcmp(current.data(), expected, size) == 0;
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

        // The live bytes must still equal the patch's own expected_original
        // (the pattern-located site, already settled past SteamStub).
        bool PatchHasLiveBytes(const HookEngine::PatchDef* patch, size_t size)
        {
            return patch && patch->verified && patch->address != 0 &&
                patch->expected_original.size() == size &&
                BytesEqual(patch->address, patch->expected_original.data(), size);
        }

        bool ReadU32At(uint32_t address, uint32_t& value)
        {
            return HookEngine::ReadMemory(address, &value, sizeof(value));
        }

        // A site that is exactly "call [IAT slot]" (FF 15 disp32): the IAT
        // slot address, or 0 when the site has another shape.
        uint32_t CallThroughIatSlot(const HookEngine::PatchDef* patch)
        {
            if (!PatchHasLiveBytes(patch, 6) ||
                patch->expected_original[0] != 0xFF || patch->expected_original[1] != 0x15)
                return 0;
            uint32_t slot = 0;
            std::memcpy(&slot, patch->expected_original.data() + 2, sizeof(slot));
            return slot;
        }

        template <typename T>
        T ReadIatTarget(uint32_t slot)
        {
            uint32_t target = 0;
            return slot && ReadU32At(slot, target) ? reinterpret_cast<T>(static_cast<uintptr_t>(target)) : nullptr;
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
        // identity text records the same proof, and the byte patterns of the
        // two TRN patch entries are what keep it true. A writer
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
            auto* floatPatch = FindPatch(patches, kBznFloatPatchName);
            auto* doublePatch = FindPatch(patches, kBznDoublePatchName);
            const uint32_t floatSlot = CallThroughIatSlot(floatPatch);
            const uint32_t doubleSlot = CallThroughIatSlot(doublePatch);
            g_ReduxSscanf = floatSlot && floatSlot == doubleSlot
                ? ReadIatTarget<ReduxSscanf>(floatSlot) : nullptr;
            const bool ready = g_ReduxSscanf &&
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
                    floatPatch->address, floatPatch->expected_original.data(),
                    floatPatch->expected_original.size());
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
        // The patch sites are pattern-located and re-verified in Apply; only
        // the language initializer and the setlocale IAT slot are fixed rows.
        const HookEngine::EngineRow rows[] = {
            { "ReduxLanguageInitializer", &g_LanguageInitializerRow },
            { "CrtSetLocaleIat", &g_SetLocaleIatRow },
        };
        gate.bound = HookEngine::BindEngineRows("Redux compatibility (locale/TRN/BZN)", rows);
        Log(L"[COMPAT] build=%hs languageInitializer=0x%08X setLocaleIat=0x%08X rows=%hs\n",
            steam ? "Steam" : "GOG",
            g_LanguageInitializerRow, g_SetLocaleIatRow,
            gate.bound ? "bound" : "failed");
        return gate;
    }

    int ApplyReduxCompatibilityPatches(
        std::vector<HookEngine::PatchDef>& patches,
        const ReduxCompatibilityGate& gate)
    {
        // Only the locale hook needs the two rows; the BZN and TRN groups are
        // proven by their own pattern-located sites and IAT slots.
        auto* localePatch = FindPatch(patches, kLocalePatchName);
        auto* modePatch = FindPatch(patches, kTrnModePatchName);
        auto* writePatch = FindPatch(patches, kTrnWritePatchName);

        HMODULE msvcr120 = GetModuleHandleW(L"msvcr120.dll");
        g_ReduxSetLocale = ReadIatTarget<SetLocaleFunction>(g_SetLocaleIatRow);
        g_ReduxFwrite = nullptr;

        int applied = 0;
        if (!gate.bound)
        {
            Log(L"[LOCALE] Not applied: engine rows failed closed\n");
        }
        else if (PatchHasLiveBytes(localePatch, 5) && localePatch->expected_original[0] == 0xE8)
        {
            g_OriginalLanguageInitializer = reinterpret_cast<LanguageInitializer>(
                HookEngine::ResolveRelCallTarget(localePatch->address));
            if (g_OriginalLanguageInitializer &&
                reinterpret_cast<uintptr_t>(g_OriginalLanguageInitializer) == g_LanguageInitializerRow &&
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

        // Mode site: push imm32 where imm32 points at the string "w".
        bool modeShape = false;
        uint32_t modeString = 0;
        if (PatchHasLiveBytes(modePatch, 5) && modePatch->expected_original[0] == 0x68)
        {
            std::memcpy(&modeString, modePatch->expected_original.data() + 1, sizeof(modeString));
            static constexpr char kWriteText[2] = { 'w', '\0' };
            char text[2] = {};
            modeShape = HookEngine::ReadMemory(modeString, text, sizeof(text)) &&
                std::memcmp(text, kWriteText, sizeof(text)) == 0;
        }
        g_ReduxFwrite = ReadIatTarget<ReduxFwrite>(CallThroughIatSlot(writePatch));
        const bool trnReady = modeShape && g_ReduxFwrite &&
            AddressBelongsToModule(reinterpret_cast<void*>(g_ReduxFwrite), msvcr120);
        if (!trnReady)
        {
            Log(L"[TRN] Producer correction not applied: unique signatures, bytes, or MSVCR120 ownership failed\n");
            return applied;
        }

        modePatch->payload = modePatch->expected_original;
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
                modePatch->address, modePatch->expected_original.data(),
                modePatch->expected_original.size());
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
