#pragma once

namespace BZROpenShim
{
    // Mouse wheel scrolls the hovered shell list (Instant Action, custom
    // campaign and other cUI_Selectlist lists); src/patches/selectlist_wheel.cpp.
    // On by default:
    //
    //   [General]
    //   MissionListWheelScroll = 1
    //
    // OPENSHIM_DISABLE_MISSION_LIST_WHEEL_SCROLL=1 turns it off.
    void InitializeSelectlistWheel();
}
