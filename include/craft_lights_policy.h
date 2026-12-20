#pragma once
// Pure rule for [Graphics] CraftLights (src/patches/craft_lights.cpp, issue
// #1592): which craft show their running lights off. No engine or Windows
// calls (tests/craft_lights_policy_tests.cpp).
//
// A craft with nobody in it goes dark; a piloted one keeps its own material.
// "Nobody in it" is decided by what stock Tug::GetCommand decides by (GOG
// 2.2.301 0x005ED0B0, see tug_pickup_policy.h): the class category is one of
// the two craft categories and the object has no AI process
// ([obj+0xFC] == 0). The player's own craft is never empty, whatever that
// field holds.
//
// Display only. Single player only for now: whether an empty or occupied
// glow tells a network player something they could not already see is not
// checked yet, so a network game shows nothing.
#include <cstdint>
#include <string_view>

#include "tug_pickup_policy.h"

namespace BZROpenShim::CraftLightsPolicy
{
    // The owner's lights key for a craft with nobody in it
    // (craft_material_owner_policy.h, segment "li.empty").
    inline constexpr const char* kLightsEmpty = "empty";

    // The arena is walked this often (frames), and a craft has to be seen
    // empty on two walks in a row before it goes dark: a craft just built has
    // no pilot process for a moment.
    inline constexpr uint32_t kScanIntervalFrames = 15;

    struct Query
    {
        bool optionOn = false;      // [Graphics] CraftLights
        bool singlePlayer = false;  // IsSinglePlayerSession()
        bool readOk = false;        // every field below was read without a fault
        uint32_t classSig = 0;      // class +0x14
        int classCategory = 0;      // class +0x1C
        bool hasAiProcess = true;   // object +0xFC != 0: piloted
        bool isUser = true;         // the local player's own object
    };

    // True when the craft shows its lights off.
    inline bool ShowsEmpty(const Query& q)
    {
        if (!q.optionOn || !q.singlePlayer || !q.readOk)
            return false;
        if (q.isUser || q.hasAiProcess)
            return false;
        if (q.classSig == TugPickupPolicy::kSigPerson)
            return false;
        return q.classCategory == TugPickupPolicy::kCraftCategoryA ||
               q.classCategory == TugPickupPolicy::kCraftCategoryB;
    }

    // The lights are the emissive map of the DX11 Enhanced passes and of the
    // glow pass. Stock and Retro (og-*) and the plain schemes are left alone.
    inline bool IsLightsScheme(std::string_view scheme)
    {
        return scheme.substr(0, 3) == "en-" || scheme == "glow";
    }
}
