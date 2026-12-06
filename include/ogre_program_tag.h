// ogre_program_tag.h
//
// SPDX-License-Identifier: MIT
//
// Names for the Ogre GPU programs OpenShim generates (LaserSight, RTS
// markers and ghost, DX11 Enhanced refraction). Ogre's microcode cache
// (ogre_shader_cache.cpp) is keyed by program name, and its fingerprint covers
// only the mod's shader files, not these generated ones: a program that keeps
// its name keeps its old bytecode after its shader text changes. Each name
// therefore carries an FNV-1a hash of the shader text it compiles.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace BZROpenShim
{
    // 8 lowercase hex digits of the 32-bit FNV-1a hash of the text.
    inline std::string OgreProgramTag(std::string_view shaderText)
    {
        std::uint32_t hash = 2166136261u;
        for (const unsigned char c : shaderText)
            hash = (hash ^ c) * 16777619u;
        static const char kHex[] = "0123456789abcdef";
        char text[8] = {};
        for (int i = 7; i >= 0; --i, hash >>= 4)
            text[i] = kHex[hash & 0xFu];
        return std::string(text, 8);
    }

    // "<base>_<tag>": the program name to declare and reference.
    inline std::string OgreProgramName(std::string_view base, std::string_view shaderText)
    {
        return std::string(base) + "_" + OgreProgramTag(shaderText);
    }
}
