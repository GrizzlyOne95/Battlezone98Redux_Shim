#pragma once

namespace BZROpenShim
{
    // Mark for one Player Status row ([Network] LobbyOpenShimMarkers): '*'
    // when that player published this build, '~' another OpenShim build, ' '
    // otherwise or when the feature is off. Also publishes the local
    // player's (and, as host, the lobby's) marker when it is missing.
    // UI thread only; `user` is the row's cUser.
    char LobbyOpenShimRowMark(const void* user);

    // True when [Network] LobbyOpenShimMarkers is on (read once, on first use).
    bool LobbyOpenShimMarkersEnabled();
}
