#pragma once

#include <cstdint>

// classLabel = "techbuilding" (issue #1102): a plain Building that, while the
// team owns a live (and, with requirePower, powered) one, satisfies
// [GameObjectClass] requireName prerequisites, swaps produced units
// (upgradeFrom/upgradeTo) and trickles pilots (pilotRate/pilotInterval).
// Modder reference: Docs/TECHBUILDING.md. Code: src/patches/techbuilding.cpp.

namespace BZROpenShim
{
    using TechBuildingStricmpFn = int (__cdecl*)(const char*, const char*);

    // Installs the techbuilding hooks. Safe to call repeatedly.
    void InstallTechBuildingSupportIfPossible();

    // Called from PondClassLabelCompareHook on GameObjectClass::Find's
    // descriptor comparison. Returns true when ODF classLabel="techbuilding"
    // matches the registered "i76building" descriptor, and marks the next
    // BuildingClass::BuildClass as a techbuilding.
    bool MatchTechBuildingClassLabel(const char* registeredLabel,
                                     const char* odfLabel,
                                     TechBuildingStricmpFn stricmpFn);

    // PondBuildingBuildClassHook: take (and clear) the mark before the stock
    // BuildClass runs, then report the built class.
    bool ConsumeTechBuildingBuildPending();
    void OnTechBuildingClassBuilt(void* objectClass, uint32_t odfNameLo, uint32_t odfNameHi);

    // Last step of the Producer/Recycler/Factory and ConstructionRig
    // UpdateModeList hooks: greys build entries whose prerequisites the
    // producer's team does not meet.
    void TechBuildingAfterUpdateModeList(void* producer);

    // Producer::StartBuild gate (shared detour, producer_start_build_hook.cpp):
    // true when the order must be refused for unmet prerequisites.
    bool TechBuildingRejectsStartBuild(void* producer, void* buildClass);
    // After stock StartBuild: a started build ends any pending script order on
    // that producer (its one-time prerequisite bypass is spent).
    void TechBuildingOnStartBuildResult(void* producer, unsigned result);

    // Mission lifecycle: drops per-mission state and the network opt-in.
    void ResetTechBuildings();

    // Network-game mission opt-in (SDK OpenShimSetTechBuildingNetworkEnabled).
    // Single player always runs the feature; the classLabel is the opt-in.
    bool SetTechBuildingNetworkEnabled(bool enabled);
}
