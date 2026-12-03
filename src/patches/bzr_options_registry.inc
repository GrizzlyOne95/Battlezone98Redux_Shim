// Included inside BZROpenShim::Hooks (bzr_options_ui.cpp) and by
// tests/options_ui_l10n_tests.cpp: pure data, so the host test sees the same
// rows the screens show. Labels and descriptions are the English fallback for
// resources/localization/openshim_localization.csv; keep them in sync with
// scripts/sync_options_localization.py.

// A further key in the same section that one row drives: values[i] is
// written when the row is on its index i, and absentValue is what the
// feature reads when the key is missing (null: a missing key matches any
// index, for a key the row's default mode does not depend on).
struct ShimPairedKey
{
    const char* key;
    const char* const* values;
    const char* absentValue;
};

struct ShimSettingDescriptor
{
    const char* label;         // row label in the UI
    const char* section;       // openshim.ini section
    const char* key;           // canonical ini key
    const char* const* altKeys;  // legacy key aliases replaced in-place
    size_t altKeyCount;
    const char* const* values;      // ini value written per option
    const char* const* valueLabels; // display text per option
    size_t valueCount;
    size_t defaultIndex;       // shown when the key is absent/invalid
    ShimSettingApplyGroup applyGroup;
    const char* description;   // one sentence shown in the status label on hover
    const ShimPairedKey* pairedKeys = nullptr; // optional further keys this row writes
    size_t pairedKeyCount = 0;
};

static const char* const kShimSettingsOnOffValues[] = { "1", "0" };
// Action-row "values" are confirmation states, not settings. Index 0 is
// the resting cell, index 1 is what an armed row shows.
static const char* const kShimSettingsActionValues[] = { "Reset", "Confirm?" };
// Non-destructive action: runs on the first click, so it is never armed;
// index 1 shows while it is running.
static const char* const kShimSettingsBuildValues[] = { "Build", "Building..." };
static const char* const kShimSettingsOnOffLabels[] = { "On", "Off" };
// For keys that DISABLE a feature when 1: On writes 0.
static const char* const kShimSettingsInvertedOnOffValues[] = { "0", "1" };
static const char* const kShimSettingsLegacyTankAiValues[] = { "0", "1", "2" };
static const char* const kShimSettingsLegacyTankAiLabels[] = { "Off", "All teams", "AI teams only" };
static const char* const kShimSettingsTurboValues[] = { "0", "1", "2", "3" };
static const char* const kShimSettingsTurboLabels[] = { "Off", "All teams", "Enemy teams only", "My team only" };
static const char* const kShimSettingsRtsHoldValues[] = { "2", "1", "0" };
static const char* const kShimSettingsRtsHoldLabels[] = { "Key + Shift Menu", "Key Only", "Off" };
// Destruction Chunks: one row over three keys. Each index is a combination
// of FractureOnePiece (the primary), ChunkMeshes and FracturePerPart.
static const char* const kShimChunkModeValues[] = { "0", "0", "1", "1" };
static const char* const kShimChunkModeLabels[] = { "Off", "Stock", "Whole Hull", "Per Part" };
static const char* const kShimChunkModeChunkMeshesValues[] = { "0", "1", "1", "1" };
static const char* const kShimChunkModePerPartValues[] = { "0", "0", "0", "1" };
static const ShimPairedKey kShimChunkModePairedKeys[] = {
    // Missing ChunkMeshes is off at runtime, but fracture runs without it, so a
    // fresh ini (FractureOnePiece on) still reads as Whole Hull. Picking a mode
    // writes ChunkMeshes explicitly; the shipped inis already set it to 1.
    { "ChunkMeshes", kShimChunkModeChunkMeshesValues, nullptr },
    { "FracturePerPart", kShimChunkModePerPartValues, "0" },
};
static const char* const kShimSettingsAutoSaveIntervalValues[] = { "60", "120", "180", "300", "600" };
static const char* const kShimSettingsAutoSaveIntervalLabels[] = { "1 min", "2 min", "3 min", "5 min", "10 min" };
static const char* const kShimSettingsUnderAttackValues[] = { "Normal", "Minimal", "None" };
static const char* const kShimSettingsExplosionFlashValues[] = { "Stock", "Soft", "Off" };
static const char* const kShimSettingsUnitVoValues[] = { "Normal", "Reduced", "None" };
static const char* const kShimSettingsTargetPolicyValues[] = { "Default", "NeutralOnly", "ExplicitOnly" };
static const char* const kShimSettingsTargetPolicyLabels[] = { "Stock", "Suppress Neutral", "Suppress All" };
static const char* const kShimSettingsScrapHudValues[] = { "Legacy", "Stock" };
static const char* const kShimSettingsRadarScaleValues[] =
    { "1.0", "1.25", "1.5", "1.75", "2.0" };
