#pragma once

#include <cstdint>

namespace BZROpenShim
{
    using ConvoyStricmpFn = int (__cdecl*)(const char*, const char*);

    // Installs the `convoy` classLabel alias (pure utility transport unit on
    // HoverCraftClass with no tug pickup/drop AI or UI: command menu exposes
    // only Follow Me, Go To Nav, and Pick Me Up). Safe to call repeatedly.
    void InstallConvoyClassIfPossible();

    // Called from PondClassLabelCompareHook on GameObjectClass::Find's
    // descriptor comparison. Returns true when ODF classLabel="convoy" matches
    // the registered "hover" descriptor.
    bool MatchConvoyClassLabel(const char* registeredLabel,
                               const char* odfLabel,
                               ConvoyStricmpFn stricmpFn);

    // Called from tracked_vehicle_class.cpp's HoverCraftClass::BuildClass and
    // HoverCraftClass::Build detours.
    bool TakeConvoyBuildPending();
    void ConfigureConvoyClass(void* objectClass, uint32_t odfNameLo, uint32_t odfNameHi);
    void OnConvoyObjectBuilt(void* objectClass, void* object);
}
