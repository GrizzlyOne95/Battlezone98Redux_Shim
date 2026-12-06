#pragma once

namespace BZROpenShim
{
    using ServicePodStricmpFn = int (__cdecl*)(const char*, const char*);

    // Installs the `servicepod` classLabel alias (combined Repair + Ammo pod).
    // Safe to call repeatedly.
    void InstallServicePodSupportIfPossible();

    // Called from PondClassLabelCompareHook on GameObjectClass::Find's
    // descriptor comparison. Returns true when ODF classLabel="servicepod"
    // matches the registered "repairkit" descriptor.
    bool MatchServicePodClassLabel(const char* registeredLabel,
                                   const char* odfLabel,
                                   ServicePodStricmpFn stricmpFn);
}
