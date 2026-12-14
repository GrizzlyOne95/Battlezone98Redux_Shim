#include "hud_palette_policy.h"
#include "test_check.h"
#include <cmath>
#include <limits>
using OpenShimTest::Check;
using namespace BZROpenShim::HudPalette;

// How far apart two colours look to a dichromat: the severity-1.0 matrices of
// Machado, Oliveira and Fernandes (2009) in linear RGB, then the Euclidean
// distance in CIE L*a*b* (D65). About 2 is a just-noticeable difference.
using Matrix = double[3][3];
static const Matrix kDeutan = {{0.367322, 0.860646, -0.227968}, {0.280085, 0.672501, 0.047413}, {-0.011820, 0.042940, 0.968881}};
static const Matrix kProtan = {{0.152286, 1.052583, -0.204868}, {0.114503, 0.786281, 0.099216}, {-0.003882, -0.048116, 1.051998}};
static const Matrix kTritan = {{1.255528, -0.076749, -0.178779}, {-0.078411, 0.930809, 0.147602}, {0.004733, 0.691367, 0.303900}};
struct Lab { double l, a, b; };
static Lab Seen(uint32_t argb, const Matrix& m)
{
    double rgb[3], seen[3];
    for (int i = 0; i < 3; ++i)
    {
        const double v = ((argb >> (16 - 8 * i)) & 255u) / 255.0;
        rgb[i] = v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    }
    for (int i = 0; i < 3; ++i)
        seen[i] = std::fmin(1.0, std::fmax(0.0, m[i][0] * rgb[0] + m[i][1] * rgb[1] + m[i][2] * rgb[2]));
    const auto f = [](double t) { return t > 0.008856 ? std::cbrt(t) : 7.787 * t + 16.0 / 116.0; };
    const double x = f((0.4124564 * seen[0] + 0.3575761 * seen[1] + 0.1804375 * seen[2]) / 0.95047);
    const double y = f(0.2126729 * seen[0] + 0.7151522 * seen[1] + 0.0721750 * seen[2]);
    const double z = f((0.0193339 * seen[0] + 0.1191920 * seen[1] + 0.9503041 * seen[2]) / 1.08883);
    return {116 * y - 16, 500 * (x - y), 200 * (y - z)};
}
static double Apart(uint32_t first, uint32_t second, const Matrix& m)
{
    const Lab a = Seen(first, m), b = Seen(second, m);
    return std::sqrt((a.l - b.l) * (a.l - b.l) + (a.a - b.a) * (a.a - b.a) + (a.b - b.b) * (a.b - b.b));
}
// The colour-vision preset as that type sees it: your team against the enemy
// is the pair that matters most; every other contact pair, including the ally
// blue the adapter never recolours, and every health step must stay distinct.
static void CheckVision(Vision vision, const Matrix& m, const char* name)
{
    Settings s;
    ApplyVision(s, vision);
    const std::string label = name;
    const uint32_t own = *s[Role::RadarFriendly], enemy = *s[Role::RadarEnemy], neutral = *s[Role::RadarNeutral];
    const uint32_t ally = 0xFF0000FFu; // nominal stock ally blue
    Check(Apart(own, enemy, m) >= 90, label + ": your team and the enemy are far apart");
    const uint32_t contacts[] = {own, enemy, neutral, ally};
    for (size_t i = 0; i < std::size(contacts); ++i)
        for (size_t j = i + 1; j < std::size(contacts); ++j)
            Check(Apart(contacts[i], contacts[j], m) >= 40, label + ": radar contact kinds stay distinct");
    const uint32_t health[] = {*s[Role::HullHigh], *s[Role::HullMedium], *s[Role::HullLow]};
    for (size_t i = 0; i < std::size(health); ++i)
        for (size_t j = i + 1; j < std::size(health); ++j)
            Check(Apart(health[i], health[j], m) >= 40, label + ": health steps stay distinct");
    Check(s[Role::UnitHigh] == s[Role::HullHigh] && s[Role::UnitMedium] == s[Role::HullMedium] &&
          s[Role::UnitLow] == s[Role::HullLow], label + ": unit bars use the cockpit health colours");
    Check(!s[Role::RadarGrid] && !s[Role::Ammo] && !s[Role::UnitAmmo] && !s[Role::UnitEmpty] &&
          s.radarBackgroundOpacity == -1, label + ": the other roles are left to the base palette");
    // Every pick is a named choice of the options rows, so a player can
    // reproduce or adjust the preset row by row.
    for (const auto& color : s.colors)
    {
        bool listed = !color.has_value();
        for (const char* choice : {"White", "Blue", "Green", "Cyan", "Amber", "Magenta", "Red", "Yellow"})
            listed = listed || color == BZROpenShim::HudColors::Parse(choice);
        Check(listed, label + ": colours come from the options list");
    }
}
int main()
{
    const Settings stock;
    Check(!stock.Active() && !Preset("Stock").Active() && !Preset("unknown").Active(),
          "stock, absent and unknown palettes require no native hooks");
    auto s = Preset("HighContrast");
    Check(s.Active() && s[Role::HullHigh] != s[Role::HullLow] && s.radarBackgroundOpacity == 75,
          "contrast preset distinguishes health states and supplies a backdrop opacity");
    Check(Preset("Classic").radarBackgroundOpacity == -1, "classic leaves the native backdrop alone");
    s[Role::HullHigh] = 0xFF123456u;
    s[Role::HullMedium] = 0xFF654321u;
    s[Role::HullLow] = 0xFFABCDEFu;
    Check(Health(s, .5f, 7) == 0xFF123456u && Health(s, .25f, 7) == 0xFF654321u &&
          Health(s, .249f, 7) == 0xFFABCDEFu, "native 50/25 percent threshold boundaries remain distinct");
    Check(Health(s, -1, 7) == 7 && Health(s, std::numeric_limits<float>::quiet_NaN(), 7) == 7,
          "invalid health keeps the native fallback");
    Check(Health(stock, .1f, 0xFF001122u) == 0xFF001122u,
          "unset health colors preserve the current native palette");
    s[Role::UnitLow] = 0xFF010203u;
    Check(Health(s, .1f, 7, true) == 0xFF010203u && Health(s, .1f, 7) == 0xFFABCDEFu,
          "unit and cockpit health palettes stay independent");
    Check(KeepAlpha(0x3000FF00u, 0xFFFFC040u) == 0x30FFC040u,
          "grid tint preserves its native translucent alpha");
    Check(ContactTint(0x7F009900u, 0xFFFF0000u) == 0x7F990000u,
          "contact recoloring retains dimming and native alpha");
    Check(ContactTint(0x00000000u, 0xFFFFFFFFu) == 0, "invisible contacts remain invisible");
    Check(BZROpenShim::HudColors::Parse("Red") == 0xFFFF4040u &&
          BZROpenShim::HudColors::Parse("Yellow") == 0xFFFFFF40u,
          "warning color choices parse as native ARGB");
    Check(ContactRole(false, true, true) == Role::RadarFriendly, "the player's own team takes the friendly colour");
    Check(!ContactRole(false, false, true).has_value(), "an allied team keeps the native ally colour");
    Check(ContactRole(true, false, false) == Role::RadarEnemy, "enemies take the enemy colour");
    Check(ContactRole(false, false, false) == Role::RadarNeutral, "unrelated teams take the neutral colour");
    // Colour-vision presets ([Display] HudColorVision).
    Check(ParseVision("Deuteranopia") == Vision::Deuteranopia && ParseVision("protanopia") == Vision::Protanopia &&
          ParseVision("TRITANOPIA") == Vision::Tritanopia, "colour-vision names parse without regard to case");
    Check(ParseVision("Off") == Vision::Off && ParseVision("") == Vision::Off && ParseVision("1") == Vision::Off,
          "Off, empty and unknown colour-vision text select nothing");
    Settings off;
    ApplyVision(off, Vision::Off);
    Check(!off.Active(), "colour vision Off requires no native hooks");
    // Reload order: base palette, then colour vision, then the player's own rows.
    Settings layered = Preset("Classic");
    ApplyVision(layered, Vision::Deuteranopia);
    Check(layered[Role::HullHigh] == BZROpenShim::HudColors::Parse("Blue") &&
          layered[Role::RadarEnemy] == BZROpenShim::HudColors::Parse("Red"),
          "colour vision replaces the base palette for its roles");
    Check(layered[Role::Ammo] == Preset("Classic")[Role::Ammo] && layered[Role::UnitEmpty] == Preset("Classic")[Role::UnitEmpty],
          "colour vision keeps the base palette for the other roles");
    layered[Role::RadarEnemy] = BZROpenShim::HudColors::Parse("Magenta");
    Check(layered[Role::RadarEnemy] == 0xFFFF60FFu && layered[Role::RadarFriendly] == BZROpenShim::HudColors::Parse("Blue"),
          "a player's own colour row wins over the colour-vision preset");
    Settings protan;
    ApplyVision(protan, Vision::Protanopia);
    Check(protan[Role::RadarEnemy] == BZROpenShim::HudColors::Parse("Amber"),
          "protanopia uses amber, not the red it sees as dim, for enemy blips");
    CheckVision(Vision::Deuteranopia, kDeutan, "deuteranopia");
    CheckVision(Vision::Protanopia, kProtan, "protanopia");
    CheckVision(Vision::Tritanopia, kTritan, "tritanopia");
    // The same measure on the nominal stock colours shows what the red-green
    // presets fix: green against yellow health, and green against red blips.
    Check(Apart(0xFF00FF00u, 0xFFFFFF00u, kDeutan) < 40 && Apart(0xFF00FF00u, 0xFFFFFF00u, kProtan) < 40 &&
          Apart(0xFF00FF00u, 0xFFFF0000u, kDeutan) < 40,
          "the measure flags the stock green/yellow/red cues for red-green colour vision");
    return OpenShimTest::ExitCode();
}
