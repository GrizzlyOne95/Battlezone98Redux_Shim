#pragma once

// Opt-in XInput controller support (#1229): phase 1 navigates shell, pause,
// lobby, and OpenShim native UI screens; phase 2 drives the vehicle in
// mission. Both off by default ([General] ControllerUi = 0,
// ControllerMission = 0).

namespace BZROpenShim
{
    void InitializeUiController();
    void UiControllerRenderTick();
    void ShutdownUiController();
}
