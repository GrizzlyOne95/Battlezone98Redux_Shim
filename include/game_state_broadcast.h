#pragma once

namespace BZROpenShim
{
    // Opt-in, read-only snapshots of the live GameObject arena sent to a
    // configured spectator-site WebSocket receiver.
    void TickGameStateBroadcast() noexcept;
    void ShutdownGameStateBroadcast() noexcept;
}
