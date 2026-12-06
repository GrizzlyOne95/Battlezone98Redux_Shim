#include "mp_match_modifiers_policy.h"
#include "test_check.h"
#include <cstring>

using namespace BZROpenShim::MatchModifiersPolicy;
using OpenShimTest::Check;

namespace
{
    int Parse(const char* text, int fallback = -1)
    {
        int centi = fallback;
        return ParseMultiplier(text, centi) ? centi : fallback;
    }

    bool Bits(float a, float b)
    {
        return std::memcmp(&a, &b, sizeof(float)) == 0;
    }
}

int main()
{
    // ---- ini parse / clamp ----
    Check(Parse("2") == 200, "whole number");
    Check(Parse("1.5") == 150, "decimal");
    Check(Parse(" 0.5 ") == 50, "surrounding blanks");
    Check(Parse("1.1667") == 117, "7/6 written out rounds to the stock token");
    Check(Parse("1.005") == 101 || Parse("1.005") == 100, "half-hundredth rounds to a neighbour");
    Check(Parse("0.1") == kMinCenti, "below 0.25 clamps up");
    Check(Parse("-3") == kMinCenti, "negative clamps up");
    Check(Parse("0") == kMinCenti, "zero clamps up");
    Check(Parse("500") == kMaxCenti, "500 is the top");
    Check(Parse("1e9") == kMaxCenti, "huge clamps down");
    Check(Parse("") == -1, "empty fails");
    Check(Parse("   ") == -1, "blank fails");
    Check(Parse("abc") == -1, "text fails");
    Check(Parse("2x") == -1, "trailing junk fails");
    Check(Parse("nan") == -1, "nan fails");
    Check(Parse("inf") == -1, "inf fails");
    Check(Parse(nullptr) == -1, "null fails");
    Check(ClampCenti(0) == kMinCenti && ClampCenti(99999) == kMaxCenti && ClampCenti(300) == 300, "ClampCenti");

    // ---- preset cycling ----
    Check(NextPreset(kScrapPresets, kScrapPresetCount, 200) == 300, "scrap 2 -> 3");
    Check(NextPreset(kScrapPresets, kScrapPresetCount, 1000) == 50, "scrap 10 wraps to 0.5");
    Check(NextPreset(kScrapPresets, kScrapPresetCount, 250) == 300, "off-preset scrap moves up to the next preset");
    Check(NextPreset(kScrapPresets, kScrapPresetCount, 50000) == 50, "above every preset wraps");
    Check(NextPreset(kDamagePresets, kDamagePresetCount, 100) == 117, "damage 1 -> stock");
    Check(NextPreset(kDamagePresets, kDamagePresetCount, 117) == 150, "damage stock -> 1.5");
    Check(NextPreset(kDamagePresets, kDamagePresetCount, 300) == 100, "damage 3 wraps to 1");
    {
        // A full cycle visits every preset once and returns to the start.
        int v = kScrapStock;
        for (size_t i = 0; i < kScrapPresetCount; ++i)
            v = NextPreset(kScrapPresets, kScrapPresetCount, v);
        Check(v == kScrapStock, "scrap cycle returns to stock");
        v = kDamageStock;
        for (size_t i = 0; i < kDamagePresetCount; ++i)
            v = NextPreset(kDamagePresets, kDamagePresetCount, v);
        Check(v == kDamageStock, "damage cycle returns to stock");
    }
    Check(NextPreset(nullptr, 0, 123) == 123, "no presets keeps the value");

    // ---- scrap rounding ----
    Check(ScaleScrap(5, kScrapStock) == 10, "stock doubles");
    Check(ScaleScrap(-3, kScrapStock) == -6, "stock is the raw shift, negatives included");
    Check(ScaleScrap(0x40000000, kScrapStock) == static_cast<int32_t>(0x80000000u), "stock shift wraps like shl");
    Check(ScaleScrap(5, 100) == 5, "x1");
    Check(ScaleScrap(5, 50) == 3, "x0.5 rounds half up (2.5 -> 3)");
    Check(ScaleScrap(3, 50) == 2, "1.5 -> 2");
    Check(ScaleScrap(1, 25) == 0, "0.25 -> 0");
    Check(ScaleScrap(2, 25) == 1, "0.5 -> 1");
    Check(ScaleScrap(7, 300) == 21, "x3");
    Check(ScaleScrap(7, 117) == 8, "x1.17: 8.19 -> 8");
    Check(ScaleScrap(-4, 300) == -12, "non-stock keeps the sign, as stock shl does");
    Check(ScaleScrap(-5, 50) == -3, "negative rounds half away from zero (-2.5 -> -3)");
    Check(ScaleScrap(-3, 50) == -2, "-1.5 -> -2");
    Check(ScaleScrap(-1, 25) == 0, "-0.25 -> 0");
    Check(ScaleScrap(0, 1000) == 0, "zero stays zero");
    Check(ScaleScrap(INT32_MAX, kMaxCenti) == INT32_MAX, "saturates");
    Check(ScaleScrap(INT32_MIN, kMaxCenti) == INT32_MIN, "saturates negative");

    // ---- damage factors ----
    // The 7/6 site computes x * mul / 6.0f; the divisor is never changed.
    // Stock keeps 7.0f; any custom value neutralises the site (6/6) because
    // the entry scale already applies it to every hit.
    Check(Bits(DamageMul(kDamageStock), 7.0f), "stock site is the exact 7.0f");
    Check(DamageMul(100) == 6.0f, "x1: site 6/6");
    Check(DamageMul(300) == 6.0f, "x3: site 6/6 (not applied twice)");
    Check(Bits(DamageEntryScale(kDamageStock), 1.0f), "stock entry is exactly x1");
    Check(DamageEntryScale(100) == 1.0f, "x1 entry");
    Check(DamageEntryScale(150) == 1.5f, "x1.5 entry");
    Check(DamageEntryScale(300) == 3.0f, "x3 entry");
    Check(DamageEntryScale(1) == 0.25f, "clamped low: x0.25 entry");
    {
        const volatile float x = 80.0f;
        Check(x * DamageEntryScale(300) * DamageMul(300) / 6.0f == 240.0f,
              "x3 on a remote-flagged hit is x3 once, not x3.5");
    }

    // ---- lobby encode / decode ----
    {
        char buf[16] = {};
        Check(Encode(200, 117, buf, sizeof(buf)) && std::strcmp(buf, "200,117") == 0, "encode stock");
        Check(Encode(kMaxCenti, kMaxCenti, buf, sizeof(buf)) && std::strlen(buf) <= 15, "largest value fits 15 chars");
        Check(Encode(1, 999999, buf, sizeof(buf)) && std::strcmp(buf, "25,50000") == 0, "encode clamps");
        char tiny[4] = {};
        Check(!Encode(200, 117, tiny, sizeof(tiny)), "short buffer fails");

        int s = 0, d = 0;
        Check(Decode("300,150", s, d) && s == 300 && d == 150, "decode");
        Check(Decode(buf, s, d) && s == 25 && d == 50000, "round trip");
        s = 7; d = 7;
        Check(!Decode("", s, d), "empty fails");
        Check(!Decode("300", s, d), "one field fails");
        Check(!Decode("300,", s, d), "missing second field fails");
        Check(!Decode(",150", s, d), "missing first field fails");
        Check(!Decode("300,150,1", s, d), "extra field fails");
        Check(!Decode("300,150 ", s, d), "trailing blank fails");
        Check(!Decode("10,150", s, d), "below range fails");
        Check(!Decode("300,50001", s, d), "above range fails");
        Check(!Decode("-300,150", s, d), "sign fails");
        Check(!Decode("999999999999,150", s, d), "overlong number fails");
        Check(!Decode(nullptr, s, d), "null fails");
        Check(s == 7 && d == 7, "a failed decode leaves the outputs alone");
    }

    // ---- labels ----
    {
        char buf[16] = {};
        FormatMultiplier(200, buf, sizeof(buf));
        Check(std::strcmp(buf, "2") == 0, "2");
        FormatMultiplier(50, buf, sizeof(buf));
        Check(std::strcmp(buf, "0.5") == 0, "0.5");
        FormatMultiplier(117, buf, sizeof(buf));
        Check(std::strcmp(buf, "1.17") == 0, "1.17");
        FormatMultiplier(25, buf, sizeof(buf));
        Check(std::strcmp(buf, "0.25") == 0, "0.25");
        FormatMultiplier(1000, buf, sizeof(buf));
        Check(std::strcmp(buf, "10") == 0, "10");
        // The saved text parses back to the same value.
        int back = 0;
        FormatMultiplier(117, buf, sizeof(buf));
        Check(ParseMultiplier(buf, back) && back == 117, "label text round-trips through the ini parser");
    }

    // ---- effective value ----
    Check(EffectiveCenti(true, 500, kScrapStock) == 500, "all peers on OpenShim: lobby value");
    Check(EffectiveCenti(false, 500, kScrapStock) == kScrapStock, "otherwise stock");

    // ---- per-match latch ----
    {
        using E = MatchLatch::Event;
        using P = MatchLatch::Phase;
        MatchLatch l;
        Check(l.Tick(false, 0, false, 0) == E::None && !l.Custom(), "menus: idle, stock");
        Check(l.Tick(true, 1, false, 1000) == E::MatchStart && !l.Custom(), "match start: stock while settling");
        Check(l.Tick(true, 1, false, 2000) == E::None && l.GetPhase() == P::Settling, "still settling");
        Check(l.Tick(true, 1, true, 3000) == E::LatchedCustom && l.Custom(), "every peer confirmed: custom");
        Check(l.Tick(true, 1, false, 4000) == E::None && l.Custom(), "no re-evaluation without a peer-set change");
        Check(l.Tick(true, 2, true, 5000) == E::None && l.Custom(), "a confirming newcomer keeps custom");
        Check(l.Tick(true, 3, false, 6000) == E::Recheck && l.Custom(), "an unconfirmed newcomer gets a grace window");
        Check(l.Tick(true, 3, true, 7000) == E::Confirmed && l.Custom(), "newcomer confirmed in time");
        Check(l.Tick(true, 4, false, 8000) == E::Recheck, "another newcomer");
        Check(l.Tick(true, 4, false, 8000 + kSettleMs - 1) == E::None && l.Custom(), "custom until the window ends");
        Check(l.Tick(true, 4, false, 8000 + kSettleMs) == E::Dropped && !l.Custom(), "unconfirmed newcomer: stock");
        Check(l.Tick(true, 5, true, 30000) == E::None && !l.Custom(), "a stock latch stays stock for the match");
        Check(l.Tick(false, 5, false, 31000) == E::MatchEnd && !l.Custom() && l.GetPhase() == P::Idle,
              "leaving the game resets");
        Check(l.Tick(false, 5, false, 32000) == E::None, "only once");
    }
    {
        using E = MatchLatch::Event;
        MatchLatch l;
        Check(l.Tick(true, 7, true, 0) == E::LatchedCustom && l.Custom(), "confirmed at the first tick");
    }
    {
        using E = MatchLatch::Event;
        MatchLatch l;
        l.Tick(true, 1, false, 0);
        Check(l.Tick(true, 2, false, kSettleMs - 1) == E::None, "peer-set change while settling");
        Check(l.Tick(true, 2, false, kSettleMs) == E::None, "restarted the wait");
        Check(l.Tick(true, 2, false, 2 * kSettleMs - 1) == E::LatchedStock && !l.Custom(),
              "never confirmed: stock for the match");
        Check(l.Tick(true, 3, true, 2 * kSettleMs) == E::None && !l.Custom(), "no upgrade mid-match");
    }

    return OpenShimTest::ExitCode();
}
