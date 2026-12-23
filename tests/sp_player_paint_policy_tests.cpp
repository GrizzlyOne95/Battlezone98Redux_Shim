// sp_player_paint_policy_tests.cpp
//
// Pins the pure policy of single-player player paint
// (include/sp_player_paint_policy.h, Docs/SP_PLAYER_PAINT.md): the variant
// table, the generated mask table, and the clone naming that keeps paint
// clones apart from GPU-skinning clones and CR team twins.

#include "sp_player_paint_policy.h"

#include <cstring>
#include "test_check.h"

using OpenShimTest::Check;
using BZROpenShim::CoopMapPolicy::IsBzpMapScript;
using namespace BZROpenShim::SpPlayerPaint;

namespace
{
    void Variants()
    {
        Check(FindVariant("stock") == nullptr && FindVariant("") == nullptr, "stock and empty: no paint");
        Check(FindVariant("host") == nullptr, "host camo is not offered (single-channel masks)");
        const Variant* red = FindVariant("T2");
        Check(red && std::strcmp(red->key, "t2") == 0 && red->rgba[0] == 0.80f && red->rgba[3] == 2.0f,
              "t2 is CR's red tint, case-insensitive");
        Check(FindVariant("t3") && FindVariant("t4") && !FindVariant("t5") && !FindVariant("t"), "t3/t4 present, unknown null");
        Check(FindVariant("olive") && FindVariant("sand") && FindVariant("white") &&
              FindVariant("slate") && FindVariant("black"), "all 8 solid colours present");
        const Variant* camo = FindVariant("camo_green");
        Check(camo && camo->pattern != nullptr && camo->rgba[3] >= 2.5f, "camo_green is a pattern variant");
        Check(FindVariant("camo_desert") && FindVariant("camo_arctic") &&
              FindVariant("camo_urban") && FindVariant("camo_night"), "all 5 digital camo palettes present");
        Check(FindVariant("woodland_green") && FindVariant("splinter_desert") &&
              FindVariant("tiger_arctic"), "woodland, splinter, and tiger patterns present");
        for (const Variant& v : kVariants)
            Check(v.rgba[3] > 1.5f, "every variant turns the shader paint on (a > 1.5)");
    }

    void Masks()
    {
        Check(sizeof(kMasks) / sizeof(kMasks[0]) == 78, "78 materials have a mask (71 craft + 6 pilot + CR's bvmru)");
        Check(FindMask("aspilo1") != nullptr && FindMask("bspilo1") != nullptr &&
              FindMask("cspilo") != nullptr && FindMask("cspilo2") != nullptr &&
              FindMask("sspilo") != nullptr && FindMask("sspilo2") != nullptr, "all pilot suit masks registered");
        const char* apc = FindMask("avapc00");
        Check(apc && std::strcmp(apc, "openshim_paint_avapc.dds") == 0, "avapc00 -> openshim_paint_avapc.dds");
        Check(FindMask("AVAPC00") == apc, "lookup is case-insensitive");
        Check(FindMask("avapc0") == nullptr && FindMask("avapc00x") == nullptr, "exact names only");
        Check(FindMask("avcnst_nacjet") == nullptr, "CR-only materials are not in the table");
    }