static const char* const kShimSettingsRadarScaleLabels[] =
    { "Stock", "125%", "150%", "175%", "200%" };
static const char* const kShimSettingsSatelliteValues[] =
    { "1.0", "1.5", "2.0", "3.0" };
static const char* const kShimSettingsSatelliteLabels[] =
    { "Stock", "1.5x", "2x", "3x" };
static const char* const kShimSettingsHeadlightColorValues[] =
{
    "Stock", "White", "Red", "Green", "Blue", "Yellow",
    "Cyan", "Magenta", "Orange", "Purple", "Teal", "Rainbow"
};
static const char* const kShimSettingsHeadlightBeamValues[] = { "Stock", "Focused", "Wide" };
// The craft headlight adds Natural: a dimmer, shorter beam (see
// HeadlightFalloff::ReachCurve). The pilot flashlight keeps the three above.
static const char* const kShimSettingsCraftHeadlightBeamValues[] =
    { "Stock", "Focused", "Wide", "Natural" };
static const char* const kShimSettingsHeadlightReachValues[] =
    { "0", "60", "90", "120", "180", "250" };
static const char* const kShimSettingsHeadlightReachLabels[] =
    { "Automatic", "60 m", "90 m", "120 m", "180 m", "250 m" };
static const char* const kShimSettingsHeadlightBrightnessValues[] =
    { "0.50", "0.75", "1.00", "1.25", "1.50" };
static const char* const kShimSettingsHeadlightBrightnessLabels[] =
    { "50%", "75%", "100%", "125%", "150%" };
// Values are SpPlayerPaint::kVariants keys (include/sp_player_paint_policy.h),
// the co-op tints of Campaign Reimagined: t2 red, t3 blue, t4 gold.
static const char* const kShimSettingsPlayerPaintValues[] = { "stock", "t2", "t3", "t4" };
static const char* const kShimSettingsPlayerPaintLabels[] =
    { "Stock", "Red", "Blue", "Gold" };
