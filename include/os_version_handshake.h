#pragma once

// Multiplayer OpenShim version handshake (src/patches/os_version_handshake.cpp,
// decision logic in os_version_handshake_policy.h). Every OpenShim peer
// announces its build; all-OpenShim features may turn on only while every
// remote player in the session announced the same build as this one.

namespace BZROpenShim
{
    namespace OsVersionHandshake
    {
        // Registers the 'O','V' Net::Receive handler. Fail-closed: when an
        // address does not resolve nothing is sent and every query is false.
        void InstallOsVersionHandshakeIfPossible();

        // Game thread, once per rendered frame; internally throttled.
        void Tick();

        // Snapshots from the last Tick; safe from any thread.
        // Network game and every current remote player announced our version.
        bool AllPeersMatchOpenShim();
        // AllPeersMatchOpenShim() and the host lifts gates: the host's own
        // [Multiplayer] LiftGatesWhenAllOpenShim, or on a client the host's
        // announced flag.
        bool MpGateLiftActive();
        // This machine hosts the current network game.
        bool LocalIsSessionHost();
    }
}
