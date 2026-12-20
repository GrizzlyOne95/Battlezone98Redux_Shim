#pragma once
// [Graphics] CraftLights (issue #1592, Docs/CRAFT_MATERIAL_OWNER.md): a craft
// with nobody in it shows its running lights off. Display only, off by
// default, DX11 Enhanced, single player. The rule is
// include/craft_lights_policy.h; the materials are the craft material
// owner's (CraftMaterials::SetLightsOff).
//
// Render thread. The owner's frame driver (sp_player_paint.cpp) calls these.
#include <cstdint>

namespace BZROpenShim::CraftLights
{
    // Mission start: reads the option.
    void OnMissionStart();

    // True while the option is on and nothing failed.
    bool Active();

    // Every frame, before CraftMaterials::Settle(). `playerHandle` is the
    // local player's own object; it never goes dark.
    void Frame(uint32_t playerHandle);

    // Mission end or world gone: forgets which craft are dark. The owner
    // gives the materials back.
    void Forget();
}