static const char* const kShimSettingsNetRouteValues[] = { "Stock", "Direct", "Relay" };
static const char* const kShimSettingsGovernorTuningValues[] = { "OpenShim", "Stock" };
static const char* const kShimSettingsUdpPortValues[] = { "0", "17770", "17771", "17772", "17773" };
static const char* const kShimSettingsUdpPortLabels[] = { "Automatic", "17770", "17771", "17772", "17773" };
static const char* const kShimSettingsRemoteSmoothingValues[] = { "0", "50", "100", "150", "200" };
static const char* const kShimSettingsRemoteSmoothingLabels[] = { "Off", "50 ms", "100 ms", "150 ms", "200 ms" };
static const char* const kShimSettingsScrapShadowValues[] = { "0", "50", "100", "150" };
static const char* const kShimSettingsScrapShadowLabels[] = { "Off", "Past 50 m", "Past 100 m", "Past 150 m" };
static const char* const kShimSettingsScrapDrawValues[] = { "0", "150", "250", "400" };
static const char* const kShimSettingsScrapDrawLabels[] = { "Off", "Past 150 m", "Past 250 m", "Past 400 m" };
static const char* const kShimSettingsShadowFarValues[] = { "256", "stock" };
static const char* const kShimSettingsShadowFarLabels[] = { "Full (256 m)", "Stock (128 m)" };
static const char* const kShimSettingsNetRouteLabels[] = { "Stock", "Prefer Direct", "Force Relay" };
static const char* const kShimSettingsTargetPolicyAltKeys[] = { "TargetReticle" };
static const char* const kShimSettingsReticleConvAltKeys[] = { "SmartReticleConvergence" };
static const char* const kShimSettingsScavengerAltKeys[] = { "ScavengerPathing" };
static const char* const kShimSettingsBindsUiAltKeys[] = { "CustomBindingUi" };
// [LocalDamage] Enabled is the older spelling; "Enabled" is also AutoSave's canonical key,
// and row keys must be unique, so the row writes HullScorch.
static const char* const kShimSettingsHullScorchAltKeys[] = { "Enabled" };
static const char* const kShimSettingsRendererValues[] = { "Auto", "DX11", "DX9" };
static const char* const kShimSettingsRendererLabels[] = { "Auto", "DirectX 11", "DirectX 9" };
static const char* const kShimSettingsRenderProfileValues[] = { "Retro", "Redux", "Enhanced" };
static const char* const kShimSettingsFovValues[] = { "0", "60", "70", "80", "90", "100", "110", "120" };
static const char* const kShimSettingsFovLabels[] = { "Stock (80)", "60", "70", "80", "90", "100", "110", "120" };
static const char* const kShimReticleStyles[] = { "Stock", "Cross", "Dot", "CrossDot" };
static const char* const kShimReticleStyleLabels[] = { "Stock", "Cross", "Dot", "Cross + Dot" };
static const char* const kShimReticleColors[] = { "White", "Green", "Cyan", "Amber" };
static const char* const kShimMeterColors[] = { "Default", "White", "Blue", "Green", "Cyan", "Amber", "Magenta", "Red", "Yellow" };
static const char* const kShimPaletteColors[] = { "Default", "White", "Blue", "Green", "Cyan", "Amber", "Magenta", "Red", "Yellow" };
static const char* const kShimPalettePresets[] = { "Stock", "Classic", "HighContrast" };
static const char* const kShimPalettePresetLabels[] = { "Stock", "Classic", "High Contrast" };
static const char* const kShimBackgroundOpacity[] = { "Default", "0", "25", "50", "75", "100" };
static const char* const kShimReticleSizes[] = { "75", "100", "150" };
static const char* const kShimReticleSizeLabels[] = { "Small", "Normal", "Large" };
static const char* const kShimReticleThickness[] = { "1", "2", "3" };
static const char* const kShimReticleThicknessLabels[] = { "Thin", "Normal", "Thick" };
static const char* const kShimReticleOpacity[] = { "50", "75", "100" };
static const char* const kShimReticleOpacityLabels[] = { "50%", "75%", "100%" };
static const char* const kShimDamageColors[] = { "Red", "Amber", "White", "Cyan", "Magenta", "Green", "Blue", "Yellow" };
static const char* const kShimFadeOpacities[] = { "0", "25", "50", "75" };
static const char* const kShimFadeOpacityLabels[] = { "Hidden", "25%", "50%", "75%" };
static const char* const kShimFadeDelays[] = { "1000", "2500", "5000" };
static const char* const kShimFadeDelayLabels[] = { "1 s", "2.5 s", "5 s" };
static const char* const kShimFadeDurations[] = { "0", "200", "500", "1000" };
static const char* const kShimFadeDurationLabels[] = { "Instant", "Fast", "Normal", "Slow" };
static const char* const kShimDamageDurations[] = { "300", "600", "1000" };
static const char* const kShimDamageDurationLabels[] = { "Short", "Normal", "Long" };
static const char* const kShimHitDurations[] = { "80", "120", "180", "250" };
static const char* const kShimHitDurationLabels[] = { "80 ms", "120 ms", "180 ms", "250 ms" };
// 0 disables the override and leaves the stock engine limit alone; the
// runtime clamps anything above 256, so 256 is the top of the ladder.
static const char* const kShimSettingsSoundChannelValues[] = { "0", "64", "128", "192", "256" };
static const char* const kShimSettingsSoundChannelLabels[] = { "Stock", "64", "128", "192", "256" };
// Redux ships 200. The runtime accepts any finite value in 1..10000
// from a hand-edited ini; these are the presets the page cycles.
static const char* const kShimSettingsReticleRangeValues[] = { "200", "300", "400", "500" };
static const char* const kShimSettingsReticleRangeLabels[] = { "Stock", "300", "400", "500" };

