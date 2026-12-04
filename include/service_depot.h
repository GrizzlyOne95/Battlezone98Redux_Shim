#pragma once

namespace BZROpenShim
{
    using ServiceDepotStricmpFn = int (__cdecl*)(const char*, const char*);

    // Installs the `servicedepot` classLabel alias (combined Hangar + Supply
    // Depot) and the multi-unit servicing hooks for stock RepairDepot,
    // SupplyDepot, and ServiceDepot buildings. Safe to call repeatedly.
    void InstallServiceDepotSupportIfPossible();

    // Called from PondClassLabelCompareHook on GameObjectClass::Find's
    // descriptor comparison. Returns true when ODF classLabel="servicedepot"
    // matches the registered "repairdepot" descriptor.
    bool MatchServiceDepotClassLabel(const char* registeredLabel,
                                     const char* odfLabel,
                                     ServiceDepotStricmpFn stricmpFn);

    // Feature-config lifecycle hooks for [SinglePlayer] DepotMultiUnitService.
    void RefreshDepotMultiUnitServiceState();
    void ResetDepotMultiUnitService();

    // Multiplayer mission opt-in (EXU / SDK). Ignored in single player where
    // the player's INI setting owns multi-unit servicing.
    bool SetDepotMultiUnitServiceNetworkEnabled(bool enabled);
}