    void Names()
    {
        const Variant& t2 = *FindVariant("t2");
        const Variant& t3 = *FindVariant("t3");
        Check(CloneName("avapc00", t2) == "avapc00@ospaint_t2", "plain clone name");
        Check(CloneName("avapc00@ospaint_t2", t3) == "avapc00@ospaint_t3", "repaint replaces the suffix");
        Check(CloneName("OpenShim/GpuSkin/3/w4/avapc00", t2) == "OpenShim/GpuSkin/3/w4/avapc00@ospaint_t2",
              "GPU-skinning clone keeps its path (same vertex programs)");
        Check(PaintedWith("OpenShim/GpuSkin/3/w4/avapc00@ospaint_t2", t2), "GPU skinning's clone of ours counts");
        Check(!PaintedWith("avapc00@ospaint_t2", t3) && !PaintedWith("avapc00", t2), "other variant or stock");
        Check(IsPaintClone("x@ospaint_t4") && !IsPaintClone("avapc00"), "clone tag");
        Check(SourceKey("avapc00") == "avapc00", "stock name");
        Check(SourceKey("OpenShim/GpuSkin/3/w4/avapc00@ospaint_t2") == "avapc00", "skin path and suffix dropped");
        Check(SourceKey("avapc00_tm") == "avapc00", "CR team twin suffix dropped");
        Check(SourceKey("campaignReimagined_rt_avtank00_neutral_occupied") == "avtank00", "CR runtime skin, neutral occupied");
        Check(SourceKey("campaignReimagined_rt_avtank00_team2_nsdf_empty") == "avtank00", "CR runtime skin, team profile empty");
        Check(SourceKey("campaignReimagined_rt_avscav_00_neutral_occupied@ospaint_t3") == "avscav_00", "CR runtime skin with paint suffix");
        Check(SourceKey("OpenShim/GpuSkin/2/w1/campaignReimagined_rt_bvwalk_00_team3_nsdf_occupied") == "bvwalk_00", "CR runtime skin under GPU skinning");
        Check(SourceKey("campaignReimagined_rt_avtank00") == "avtank00", "CR runtime prefix without occupancy");
        Check(SourceKey("campaignReimagined_rt_avtank00_tm_team2_nsdf_occupied") == "avtank00", "CR runtime skin of the _tm twin");
        Check(SourceKey("campaignReimagined_rt_avtank00_team2_a0b1c2_occupied") == "avtank00", "CR runtime skin, hex colour profile");
        Check(SourceKey("campaignReimagined_rt_rt_avtank00_neutral_empty") == "avtank00", "CR runtime skin of an engine rt_ alias");
        Check(SourceKey("OpenShim/GpuSkin/2/w1/caster/campaignReimagined_rt_avtank00_neutral_occupied") == "avtank00", "CR runtime skin under a GPU skin caster path");
        Check(FindMask(SourceKey("campaignReimagined_rt_avtank00_neutral_occupied")) != nullptr, "CR runtime skin finds the stock mask");
        Check(SourceKey("avtank00@crteam_host") == "avtank00", "CR co-op team paint");
        Check(SourceKey("OpenShim/GpuSkin/5/w1/campaignReimagined_rt_avtank00_crteam_t2_team2_nsdf_occupied") == "avtank00", "CR runtime skin of a co-op team paint");
        Check(SourceKey("campaignReimagined_rt_avtank_nacjet_crteam_host_neutral_occupied") == "avtank_nacjet", "CR runtime skin of the host camo");
        Check(SourceKey("OpenShim/GpuSkin/3/w4/svwalk00@crteam_t2@ospaint_tiger_urban") == "svwalk00", "own paint over CR co-op team paint");
        Check(HullKeyForMaterial("bvmru_BZBase_bvmru") == "bvmru", "CR's Black Dogs MRU keeps its own ship setting");
        Check(StripPaintSuffix("OpenShim/GpuSkin/3/w4/avapc00@ospaint_t2") == "OpenShim/GpuSkin/3/w4/avapc00",
              "restore target keeps the skin path");
    }

    void Schemes()
    {
        Check(IsPaintScheme("en-high") && IsPaintScheme("en-high-pssm") && IsPaintScheme("en-high-noshadow"),
              "en-high family");
        Check(!IsPaintScheme("en-medium") && !IsPaintScheme("high-pssm") && !IsPaintScheme(""), "nothing else");
    }

    void CoopMaps()
    {
        Check(IsCoopMapIni("[DESCRIPTION]\r\nmapType = \"multiplayer\"\r\ncustomtags = \"coop, campaign reimagined\"\r\n"),
              "CR co-op port");
        Check(IsCoopMapIni("CustomTags=\"Co-Op\""), "co-op spelling, any case");
        Check(!IsCoopMapIni("[DESCRIPTION]\nmapType = \"multiplayer\"\ncustomtags = \"deathmatch\"\n"), "deathmatch map");
        Check(!IsCoopMapIni("description = \"a coop map\"\ncustomtags = \"strategy\""), "coop outside customtags");
        Check(!IsCoopMapIni(""), "empty ini");
        Check(IsBzpMapScript("RequireFix = require(\"RequireFix\")\r\nlocal SBPAi = require(\"SBPAi\")  -- AI\r\n"),
              "a BZP map script");
        Check(IsBzpMapScript("require('RequireFix').Initialize(\"3406347034\")"), "a map built on BZP's item");
        Check(!IsBzpMapScript("-- local SBPGlobals = require(\"SBPGlobals\")\nlocal aiCore = require(\"aiCore\")"),
              "a commented-out require does not count");
        Check(!IsBzpMapScript("-- ideas from BZP's SBPAi.lua\nx = \"SBPAi\"") && !IsBzpMapScript(""),
              "naming BZP without requiring it does not count");
    }

