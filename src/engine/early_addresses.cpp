// early_addresses.cpp
// BZR Open Shim - the Windows half of early_addresses.h.
#include "early_addresses.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include "reference_build.h"

#include <cstdio>
#include <cwchar>

namespace BZROpenShim::EarlyAddresses
{
    namespace
    {
        // No folder creation, no migration, no logging: callers run under the
        // loader lock (unlike Layout::OpenShimIniPath / PatchesJsonPath).
        bool IniPath(wchar_t* out, size_t capacity)
        {
            wchar_t exe[MAX_PATH] = {};
            const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
            if (length == 0 || length >= MAX_PATH)
                return false;
            wchar_t* slash = std::wcsrchr(exe, L'\\');
            if (!slash)
                return false;
            *(slash + 1) = L'\0';
            return _snwprintf_s(out, capacity, _TRUNCATE, L"%lsopenshim\\early_addresses.ini", exe) > 0;
        }

        // Plain function with no C++ objects, so __try is legal here.
        bool BytesMatchAt(const uint16_t* pattern, size_t length, uintptr_t address)
        {
            __try
            {
                const auto* actual = reinterpret_cast<const uint8_t*>(address);
                for (size_t i = 0; i < length; ++i)
                    if (pattern[i] != kWildcard && pattern[i] != actual[i])
                        return false;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }
    }

    bool Lookup(const char* name, Entry& out)
    {
        if (!name || !*name)
            return false;

        wchar_t path[MAX_PATH + 32] = {};
        if (!IniPath(path, sizeof(path) / sizeof(path[0])))
            return false;

        wchar_t section[16] = {};
        _snwprintf_s(section, _TRUNCATE, L"0x%08X",
                     static_cast<unsigned>(ReferenceBuild::RunningExeStamp()));

        wchar_t key[96] = {};
        size_t length = 0;
        for (; name[length]; ++length)
        {
            if (length + 1 >= sizeof(key) / sizeof(key[0]) || static_cast<unsigned char>(name[length]) > 0x7F)
                return false;
            key[length] = static_cast<wchar_t>(name[length]);
        }

        wchar_t wide[256] = {};
        const DWORD got = GetPrivateProfileStringW(section, key, L"", wide,
                                                   static_cast<DWORD>(sizeof(wide) / sizeof(wide[0])), path);
        if (got == 0 || got + 1 >= sizeof(wide) / sizeof(wide[0]))
            return false;

        char narrow[256] = {};
        for (DWORD i = 0; i < got; ++i)
        {
            if (wide[i] > 0x7F)
                return false;
            narrow[i] = static_cast<char>(wide[i]);
        }

        Entry parsed;
        if (!ParseValue(narrow, parsed))
            return false;
        out = std::move(parsed);
        return true;
    }

    bool MatchesAt(const Entry& entry)
    {
        if (entry.pattern.empty())
            return false;
        return BytesMatchAt(entry.pattern.data(), entry.pattern.size(), entry.address);
    }
}
