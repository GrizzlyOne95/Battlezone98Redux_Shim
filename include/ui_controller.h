#pragma once

// Opt-in XInput controller navigation for shell, pause, lobby, and OpenShim
// native UI screens (#1229). Off by default ([Controls] ControllerUi = 0).

namespace BZROpenShim
{
    void InitializeUiController();
    void UiControllerRenderTick();
    void ShutdownUiController();
}
