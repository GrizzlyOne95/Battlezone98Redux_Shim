#pragma once

// Skirmish build plans embedded in openshim.dll (skirmish_aip.rc), generated
// by tools/gen_skirmish_aips.py into resources/skirmish/.
#define IDR_OPENSHIM_SKIRMISH_AIP_AV 4611
#define IDR_OPENSHIM_SKIRMISH_AIP_SV 4612
#define IDR_OPENSHIM_SKIRMISH_AIP_CV 4613
#define IDR_OPENSHIM_SKIRMISH_AIP_BV 4614

#ifndef RC_INVOKED
struct SkirmishAipResource
{
    int id;
    const char* name;
};

inline constexpr SkirmishAipResource kSkirmishAipResources[] = {
    { IDR_OPENSHIM_SKIRMISH_AIP_AV, "skirm_av.aip" },
    { IDR_OPENSHIM_SKIRMISH_AIP_SV, "skirm_sv.aip" },
    { IDR_OPENSHIM_SKIRMISH_AIP_CV, "skirm_cv.aip" },
    { IDR_OPENSHIM_SKIRMISH_AIP_BV, "skirm_bv.aip" },
};
#endif
