// global_cr_assets_policy_tests.cpp
// Host unit tests for GlobalCrAssetsPolicy (Option B VFS allowlist and MP gate).

#include "global_cr_assets_policy.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    int g_Failures = 0;

    void Check(bool cond, const char* msg)
    {
        if (!cond)
        {
            std::fprintf(stderr, "FAIL: %s\n", msg);
            ++g_Failures;
        }
    }
}

int main()
{
    using namespace BZROpenShim::GlobalCrAssetsPolicy;

    // Option B VFS allowlist: model/rig/collision geometry + audio/ACT.
    Check(IsAllowedVfsFilename("abbarr.vdf"), ".vdf allowed");
    Check(IsAllowedVfsFilename("abhang.sdf"), ".sdf allowed");
    Check(IsAllowedVfsFilename("avtank.geo"), ".geo allowed");
    Check(IsAllowedVfsFilename("a_turbo.wav"), ".wav allowed");
    Check(IsAllowedVfsFilename("palette.act"), ".act allowed");
    Check(IsAllowedVfsFilename("AVTANK.VDF"), "case-insensitive .VDF allowed");
    Check(IsAllowedVfsFilename("AbHang.SdF"), "mixed-case .SdF allowed");

    // Fixed 16-byte buffer with embedded trailing NULs.
    {
        char buf[16] = {};
        buf[0] = 'a'; buf[1] = 'v'; buf[2] = 't'; buf[3] = 'a';
        buf[4] = 'n'; buf[5] = 'k'; buf[6] = '.'; buf[7] = 'v';
        buf[8] = 'd'; buf[9] = 'f';
        Check(IsAllowedVfsFilename(std::string_view(buf, sizeof(buf))),
              "16-byte NUL-padded .vdf buffer allowed");
    }

    // Disallowed: ODFs, missions, terrains, scripts, text, INIs, Ogre files, empty/bare extensions.
    Check(!IsAllowedVfsFilename("avtank.odf"), ".odf rejected");
    Check(!IsAllowedVfsFilename("misn15.bzn"), ".bzn rejected");
    Check(!IsAllowedVfsFilename("bdmisn01.trn"), ".trn rejected");
    Check(!IsAllowedVfsFilename("bdmisn01.hg2"), ".hg2 rejected");
    Check(!IsAllowedVfsFilename("bdmisn01.mat"), ".mat rejected");
    Check(!IsAllowedVfsFilename("bdmisn01.lgt"), ".lgt rejected");
    Check(!IsAllowedVfsFilename("bd01.lua"), ".lua rejected");
    Check(!IsAllowedVfsFilename("bd01001.txt"), ".txt rejected");
    Check(!IsAllowedVfsFilename("crmoon.des"), ".des rejected");
    Check(!IsAllowedVfsFilename("crcampgn.ini"), ".ini rejected");
    Check(!IsAllowedVfsFilename("misn01.aip"), ".aip rejected");

    Check(IsSkirmishScriptVfsFilename("multst01.lua"), "skirmish stub allowed");
    Check(IsSkirmishScriptVfsFilename("MULTST35.LUA"), "skirmish stub case-insensitive");
    Check(IsSkirmishScriptVfsFilename("crreqfix.lua"), "crreqfix allowed for skirmish");
    {
        char buf[16] = {};
        std::memcpy(buf, "multst24.lua", 12);
        Check(IsSkirmishScriptVfsFilename(std::string_view(buf, sizeof(buf))), "NUL-padded stub allowed");
    }
    Check(!IsSkirmishScriptVfsFilename("multst1.lua"), "one-digit stub rejected");
    Check(!IsSkirmishScriptVfsFilename("multstab.lua"), "non-digit stub rejected");
    Check(!IsSkirmishScriptVfsFilename("multst01.bzn"), "strategy BZN rejected");
    Check(!IsSkirmishScriptVfsFilename("aicore.lua"), "aiCore not mounted (crreqfix loads it from disk)");
    Check(!IsSkirmishScriptVfsFilename("misn05cr.lua"), "CR mission script rejected");
    Check(ShouldInjectSkirmishScripts(true, true, false), "skirmish scripts in a single-player build");
    Check(!ShouldInjectSkirmishScripts(true, true, true), "never in a multiplayer build");
    Check(!ShouldInjectSkirmishScripts(true, false, false), "not without CR");
    Check(!ShouldInjectSkirmishScripts(false, true, false), "not with skirmish off");
    Check(!IsAllowedVfsFilename("info.inf"), ".inf rejected");
    Check(!IsAllowedVfsFilename("abbarr.mesh"), ".mesh rejected from VFS (served by Ogre)");
    Check(!IsAllowedVfsFilename("abbarr.material"), ".material rejected from VFS");
    Check(!IsAllowedVfsFilename("abbarr_d.dds"), ".dds rejected from VFS");
    Check(!IsAllowedVfsFilename(""), "empty string rejected");
    Check(!IsAllowedVfsFilename(".vdf"), "bare extension without stem rejected");
    Check(!IsAllowedVfsFilename("cr_demo_misn0231"), "16-char truncated name without ext rejected");

    // Overlay priority must sit strictly between stock (-1) and mission folder (10).
    Check(kOverlayPriority > -1 && kOverlayPriority < 10,
          "overlay priority strictly between stock (-1) and mission (10)");

    // Build injection policy: off by default, SP allowed when on + CR present,
    // MP stands down completely unless MpGateLiftActive is true.
    Check(!ShouldInjectForBuild(false, true, false, false), "off in SP when disabled");
    Check(!ShouldInjectForBuild(true, false, false, false), "off in SP when CR missing");
    Check(ShouldInjectForBuild(true, true, false, false), "on in SP when enabled + CR present");
    Check(!ShouldInjectForBuild(true, true, true, false), "off in MP without gate lift");
    Check(ShouldInjectForBuild(true, true, true, true), "on in MP when MpGateLiftActive");
    Check(!ShouldInjectForBuild(false, true, true, true), "off in MP when setting disabled even if gate lifted");
    Check(!ShouldInjectForBuild(true, false, true, true), "off in MP when CR missing even if gate lifted");

    // #1611: re-recognise OpenShim's own CR injection on a repeat rebuild.
    {
        const std::vector<std::string> list = {"mods\\819834262", "skirmish_aip", "CR\\3686673790"};
        const auto fp = FingerprintSources(list);
        Check(FindSourceIndex(list, "cr\\3686673790") == 3, "CR found case-insensitively at slot+1");
        Check(FindSourceIndex(list, "other") == -1, "absent CR gives no index");
        Check(ResolveOwnInjectedCrIndex(list, "cr\\3686673790", fp) == 3, "unchanged list -> filter at remembered index");
        auto grown = list;
        grown.push_back("extra");
        Check(ResolveOwnInjectedCrIndex(grown, "cr\\3686673790", fp) == -1, "longer list -> unfiltered");
        auto swapped = list;
        swapped[0] = "mods\\other";
        Check(ResolveOwnInjectedCrIndex(swapped, "cr\\3686673790", fp) == -1, "changed path -> unfiltered");
        const std::vector<std::string> noCr = {"a", "b"};
        Check(ResolveOwnInjectedCrIndex(noCr, "cr\\3686673790", FingerprintSources(noCr)) == -1, "CR not in list -> no index");
        Check(ResolveOwnInjectedCrIndex(list, "cr\\3686673790", SourceListFingerprint{}) == -1, "nothing remembered -> unfiltered");
    }

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "%d failure(s)\n", g_Failures);
        return EXIT_FAILURE;
    }
    std::printf("global_cr_assets_policy_tests: PASS\n");
    return EXIT_SUCCESS;
}
