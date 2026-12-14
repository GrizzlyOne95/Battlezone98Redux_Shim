#pragma once

// Opt-in XInput controller support (#1229): phase 1 navigates shell, pause,
// lobby, and OpenShim native UI screens; phase 2 drives the vehicle in
// mission. Both off by default ([General] ControllerUi = 0,
// ControllerMission = 0). #1476 adds vibration, look sensitivity and invert,
// layout presets with per-button overrides, and in-mission hint lines; each
// has its own [General] key and is off or neutral by default.

namespace BZROpenShim
{
    void InitializeUiController();
    void UiControllerRenderTick();
    void ShutdownUiController();
    // Mission run state reached (true) or left (false) RUN_STARTED. Game
    // thread. Only arms the once-per-mission hint lines.
    void UiControllerNotifyMissionRunStateChanged(bool started);
}