    void HullKeys()
    {
        Check(HullKeyFromMaskFile("openshim_paint_avtank.dds") == "avtank", "hull key from vehicle mask");
        Check(HullKeyFromMaskFile("openshim_paint_bdspilo.dds") == "bdspilo", "hull key from pilot mask");
        Check(HullKeyForMaterial("avtank00") == "avtank", "hull key from stock material");
        Check(HullKeyForMaterial("OpenShim/GpuSkin/1/w1/avtank00@ospaint_camo_green") == "avtank",
              "hull key from skinned painted clone");
        Check(HullKeyForMaterial("aspilo1") == "aspilo", "hull key from pilot material");
        Check(HullKeyForMaterial("bspilo1") == "bdspilo", "hull key from Black Dog pilot material");
        Check(HullKeyForMaterial("avtank01").empty(), "unmasked material has empty hull key");
    }

    void FinishesAndColors()
    {
        Check(VariantKeyForFinishAndColor(FinishKind::Stock, 0) == "stock", "stock finish key");
        Check(VariantKeyForFinishAndColor(FinishKind::Solid, 0) == "t2", "solid 0 is legacy Red t2");
        Check(VariantKeyForFinishAndColor(FinishKind::Digital, 0) == "camo_green", "digital 0 is camo_green");
        Check(VariantKeyForFinishAndColor(FinishKind::Tiger, 4) == "tiger_night", "tiger 4 is tiger_night");

        // Every variant round-trips through SplitVariantKey -> VariantKeyForFinishAndColor.
        for (const Variant& v : kVariants)
        {
            FinishKind fk = FinishKind::Stock;
            size_t ci = 99;
            SplitVariantKey(v.key, fk, ci);
            Check(VariantKeyForFinishAndColor(fk, ci) == v.key, "round-trip variant split");
        }
        FinishKind stockFk = FinishKind::Solid;
        size_t stockCi = 5;
        SplitVariantKey("stock", stockFk, stockCi);
        Check(stockFk == FinishKind::Stock && stockCi == 0, "split stock");
    }

    void ShipCatalog()
    {
        size_t perSide[static_cast<size_t>(ShipSide::Count)] = {};
        for (size_t i = 0; i < kShipCatalogCount; ++i)
        {
            const ShipEntry& e = kShipCatalog[i];
            const size_t si = static_cast<size_t>(e.side);
            Check(si < static_cast<size_t>(ShipSide::Count), "valid side");
            if (si < static_cast<size_t>(ShipSide::Count))
                ++perSide[si];
            Check(e.name && e.name[0] && e.meshStem && e.meshStem[0] && e.hullKey && e.hullKey[0],
                  "non-empty catalog fields");
            // Every catalog hullKey must correspond to at least one mask file in kMasks.
            bool hasMask = false;
            for (const MaskEntry& m : kMasks)
            {
                if (HullKeyFromMaskFile(m.mask) == e.hullKey)
                {
                    hasMask = true;
                    break;
                }
            }
            Check(hasMask, "every catalog ship/pilot has a mask");
        }
        for (size_t s = 0; s < static_cast<size_t>(ShipSide::Count); ++s)
            Check(perSide[s] >= 17, "each side has pilot + all standard craft classes");
    }
}

int main()
{
    Variants();
    Masks();
    Names();
    Schemes();
    CoopMaps();
    HullKeys();
    FinishesAndColors();
    ShipCatalog();
    return OpenShimTest::ExitCode();
}
