#pragma once

// [WeaponClass] classLabel = "cloak": BzE's special item that is a Phantom VIR
// and a RED Field in one (Docs/CLOAK_CLASS.md, #1590).

namespace BZROpenShim
{
    // Installs the `cloak` weapon classLabel as an alias of the stock
    // imagerefract class. Safe to call repeatedly; no ini option (an ODF
    // without the label is untouched). Kill switch
    // OPENSHIM_DISABLE_CLOAK_CLASS=1.
    void InstallCloakClassIfPossible();
    bool IsCloakClassInstalled();

    // Mission-scoped network-game opt-in (SDK
    // OpenShimSetCloakClassNetworkEnabled). Without it, and without the
    // lifted gates, a cloak in a network game mounts but does nothing.
    // Returns false when asked to enable while the class is not installed.
    bool SetCloakClassNetworkEnabled(bool enabled);
    void ResetCloakClassNetwork();
}
