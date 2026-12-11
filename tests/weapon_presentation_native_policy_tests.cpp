#include "weapon_presentation_native_policy.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace WP = BZROpenShim::WeaponPresentation;
namespace Policy = WP::NativePolicy;
namespace WC = BZROpenShim::WeaponConvergence;

static void Require(bool condition, const char* message)
{
    if (!condition) { std::fprintf(stderr, "%s\n", message); std::abort(); }
}

int main()
{
    Require(Policy::Hash("WeaponClass") == Policy::Hash("weaponclass"), "section case changed native hash");
    Require(Policy::Hash("soundAmbient") == 0xf1aad7dcu, "native key hash mismatch");
    Require(Policy::Name(" \t\"MyFlash.Sprite\" \t") == "MyFlash.Sprite", "effect case/quotes changed");
    Require(Policy::Name("\"\"")->empty(), "explicit empty name was not preserved");
    for (const auto value : { "\"bad", "bad\"", "bad\n", "\"a\"b\"" })
        Require(!Policy::Name(value), "malformed native name accepted");
    Require(Policy::Duration(" +1.25e-1 ") == 0.125f, "valid native duration rejected");
    const auto sniperProfile = Policy::HardcodedPersonAnimationProfile("FireRecoilSniper");
    Require(sniperProfile && sniperProfile->playbackRate == 0.5f &&
        sniperProfile->completionLimit == 0.967f && sniperProfile->holdAtEnd,
        "stock hardcoded sniper animation profile changed");
    Require(!Policy::HardcodedPersonAnimationProfile("fireRecoil"), "unrelated person clip got the sniper profile");
    for (const auto value : { "", " ", "0", "-1", "NaN", "inf", "1seconds", "1,25", "1e999" })
        Require(!std::isfinite(Policy::Duration(value)), "malformed present duration inherited");
    const WP::FlashConfig parent{ "Parent.Sprite", 0.2f };
    Require(!WP::ResolveFlashConfig(parent, std::nullopt, Policy::Duration("bad")).Valid(),
        "invalid duration did not disable inherited config");

    WP::Runtime runtime;
    runtime.Configure({ false, true }); runtime.SetSession(true, true);
    WP::BindRequest request;
    request.owner = { 1, 2 }; request.weapon = { 3, 4 };
    auto rest = WC::Identity(); rest.positionX = 5; rest.positionY = 7; rest.positionZ = 11;
    request.recoil = WP::RecoilBinding{ { 8, 9 }, rest };
    const auto token = runtime.Bind(request);
    Require(token.has_value(), "could not bind static node");
    Require(runtime.Fire(*token, 1, WC::Identity()).recoilReset, "shot did not reset recoil");
    auto input = rest;
    input.rightX = 0; input.rightZ = -1; input.frontX = 1; input.frontZ = 0;
    const auto original = input;
    Require(runtime.SetRecoilPose(request.owner, request.recoil->node, input), "live rotation refused");
    WP::Matrix visual;
    Require(runtime.TryGetVisualRecoilPose(request.owner, request.recoil->node, visual), "could not stage native pose");
    Require(std::abs(visual.positionX - 4.4) < 0.00001 && visual.positionZ == 11,
        "staged recoil used world axis or lost rest translation");
    Require(std::memcmp(&input, &original, sizeof(input)) == 0, "gameplay pose was changed");
    auto moved = input; moved.positionX += 1;
    Require(!runtime.SetRecoilPose(request.owner, request.recoil->node, moved), "animated translation accepted");
    runtime.SetSession(false, true);
    Require(!runtime.TryGetVisualRecoilPose(request.owner, request.recoil->node, visual), "MP produced staged recoil");
    // Cockpit twin rule, from real CR/stock VDF bands.
    auto id = [](const char* name) { return *WP::ParseMeshId(name); };
    Require(Policy::CockpitTwinMatches("AGR21bga", id("AGR11BGA")), "avtank cockpit barrel not matched");
    Require(Policy::CockpitTwinMatches("SCZ21BGB", id("SCZ11BGB")), "svtank cockpit barrel not matched");
    Require(Policy::CockpitTwinMatches("age21hed", id("age11hed")), "walker cockpit twin not matched");
    Require(!Policy::CockpitTwinMatches("AGR11BGA", id("AGR11BGA")), "hidden band-1 bone matched itself");
    Require(!Policy::CockpitTwinMatches("AGR21bgb", id("AGR11BGA")), "different slot matched");
    Require(!Policy::CockpitTwinMatches("AGR21bg", id("AGR11BGA")), "length mismatch matched");
    Require(!Policy::CockpitTwinMatches("AGR31bga", id("AGR21BGA")), "non band-1 node got a twin");
    Require(!Policy::CockpitTwinMatches("ab2", id("ab1")), "short name got a twin");
    Require(Policy::CockpitFlag(" 0 ") == false && Policy::CockpitFlag("true") == true &&
        !Policy::CockpitFlag("yes"), "recoilCockpit flag parse changed");
    {
        WP::Matrix restPose = WC::Identity(), kicked = WC::Identity();
        kicked.frontX = 0; kicked.frontY = 0; kicked.frontZ = 1;
        restPose.positionZ = 2; kicked.positionZ = 2 - 0.3;
        Require(std::abs(Policy::RecoilDisplacement(restPose, kicked) + 0.3f) < 1e-5f, "displacement sign/size wrong");
        kicked.positionZ = 2; kicked.positionY = 5; // off-axis motion is not recoil
        Require(Policy::RecoilDisplacement(restPose, kicked) == 0, "off-axis motion read as recoil");
        const auto p = Policy::CockpitRecoilPosition({ 0.349f, 2.136f, 1.604f }, {}, -0.3f);
        Require(p.x == 0.349f && p.y == 2.136f && std::abs(p.z - 1.304f) < 1e-5f, "identity bone did not slide back on +Z");
        // 90 degrees about Y: +Z becomes +X.
        const float s = std::sqrt(0.5f);
        const auto f = Policy::BoneForward({ s, 0, s, 0 });
        Require(std::abs(f.x - 1) < 1e-5f && std::abs(f.y) < 1e-5f && std::abs(f.z) < 1e-5f, "bone forward axis wrong");
    }
    {
        // baseName inheritance: player.odf -> avtank.odf
        const auto base = Policy::ParseOdfText(
            "\xEF\xBB\xBF[GameObjectClass]\r\nweaponHard1 = \"Gcannon\" // main\r\nweaponHard2 = gmortar\r\nweaponHard3 = gdual\r\n"
            "[CraftClass]\r\nflashOffset1 = \"0.20 0.10 2.41\" ; muzzle\r\nrecoilName1 = \"AGR11BGA\"\r\n"
            "flashOffset2 = \"0 0 1\"\r\nflashOffset3 = \"0 0 2\"\r\nFlashOffset1 = \"9 9 9\"\r\n");
        Require(*Policy::OdfValue(base, "craftclass", "FLASHOFFSET1") == "\"0.20 0.10 2.41\"", "comment/first-wins/case parse wrong");
        Require(Policy::OdfValue(base, "GameObjectClass", "weaponHard1") && *Policy::OdfValue(base, "GameObjectClass", "weaponHard1") == "\"Gcannon\"",
            "// comment not stripped");
        Require(!Policy::OdfValue(base, "GameObjectClass", "flashOffset1"), "section leaked");
        const auto player = Policy::ParseOdfText(
            "[GameObjectClass]\nbaseName = \"avtank\"\nweaponHard1 = GCANNON\nweaponHard2 = other\nweaponHard3 = gdual\n"
            "[CraftClass]\nflashOffset3 = \"1 1 1\"\n");
        std::array<std::string, Policy::kCraftSlots> hard;
        for (size_t i = 0; i < hard.size(); ++i)
            if (const auto* v = Policy::OdfValue(player, "GameObjectClass", "weaponHard" + std::to_string(i + 1))) hard[i] = *v;
        const unsigned own = 0b00100; // slot 3 has its own flashOffset3
        // slot 1 inherits (case-insens. match), 2 mismatched hardpoint, 3 has own key, 4/5 absent
        Require(Policy::InheritedCraftSlots(own, hard, base) == 0b00001, "inheritance mask wrong");
        Require(Policy::InheritedCraftSlots(0, std::array<std::string, Policy::kCraftSlots>{}, base) == 0,
            "missing own weaponHard inherited");
        Require(Policy::BaseOdfName("\"avtank\"", "player") == "avtank", "base name not extracted");
        Require(Policy::BaseOdfName("AVTANK", "avtank").empty(), "self baseName followed");
        Require(Policy::BaseOdfName("", "player").empty() && Policy::BaseOdfName("\"bad", "player").empty(), "bad baseName followed");
    }
    {
        // cockpitFlashOffset<N>: parse, selection rule, baseName inheritance.
        const auto good = Policy::Offset("\"-0.6 -0.8 3.4\"");
        Require(good && good->x == -0.6f && good->y == -0.8f && good->z == 3.4f, "cockpitFlashOffset did not parse");
        const auto malformed = Policy::Offset("\"-0.6 -0.8\"");
        Require(!malformed && !Policy::Offset("21 0 0"), "malformed cockpitFlashOffset accepted");
        Require(Policy::UseCockpitFlashOffset(true, 1, good.has_value()), "player in cockpit view ignored the cockpit offset");
        Require(!Policy::UseCockpitFlashOffset(false, 1, true), "non-player shot used the cockpit offset");
        Require(!Policy::UseCockpitFlashOffset(true, 0, true) && !Policy::UseCockpitFlashOffset(true, 9, true),
            "non-cockpit view used the cockpit offset");
        Require(!Policy::UseCockpitFlashOffset(true, std::nullopt, true), "unreadable view mode used the cockpit offset");
        Require(!Policy::UseCockpitFlashOffset(true, 1, false), "missing cockpitFlashOffset used one");
        Require(!Policy::UseCockpitFlashOffset(true, 1, malformed.has_value()), "malformed cockpitFlashOffset used");

        Require(std::find(Policy::kCraftSlotKeys.begin(), Policy::kCraftSlotKeys.end(), "cockpitFlashOffset") !=
            Policy::kCraftSlotKeys.end(), "cockpitFlashOffset is not a craft presentation key");
        const auto base = Policy::ParseOdfText(
            "[GameObjectClass]\nweaponHard1 = gcannon\nweaponHard2 = gmortar\n"
            "[CraftClass]\nflashOffset1 = \"0 0 2\"\ncockpitFlashOffset1 = \"-0.6 -0.8 3.4\"\n");
        const auto* inherited = Policy::OdfValue(base, "CraftClass", "cockpitFlashOffset1");
        Require(inherited && Policy::Offset(*inherited) && Policy::Offset(*inherited)->z == 3.4f,
            "base cockpitFlashOffset not readable");
        std::array<std::string, Policy::kCraftSlots> hard{ "gcannon", "gmortar" };
        Require(Policy::InheritedCraftSlots(0, hard, base) == 0b00011, "slots did not inherit from the base");
        // An own cockpitFlashOffset2 marks slot 2 as authored, like any presentation key.
        Require(Policy::InheritedCraftSlots(0b00010, hard, base) == 0b00001, "own cockpit key did not stop inheritance");
    }
    {
        // PersonClass fallback + FP-only recoil animation apply/restore semantics.
        const auto person = Policy::ParseOdfText(
            "[GameObjectClass]\nweaponHard2 = \"GC1\"\n"
            "[PersonClass]\nflashOffset2 = \"0 0.1 0.8\"\nrecoilAnimation2 = \"fireRecoilSniper\"\nrecoilCockpit2 = 1\n");
        const auto* flash = Policy::OdfCraftOrPersonValue(person, "flashOffset2");
        Require(flash && Policy::Offset(*flash) && Policy::Offset(*flash)->z == 0.8f,
            "PersonClass flashOffset2 not readable via OdfCraftOrPersonValue");
        const auto* anim = Policy::OdfCraftOrPersonValue(person, "recoilAnimation2");
        Require(anim && Policy::Name(*anim) == "fireRecoilSniper",
            "PersonClass recoilAnimation2 not readable via OdfCraftOrPersonValue");

        const auto both = Policy::ParseOdfText(
            "[CraftClass]\nflashOffset2 = \"0 0 2\"\n[PersonClass]\nflashOffset2 = \"0 0 9\"\n");
        const auto* preferred = Policy::OdfCraftOrPersonValue(both, "flashOffset2");
        Require(preferred && Policy::Offset(*preferred) && Policy::Offset(*preferred)->z == 2.0f,
            "CraftClass did not win over PersonClass");

        Require(Policy::AnimationApplySucceeded(true, true, false, true), "FP-only clip activation failed");
        Require(Policy::AnimationApplySucceeded(true, true, true, false), "world-only clip activation failed");
        Require(!Policy::AnimationApplySucceeded(true, false, false, true), "cockpit ignored when not requested");
        Require(!Policy::AnimationApplySucceeded(true, true, false, false), "both-failed activation succeeded");
        Require(Policy::AnimationApplySucceeded(false, true, true, true), "clean restore failed");
        Require(!Policy::AnimationApplySucceeded(false, true, false, true), "partial world restore succeeded");
        Require(!Policy::AnimationApplySucceeded(false, true, true, false), "partial cockpit restore succeeded");
        Require(Policy::AnimationApplySucceeded(false, false, true, false), "world-only restore failed");
    }
    std::puts("weapon_presentation_native_policy_tests: all checks passed");
}