static const ShimSettingDescriptor g_ShimSettingsRegistry[] =
{
    { "Radar Fade", "Display", "RadarHudFade", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1, ShimSettingApplyGroup::ContextualHud,
      "Fade the cockpit radar as one group: backdrop, terrain lines, compass, contacts and command links. Native radar activity reveals it. Applies live." },
    { "Radar Idle", "Display", "RadarHudIdleOpacity", nullptr, 0,
      kShimFadeOpacities, kShimFadeOpacityLabels, 4, 1, ShimSettingApplyGroup::ContextualHud,
      "Radar opacity when idle. Hidden keeps native visibility, alerts and ping/audio handling active." },
    { "Radar Delay", "Display", "RadarHudFadeDelay", nullptr, 0,
      kShimFadeDelays, kShimFadeDelayLabels, 3, 1, ShimSettingApplyGroup::ContextualHud,
      "Hold after radar range/mode or target changes, a newly native-visible contact, active commands or native-visible recent-hit alerts." },
    { "Radar Speed", "Display", "RadarHudFadeDuration", nullptr, 0,
      kShimFadeDurations, kShimFadeDurationLabels, 4, 2, ShimSettingApplyGroup::ContextualHud,
      "Smooth fade duration for all cockpit radar layers, preserving selected tints and native alpha." },
    { "Keep Compass", "Display", "RadarCompassAlwaysVisible", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1, ShimSettingApplyGroup::ContextualHud,
      "Keep the four compass letters at native opacity while the rest of the radar fades. Off fades the compass with the radar." },
    { "Hull Fade", "Display", "HullHudFade", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1, ShimSettingApplyGroup::ContextualHud,
      "Fade the cockpit hull meter and its labels when idle. Relevant value changes reveal it; native critical warnings keep it visible. Applies live." },
    { "Hull Idle", "Display", "HullHudIdleOpacity", nullptr, 0,
      kShimFadeOpacities, kShimFadeOpacityLabels, 4, 1, ShimSettingApplyGroup::ContextualHud,
      "Idle opacity for the cockpit hull group. Hidden keeps native status and warning handling active." },
    { "Hull Delay", "Display", "HullHudFadeDelay", nullptr, 0,
      kShimFadeDelays, kShimFadeDelayLabels, 3, 1, ShimSettingApplyGroup::ContextualHud,
      "Full-opacity hold after hull activity or a critical warning clears." },
    { "Hull Speed", "Display", "HullHudFadeDuration", nullptr, 0,
      kShimFadeDurations, kShimFadeDurationLabels, 4, 2, ShimSettingApplyGroup::ContextualHud,
      "Smooth fade duration for cockpit hull artwork and labels; relevant activity reveals them immediately." },
    { "Ammo Fade", "Display", "AmmoHudFade", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1, ShimSettingApplyGroup::ContextualHud,
      "Fade the cockpit ammo meter and its labels when idle. Relevant value changes reveal it; native critical warnings keep it visible. Applies live." },
    { "Ammo Idle", "Display", "AmmoHudIdleOpacity", nullptr, 0,
      kShimFadeOpacities, kShimFadeOpacityLabels, 4, 1, ShimSettingApplyGroup::ContextualHud,
      "Idle opacity for the cockpit ammo group. Hidden keeps native status and warning handling active." },
    { "Ammo Delay", "Display", "AmmoHudFadeDelay", nullptr, 0,
      kShimFadeDelays, kShimFadeDelayLabels, 3, 1, ShimSettingApplyGroup::ContextualHud,
      "Full-opacity hold after ammo activity or a critical warning clears." },
    { "Ammo Speed", "Display", "AmmoHudFadeDuration", nullptr, 0,
      kShimFadeDurations, kShimFadeDurationLabels, 4, 2, ShimSettingApplyGroup::ContextualHud,
      "Smooth fade duration for cockpit ammo artwork and labels; relevant activity reveals them immediately." },
    { "Cmd Fade", "Display", "CommandHudFade", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1, ShimSettingApplyGroup::ContextualHud,
      "Fade the whole command interface: frame, icons, text and bars. Command input reveals it; an active selection or submenu keeps it visible. Applies live." },
    { "Cmd Idle", "Display", "CommandHudIdleOpacity", nullptr, 0,
      kShimFadeOpacities, kShimFadeOpacityLabels, 4, 0, ShimSettingApplyGroup::ContextualHud,
      "Command interface opacity when idle. Hidden removes its visuals until you use it again; its native input handling stays active." },
    { "Cmd Delay", "Display", "CommandHudFadeDelay", nullptr, 0,
      kShimFadeDelays, kShimFadeDelayLabels, 3, 1, ShimSettingApplyGroup::ContextualHud,
      "How long the command interface remains fully visible after command activity or closing a selection/submenu." },
    { "Cmd Speed", "Display", "CommandHudFadeDuration", nullptr, 0,
      kShimFadeDurations, kShimFadeDurationLabels, 4, 2, ShimSettingApplyGroup::ContextualHud,
      "Command interface fade duration. Sprite artwork and text use the same smooth opacity; command activity restores full opacity immediately." },
    { "Weapon Fade", "Display", "WeaponListFade", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1, ShimSettingApplyGroup::ContextualHud,
      "Fade the weapon list when idle; selection, loadout or ammo changes reveal it. Preserves native colors and layout. Applies live." },
    { "Weapon Idle", "Display", "WeaponListIdleOpacity", nullptr, 0,
      kShimFadeOpacities, kShimFadeOpacityLabels, 4, 1, ShimSettingApplyGroup::ContextualHud,
      "Opacity while this group is idle. Hidden reveals it again on relevant changes. Applies only when its Fade option is on." },
    { "Weapon Delay", "Display", "WeaponListFadeDelay", nullptr, 0,
      kShimFadeDelays, kShimFadeDelayLabels, 3, 1, ShimSettingApplyGroup::ContextualHud,
      "How long this group stays fully visible after activity, before fading toward its idle opacity." },
    { "Weapon Speed", "Display", "WeaponListFadeDuration", nullptr, 0,
      kShimFadeDurations, kShimFadeDurationLabels, 4, 2, ShimSettingApplyGroup::ContextualHud,
      "Smooth fade duration: Instant, Fast (200 ms), Normal (500 ms), Slow (1000 ms). Activity restores full opacity immediately." },
    { "Scrap Fade", "Display", "ScrapHudFade", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1, ShimSettingApplyGroup::ContextualHud,
      "Fade this meter when idle; current or maximum resource changes reveal it. Preserves native colors and layout. Applies live." },
    { "Scrap Idle", "Display", "ScrapHudIdleOpacity", nullptr, 0,
      kShimFadeOpacities, kShimFadeOpacityLabels, 4, 1, ShimSettingApplyGroup::ContextualHud,
      "Opacity while this group is idle. Hidden reveals it again on relevant changes. Applies only when its Fade option is on." },
    { "Scrap Delay", "Display", "ScrapHudFadeDelay", nullptr, 0,
      kShimFadeDelays, kShimFadeDelayLabels, 3, 1, ShimSettingApplyGroup::ContextualHud,
      "How long this group stays fully visible after activity, before fading toward its idle opacity." },
    { "Scrap Speed", "Display", "ScrapHudFadeDuration", nullptr, 0,
      kShimFadeDurations, kShimFadeDurationLabels, 4, 2, ShimSettingApplyGroup::ContextualHud,
      "Smooth fade duration: Instant, Fast (200 ms), Normal (500 ms), Slow (1000 ms). Activity restores full opacity immediately." },
    { "Pilot Fade", "Display", "PilotHudFade", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1, ShimSettingApplyGroup::ContextualHud,
      "Fade this meter when idle; current or maximum resource changes reveal it. Preserves native colors and layout. Applies live." },
    { "Pilot Idle", "Display", "PilotHudIdleOpacity", nullptr, 0,
      kShimFadeOpacities, kShimFadeOpacityLabels, 4, 1, ShimSettingApplyGroup::ContextualHud,
      "Opacity while this group is idle. Hidden reveals it again on relevant changes. Applies only when its Fade option is on." },
    { "Pilot Delay", "Display", "PilotHudFadeDelay", nullptr, 0,
      kShimFadeDelays, kShimFadeDelayLabels, 3, 1, ShimSettingApplyGroup::ContextualHud,
      "How long this group stays fully visible after activity, before fading toward its idle opacity." },
    { "Pilot Speed", "Display", "PilotHudFadeDuration", nullptr, 0,
      kShimFadeDurations, kShimFadeDurationLabels, 4, 2, ShimSettingApplyGroup::ContextualHud,
      "Smooth fade duration: Instant, Fast (200 ms), Normal (500 ms), Slow (1000 ms). Activity restores full opacity immediately." },
    { "Incoming Damage", "Display", "DamageIndicators", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1, ShimSettingApplyGroup::HudFeedback,
      "Arcs toward incoming weapon damage. One tick per recent attacker; repeated hits refresh its tick. Up to eight attackers. Cockpit/chase view; also online." },
    { "Damage Color", "Display", "DamageIndicatorColor", nullptr, 0,
      kShimDamageColors, kShimDamageColors, 8, 0, ShimSettingApplyGroup::HudFeedback,
      "Incoming-damage arc color, independent of reticle and hit-marker colors. Applies live." },
    { "Damage Size", "Display", "DamageIndicatorSize", nullptr, 0,
      kShimReticleSizes, kShimReticleSizeLabels, 3, 1, ShimSettingApplyGroup::HudFeedback,
      "Arc radius and thickness. Follows the game's native HUD scale. Applies live." },
    { "Damage Opacity", "Display", "DamageIndicatorOpacity", nullptr, 0,
      kShimReticleOpacity, kShimReticleOpacityLabels, 3, 1, ShimSettingApplyGroup::HudFeedback,
      "Maximum incoming-damage arc opacity. Smaller hits are softer; larger hits are brighter and thicker." },
    { "Damage Duration", "Display", "DamageIndicatorDuration", nullptr, 0,
      kShimDamageDurations, kShimDamageDurationLabels, 3, 1, ShimSettingApplyGroup::HudFeedback,
      "Hold then fade over 300, 600 or 1000 milliseconds. Arcs rotate with your view and disappear when changing units." },
    { "Kill Ticker", "Display", "KillTicker", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1, ShimSettingApplyGroup::HudFeedback,
      "Shows a short line such as -Tank or -Scout above your weapons when your hit is the one that "
      "destroys a non-allied unit or building. Visual only; all content and multiplayer. Applies live." },
    { "FPS Overlay", "Display", "FpsOverlay", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1, ShimSettingApplyGroup::RestartRequired,
      "Shows a small line in the top-right corner of the in-game HUD with the current and average "
      "frame rate, the 1% low, the worst frame and hitches per minute over the last 10 seconds. "
      "Display only; also online. Restart required." },
    { "Reticle Style", "Display", "ReticleStyle", nullptr, 0,
      kShimReticleStyles, kShimReticleStyleLabels, 4, 0, ShimSettingApplyGroup::HudFeedback,
      "Stock artwork, cross, dot, or cross plus dot at the stock aim point. Applies live. GOG 2.2.301." },
    { "Reticle Color", "Display", "ReticleColor", nullptr, 0,
      kShimReticleColors, kShimReticleColors, 4, 0, ShimSettingApplyGroup::HudFeedback,
      "Color of custom reticles and target-contact brackets; stock artwork keeps its own colors." },
    { "Reticle Size", "Display", "ReticleSize", nullptr, 0,
      k