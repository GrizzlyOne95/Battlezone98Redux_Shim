// The HUD Fading row: one control over each meter's Fade and Idle rows.
// Included after bzr_options_registry.inc by bzr_options_ui.cpp and
// tests/options_ui_l10n_tests.cpp. Pure rules; the caller reads and writes.

struct ShimHudFadingMeter
{
    const char* fadeKey;
    const char* idleKey;
};
static const ShimHudFadingMeter kShimHudFadingMeters[] =
{
    { "RadarHudFade", "RadarHudIdleOpacity" }, { "HullHudFade", "HullHudIdleOpacity" },
    { "AmmoHudFade", "AmmoHudIdleOpacity" }, { "WeaponListFade", "WeaponListIdleOpacity" },
    { "ScrapHudFade", "ScrapHudIdleOpacity" }, { "PilotHudFade", "PilotHudIdleOpacity" },
    { "CommandHudFade", "CommandHudIdleOpacity" },
};
constexpr size_t kShimHudFadingMeterCount = sizeof(kShimHudFadingMeters) / sizeof(kShimHudFadingMeters[0]);

// Indexes into kShimHudFadingValues.
constexpr size_t kShimHudFadingOff = 0;
constexpr size_t kShimHudFadingSubtle = 1;
constexpr size_t kShimHudFadingHidden = 2;
constexpr size_t kShimHudFadingCustom = 3;
// Indexes into kShimFadeOpacities ("0", "25", ...).
constexpr size_t kShimFadeIdleHidden = 0;
constexpr size_t kShimFadeIdleSubtle = 1;
constexpr size_t kShimFadeIdleOffList = static_cast<size_t>(-1); // a hand-typed opacity, always a choice

struct ShimHudFadingMeterState
{
    bool fades;
    size_t idle;        // index into kShimFadeOpacities, or kShimFadeIdleOffList
    size_t idleDefault; // the Idle row's own default
};

static size_t DetectShimHudFading(const ShimHudFadingMeterState (&meters)[kShimHudFadingMeterCount])
{
    size_t fading = 0, subtle = 0, hidden = 0;
    for (const ShimHudFadingMeterState& meter : meters)
    {
        fading += meter.fades;
        subtle += meter.idle == kShimFadeIdleSubtle;
        hidden += meter.idle == kShimFadeIdleHidden;
    }
    if (fading == 0)
        return kShimHudFadingOff;
    if (fading == kShimHudFadingMeterCount && subtle == kShimHudFadingMeterCount)
        return kShimHudFadingSubtle;
    if (fading == kShimHudFadingMeterCount && hidden == kShimHudFadingMeterCount)
        return kShimHudFadingHidden;
    return kShimHudFadingCustom;
}

// Custom goes to Off; the others go round.
static size_t NextShimHudFading(size_t state)
{
    return state >= kShimHudFadingHidden ? kShimHudFadingOff : state + 1;
}

// True when moving on would overwrite per-meter choices the player made, so
// the click has to be confirmed. Off hides such choices: turning fading on
// again rewrites every idle opacity.
static bool ShimHudFadingLosesChoices(const ShimHudFadingMeterState (&meters)[kShimHudFadingMeterCount])
{
    const size_t state = DetectShimHudFading(meters);
    if (state != kShimHudFadingOff)
        return state == kShimHudFadingCustom;
    size_t subtle = 0, hidden = 0, untouched = 0;
    for (const ShimHudFadingMeterState& meter : meters)
    {
        subtle += meter.idle == kShimFadeIdleSubtle;
        hidden += meter.idle == kShimFadeIdleHidden;
        untouched += meter.idle == meter.idleDefault;
    }
    return subtle != kShimHudFadingMeterCount && hidden != kShimHudFadingMeterCount &&
           untouched != kShimHudFadingMeterCount;
}
