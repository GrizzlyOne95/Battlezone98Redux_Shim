// act_roughness_define.h
// BZR Open Shim - [DX11Enhanced] ActRoughness compile-time define
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// The Enhanced base shader reads baked per-texel roughness from the alpha of
// a mod's ACT map only when OSE_ACT_ROUGHNESS=1 is defined. The ini key adds
// that macro to a D3DCompile call (d3d_compile_cache.cpp) when the source
// mentions it, so every other shader compiles with the caller's defines
// untouched, and a program that already sets it keeps its own value.
// Engine-independent so it can be unit-tested: Macro is D3D_SHADER_MACRO
// (any struct with const char* Name and Definition, list ended by a null Name).
#pragma once

#include <cstddef>
#include <cstring>
#include <vector>

namespace BZROpenShim
{
    namespace ActRoughnessDefine
    {
        constexpr char kMacroName[] = "OSE_ACT_ROUGHNESS";
        constexpr char kMacroValue[] = "1";

        inline bool SourceMentionsMacro(const void* source, size_t size)
        {
            if (!source)
                return false;
            const char* text = static_cast<const char*>(source);
            const size_t needle = sizeof(kMacroName) - 1;
            for (size_t i = 0; i + needle <= size; ++i)
            {
                if (text[i] == kMacroName[0] && std::memcmp(text + i, kMacroName, needle) == 0)
                    return true;
            }
            return false;
        }

        // Returns the define list to compile with: `defines` itself when the
        // source never mentions the macro or the caller already defines it,
        // else a copy in `storage` with OSE_ACT_ROUGHNESS=1 appended.
        template <typename Macro>
        const Macro* WithMacro(const Macro* defines, const void* source, size_t size,
                               std::vector<Macro>& storage)
        {
            if (!SourceMentionsMacro(source, size))
                return defines;
            storage.clear();
            for (const Macro* m = defines; m && m->Name; ++m)
            {
                if (std::strcmp(m->Name, kMacroName) == 0)
                    return defines;
                storage.push_back(*m);
            }
            Macro added{};
            added.Name = kMacroName;
            added.Definition = kMacroValue;
            storage.push_back(added);
            storage.push_back(Macro{});
            return storage.data();
        }
    }
}
