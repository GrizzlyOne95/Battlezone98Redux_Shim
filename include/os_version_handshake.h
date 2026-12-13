#pragma once

// Multiplayer OpenShim version handshake (src/patches/os_version_handshake.cpp,
// decision logic in os_version_handshake_policy.h). Every OpenShim peer
// announces its build; all-OpenShim features may turn on only while every
// remote player in the session announced the same build as this one.

#include "os_version_handshake_policy.h"

#include <cstdint>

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
        // Remote players in the session as of the last Tick (0 outside a
        // network game); for the MP loading-screen diagnostics label.
        int PeerCount();
        // Host's co-op turbo mode broadcast ('TB' tag; global_turbo.cpp
        // applies it): 0..3 as sent by the host, or -1 when none received
        // in this session.
        int HostTurboMode();

        // Version hash of a companion DLL (Extra Utilities) that this machine
        // announces in the companion field of its 'OV' message; 0 (the
        // default) announces none. A change re-opens the resend window. Any
        // thread.
        void SetCompanionVersionHash(uint32_t hash);
        // Network game, a companion hash registered here, and every current
        // remote player announced that same companion hash (whatever its
        // OpenShim build). False when the handshake is not installed.
        bool AllPeersMatchCompanion();

        // Match-modifier state this machine announces (mp_match_modifiers.cpp)
        // in the trailing field of its 'OV' message. Until called, it announces
        // "not active". A change re-opens the resend window. Any thread.
        void SetLocalMatchMods(bool active, int scrapCenti, int damageCenti);

        struct MatchModsView
        {
            bool netGame = false;     // in a network game (as of the last Tick)
            uint32_t peerSetGen = 0;  // changes whenever a remote player joins or leaves
            ModsAgreement agreement;
        };
        // Game thread. Whether every remote player now in the session
        // announced this build with the match modifiers active and exactly
        // these values (os_version_handshake_policy.h EvaluateMods).
        MatchModsView QueryMatchMods(int scrapCenti, int damageCenti);
    }
}
