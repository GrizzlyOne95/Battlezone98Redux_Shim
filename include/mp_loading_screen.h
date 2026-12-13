#pragma once

// MP loading screen layout (coop test 2026-12-12, #11): in network games
// the stock status text ("Running" / "Connecting: n of m", top-centre) and
// countdown (bottom-centre) move into the frame corners, and a diagnostics
// label (timeout remaining, peers connected, phase) sits bottom-left.
// Display only; single-player loading screens are untouched.

namespace BZROpenShim
{
    namespace MpLoadingScreen
    {
        // Detours the cUI_Loading ctor (engine row LoadingScreenCtor).
        // Fail-closed: a resolve/guard failure installs nothing.
        void InstallMpLoadingScreenIfPossible();

        // Called from the version-handshake Tick (game thread, throttled
        // there): refreshes the diagnostics label while the loading
        // screen this module dressed is still the live screen.
        void Tick();
    }
}
