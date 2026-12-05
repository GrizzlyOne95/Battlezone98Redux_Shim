// reference_build_tests.cpp
// Host-side checks for the one "may literal-address code run" query
// (reference_build.h), across the three builds an exe can be: the base build
// patches.json describes, a build one of its overlays describes, and a build
// it does not know. patches.json features follow the overlay; code built on
// literal addresses or the exe's SHA-256 runs on the base build only.
#include "build_overlay.h"
#include "reference_build.h"

#include <fstream>
#include <iterator>
#include <string>

#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim;

namespace
{
    constexpr uint32_t kOverlayStamp = 0x60000000u;
    constexpr uint32_t kUnknownStamp = 0x12345678u;

    const char* kDoc = R"({
      "build": { "label": "2.2.301", "time_date_stamps": ["0x58D9D6CC"] },
      "engine_addresses": [ { "name": "Fn", "address": "0x00403000", "expected": "55 8B EC" } ],
      "build_overlays": [
        { "build": { "label": "2.2.302", "time_date_stamps": ["0x60000000"] },
          "entries": { "engine_addresses/Fn": { "address": "0x00403100" } } }
      ]
    })";

    BuildOverlay::Match MatchFor(uint32_t stamp)
    {
        auto doc = nlohmann::json::parse(kDoc);
        return BuildOverlay::Apply(doc, stamp).match;
    }

    void BaseBuildRunsLiteralCode()
    {
        Check(MatchFor(ReferenceBuild::kLinkStamp) == BuildOverlay::Match::Base,
              "the reference stamp is the base build");
        Check(ReferenceBuild::LiteralAddressesApply(ReferenceBuild::kLinkStamp),
              "literal-address code runs on the base build");
    }

    void OverlayBuildStandsLiteralCodeDown()
    {
        Check(MatchFor(kOverlayStamp) == BuildOverlay::Match::Overlay,
              "an overlay-listed stamp selects the overlay");
        Check(!ReferenceBuild::LiteralAddressesApply(kOverlayStamp),
              "literal-address code stands down on an overlay build");
    }

    void UnknownBuildStandsLiteralCodeDown()
    {
        Check(MatchFor(kUnknownStamp) == BuildOverlay::Match::Unknown,
              "an unlisted stamp is unknown");
        Check(!ReferenceBuild::LiteralAddressesApply(kUnknownStamp),
              "literal-address code stands down on an unknown build");
        Check(!ReferenceBuild::LiteralAddressesApply(0u),
              "an unreadable exe header (stamp 0) stands down");
    }

    void ShaIdentityIsOneDefinition()
    {
        Check(ReferenceBuild::IsReferenceSha256(ReferenceBuild::kGogSha256, false), "GOG hash matches GOG");
        Check(ReferenceBuild::IsReferenceSha256(ReferenceBuild::kSteamSha256, true), "Steam hash matches Steam");
        Check(!ReferenceBuild::IsReferenceSha256(ReferenceBuild::kGogSha256, true), "GOG hash is not Steam's");
        Check(!ReferenceBuild::IsReferenceSha256(ReferenceBuild::kSteamSha256, false), "Steam hash is not GOG's");
        Check(ReferenceBuild::IsReferenceSha256(
                  "8d71f56c1314e69a8ad38f4eeaf20a8ff825965a84cf196e5f77ea4cc3377413"),
              "a lower-case hasher's output matches");
        Check(!ReferenceBuild::IsReferenceSha256(""), "an unavailable hash never matches");
        Check(!ReferenceBuild::IsReferenceSha256(
                  "8D71F56C1314E69A8AD38F4EEAF20A8FF825965A84CF196E5F77EA4CC337741"),
              "a truncated hash never matches");
    }

#ifdef BZR_PATCHES_JSON
    // The shipped file's base build must be the build the literals belong to,
    // or the base build would run literal code against another build's file.
    void ShippedBaseIsTheReferenceBuild()
    {
        std::ifstream f(BZR_PATCHES_JSON, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        auto doc = nlohmann::json::parse(text);
        const auto sel = BuildOverlay::Apply(doc, ReferenceBuild::kLinkStamp);
        Check(sel.match == BuildOverlay::Match::Base, "shipped patches.json base build is the reference stamp");
        Check(sel.label == ReferenceBuild::kLabel, "shipped base label is the reference label");
    }
#endif
}

int main()
{
    BaseBuildRunsLiteralCode();
    OverlayBuildStandsLiteralCodeDown();
    UnknownBuildStandsLiteralCodeDown();
    ShaIdentityIsOneDefinition();
#ifdef BZR_PATCHES_JSON
    ShippedBaseIsTheReferenceBuild();
#endif
#ifdef _WIN32
    Check(!ReferenceBuild::LiteralAddressesApply(), "the test host exe is not the reference build");
#endif
    return OpenShimTest::ExitCode();
}
