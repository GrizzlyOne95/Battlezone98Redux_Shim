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
// Non-destructive action that leaves the screen: index 1 is never shown.
static const char* const kShimSettingsRunValues[] = { "Run", "Starting..." };
// Quality presets (bzr_options_quality_presets.inc, #1478). The Video row shows
// which preset the owned rows match; each preset row is a two-click action
// whose cell reads Active while the rows match it.
static const char* const kShimSettingsQualityStateValues[] = { "Low", "Medium", "High", "Ultra", "Custom" };
static const char* const kShimSettingsQualityApplyValues[] = { "Apply", "Confirm?", "Active" };
static const char* const kShimSettingsOnOffLabels[] = { "On", "Off" };
// [Display] MenuTextSize. The scale behind each value lives in
// include/ui_text_size_policy.h.
static const char* const kShimMenuTextSizeValues[] = { "Normal", "Large", "ExtraLarge" };
static const char* const kShimMenuTextSizeLabels[] = { "Normal", "Large", "Extra Large" };
// For keys that DISABLE a feature when 1: On writes 0.
static const char* const kShimSettingsInvertedOnOffValues[] = { "0", "1" };
static const char* const kShimSettingsLegacyTankAiValues[] = { "0", "1", "2" };
static const char* const kShimSettingsLegacyTankAiLabels[] = { "Off", "All teams", "AI teams only" };
static const char* const kShimSettingsTurboValues[] = { "0", "1", "2", "3" };
static const char* const kShimSettingsTurboLabels[] = { "Off", "All teams", "Enemy teams only", "My team only" };
// Index 1 (1.0) is stock and leaves the wrapper inert.
static const char* const kShimSettingsGameSpeedValues[] = { "0.5", "1.0", "1.5", "2.0", "3.0", "4.0" };
static const char* const kShimSettingsGameSpeedLabels[] = { "0.5x", "1x", "1.5x", "2x", "3x", "4x" };
// [Graphics] FrameLimit in frames per second. Index 0 (0) is off and leaves
// the frame loop alone.
static const char* const kShimSettingsFrameLimitValues[] = { "0", "30", "60", "90", "120", "144", "165", "240" };
static const char* const kShimSettingsFrameLimitLabels[] = { "Off", "30 fps", "60 fps", "90 fps", "120 fps", "144 fps", "165 fps", "240 fps" };
// K (deploy) and G (cloak) do nothing on foot; X and J are only RTS defaults.
// Avoid U, Y, O, M: gamekey.map has them (unally, ally, objectives, scores).
static const char* const kShimSettingsInspectKeyValues[] = { "off", "K", "G", "X", "J" };
static const char* const kShimSettingsInspectKeyLabels[] = { "Off", "K", "G", "X", "J" };
// Controller menu cursor speed (px/sec at 1080p) and stick deadzone percent.
// The strings match the ini defaults (900 / 20).
static const char* const kShimSettingsControllerSpeedValues[] =
    { "300", "450", "600", "900", "1200", "1600", "2200", "3000" };
static const char* const kShimSettingsControllerSpeedLabels[] =
    { "300", "450", "600", "900", "1200", "1600", "2200", "3000" };
static const char* const kShimSettingsControllerDeadzoneValues[] =
    { "5", "10", "15", "20", "25", "30", "40" };
static const char* const kShimSettingsControllerDeadzoneLabels[] =
    { "5%", "10%", "15%", "20%", "25%", "30%", "40%" };
// In-mission controller extras (#1476). Vibration writes a strength percent
// (0 = off); look sensitivity is a percent of the built-in stick speed.
static const char* const kShimSettingsControllerVibrationValues[] = { "0", "40", "70", "100" };
static const char* const kShimSettingsControllerVibrationLabels[] = { "Off", "Light", "Medium", "Strong" };
static const char* const kShimSettingsControllerLookValues[] =
    { "25", "50", "75", "100", "125", "150", "200", "300" };
static const char* const kShimSettingsControllerLookLabels[] =
    { "25%", "50%", "75%", "100%", "125%", "150%", "200%", "300%" };
static const char* const kShimSettingsControllerLayoutValues[] = { "default", "southpaw", "bumperjumper" };
static const char* const kShimSettingsControllerLayoutLabels[] = { "Default", "Southpaw", "Bumper Jumper" };
// Screen-space AO and Cinematic Look ([DX11Enhanced]). The strings match the
// ini defaults, and ShimSettingIndexFromText reads them numerically.
static const char* const kShimSettingsSsaoStrengthValues[] = { "0.5", "0.75", "1.0", "1.25", "1.5", "2.0" };
static const char* const kShimSettingsSsaoStrengthLabels[] = { "50%", "75%", "100%", "125%", "150%", "200%" };
static const char* const kShimSettingsSsaoSunValues[] = { "0.0", "0.15", "0.3", "0.5", "0.75", "1.0" };
static const char* const kShimSettingsSsaoSunLabels[] = { "0%", "15%", "30%", "50%", "75%", "100%" };
static const char* const kShimSettingsLookStrengthValues[] = { "0.25", "0.5", "0.75", "1.0" };
static const char* const kShimSettingsLookStrengthLabels[] = { "25%", "50%", "75%", "100%" };
static const char* const kShimSettingsLookSharpenValues[] = { "0.0", "0.2", "0.35", "0.5", "0.75", "1.0" };
static const char* const kShimSettingsLookSharpenLabels[] = { "Off", "20%", "35%", "50%", "75%", "100%" };
static const char* const kShimSettingsHdrBloomValues[] = { "0.0", "0.2", "0.35", "0.5", "0.75", "1.0" };
static const char* const kShimSettingsHdrBloomLabels[] = { "Off", "20%", "35%", "50%", "75%", "100%" };
static const char* const kShimSettingsRtsHoldValues[] = { "2", "1", "0" };
static const char* const kShimSettingsRtsHoldLabels[] = { "Key + Shift Menu", "Key Only", "Off" };
static const char* const kShimSettingsRtsAutoResupplyValues[] = { "3", "2", "1", "0" };
static const char* const kShimSettingsRtsAutoResupplyLabels[] = { "Ammo 50%, Hull 75%", "Ammo 25%, Hull 50%",
                                                                  "Ammo 0, Hull 25%", "Off" };
static const char* const kShimSettingsSquadFormationsValues[] = { "0", "1", "2", "3", "4", "5" };
static const char* const kShimSettingsSquadFormationsLabels[] = { "Off", "Wedge", "Line", "Box", "Column", "Echelon" };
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
static const char* const kShimSettingsCameraShakeValues[] = { "Stock", "Reduced", "Off" };
static const char* const kShimSettingsUnitVoValues[] = { "Normal", "Reduced", "None" };
static const char* const kShimSettingsTargetPolicyValues[] = { "Default", "NeutralOnly", "ExplicitOnly" };
static const char* const kShimSettingsTargetPolicyLabels[] = { "Stock", "Suppress Neutral", "Suppress All" };
static const char* const kShimSettingsRadarScaleValues[] =
    { "1.0", "1.25", "1.5", "1.75", "2.0" };
static const char* const kShimSettingsRadarScaleLabels[] =
    { "Stock", "125%", "150%", "175%", "200%" };
static const char* const kShimSettingsSatelliteValues[] =
    { "1.0", "1.5", "2.0", "3.0" };
static const char* const kShimSettingsSatelliteLabels[] =
    { "Stock", "1.5x", "2x", "3x" };
static const char* const kShimSettingsSatelliteTerrainValues[] = { "0", "1", "2" };
static const char* const kShimSettingsSatelliteTerrainLabels[] = { "Stock", "Dense Grid", "Shaded" };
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
// [Graphics] Brightness (#1473). 1.0 is no change; ShimSettingIndexFromText
// reads the strings numerically, and the runtime clamps to 0.5..2.0
// (include/dx11_brightness_policy.h).
static const char* const kShimSettingsBrightnessValues[] =
    { "0.7", "0.8", "0.9", "1.0", "1.1", "1.2", "1.3", "1.4", "1.5" };
static const char* const kShimSettingsBrightnessLabels[] =
    { "70%", "80%", "90%", "100%", "110%", "120%", "130%", "140%", "150%" };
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
// [Graphics] HdrOutputPaperWhite: nits given to SDR white under HDR Display Output.
static const char* const kShimSettingsHdrPaperWhiteValues[] = { "80", "100", "120", "150", "200", "250", "300", "400" };
static const char* const kShimSettingsHdrPaperWhiteLabels[] = {
    "80 nits", "100 nits", "120 nits", "150 nits", "200 nits", "250 nits", "300 nits", "400 nits" };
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
static const char* const kShimSettingsAntiAliasingValues[] = { "Auto", "Off", "FXAA", "MSAA2", "MSAA4", "MSAA8", "TAA" };
static const char* const kShimSettingsAntiAliasingLabels[] = { "Auto", "Off", "FXAA", "MSAA 2x", "MSAA 4x", "MSAA 8x", "TAA" };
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
static const char* const kShimColorVisionValues[] = { "Off", "Deuteranopia", "Protanopia", "Tritanopia" };
static const char* const kShimBackgroundOpacity[] = { "Default", "0", "25", "50", "75", "100" };
static const char* const kShimReticleSizes[] = { "75", "100", "150" };
static const char* const kShimReticleSizeLabels[] = { "Small", "Normal", "Large" };
static const char* const kShimReticleThickness[] = { "1", "2", "3" };
static const char* const kShimReticleThicknessLabels[] = { "Thin", "Normal", "Thick" };
static const char* const kShimReticleOpacity[] = { "50", "75", "100" };
static const char* const kShimSubtitleSizes[] = { "Normal", "Large", "Extra Large" };
static const char* const kShimReticleOpacityLabels[] = { "50%", "75%", "100%" };
static const char* const kShimDamageColors[] = { "Red", "Amber", "White", "Cyan", "Magenta", "Green", "Blue", "Yellow" };
static const char* const kShimFadeOpacities[] = { "0", "25", "50", "75" };
static const char* const kShimFadeOpacityLabels[] = { "Hidden", "25%", "50%", "75%" };
// The HUD Fading row sets every meter's Fade and Idle together
// (bzr_options_hud_fading.inc). Custom is a state it shows, not one it sets.
static const char* const kShimHudFadingValues[] = { "Off", "Subtle", "Hidden", "Custom" };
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
// [Audio] MasterVolume is a whole percentage. The runtime accepts any 0..100
// from a hand-edited ini; these are the stops the page cycles.
static const char* const kShimSettingsMasterVolumeValues[] =
    { "0", "10", "20", "30", "40", "50", "60", "70", "80", "90", "100" };
static const char* const kShimSettingsMasterVolumeLabels[] =
    { "0%", "10%", "20%", "30%", "40%", "50%", "60%", "70%", "80%", "90%", "100%" };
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
    { "Offline Messages", "Display", "OfflineDisplayMessage", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1, ShimSettingApplyGroup::HudFeedback,
      "Show Lua DisplayMessage() calls on the HUD in Instant Action and single-player offline mode, "
      "where the stock multiplayer message box does not exist. Visual only. Applies live." },
    { "FPS Overlay", "Display", "FpsOverlay", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1, ShimSettingApplyGroup::RestartRequired,
      "Shows a small line in the top-right corner of the in-game HUD with the current and average "
      "frame rate, the 1% low, the worst frame and hitches per minute over the last 10 seconds. "
      "Display only; also online. Restart required." },
    { "Photo Mode", "Display", "PhotoMode", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1, ShimSettingApplyGroup::LiveEngineToggle,
      "Offline single-player photo mode (Shift+F8): pauses simulation, detaches a free-fly camera "
      "(WASD/Q/E/mouse, wheel speed, RMB+wheel FOV, Z/X roll, H HUD, Tab controls bar, P PNG shot, "
      "Esc exit). Disabled in multiplayer. Applies live." },
    { "Reticle Style", "Display", "ReticleStyle", nullptr, 0,
      kShimReticleStyles, kShimReticleStyleLabels, 4, 0, ShimSettingApplyGroup::HudFeedback,
      "Stock artwork, cross, dot, or cross plus dot at the stock aim point. Applies live. GOG 2.2.301." },
    { "Reticle Color", "Display", "ReticleColor", nullptr, 0,
      kShimReticleColors, kShimReticleColors, 4, 0, ShimSettingApplyGroup::HudFeedback,
      "Color of custom reticles and target-contact brackets; stock artwork keeps its own colors." },
    { "Reticle Size", "Display", "ReticleSize", nullptr, 0,
      kShimReticleSizes, kShimReticleSizeLabels, 3, 1, ShimSettingApplyGroup::HudFeedback,
      "Scale of the custom cross/dot and contact brackets, following the game's UI scale. "
      "Hit markers have their own size. Applies live." },
    { "Reticle Thickness", "Display", "ReticleThickness", nullptr, 0,
      kShimReticleThickness, kShimReticleThicknessLabels, 3, 1, ShimSettingApplyGroup::HudFeedback,
      "Line thickness for custom reticles and feedback. Applies live." },
    { "Reticle Outline", "Display", "ReticleOutline", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1, ShimSettingApplyGroup::HudFeedback,
      "Dark outline for custom reticles and feedback, for contrast on bright terrain. Applies live." },
    { "Reticle Opacity", "Display", "ReticleOpacity", nullptr, 0,
      kShimReticleOpacity, kShimReticleOpacityLabels, 3, 2, ShimSettingApplyGroup::HudFeedback,
      "Opacity of the custom cross/dot and contact brackets. Hit markers have their own "
      "opacity; stock artwork is unchanged." },
    { "Reactive Reticle", "Display", "ReactiveReticle", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1, ShimSettingApplyGroup::HudFeedback,
      "Over a target, add brackets and contract a custom cross; tint red for enemies, green for "
      "allies. Neutral or disguised units keep your color. Visual only." },
    { "Weapon Range HUD", "Display", "ReticleWeaponRange", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1, ShimSettingApplyGroup::HudFeedback,
      "Show the active direct-fire weapon range in meters near the reticle (omits mortars and mines). Visual only." },
    { "Menu Text Size", "Display", "MenuTextSize", nullptr, 0,
      kShimMenuTextSizeValues, kShimMenuTextSizeLabels, 3, 0, ShimSettingApplyGroup::MenuAccessibility,
      "Enlarges the text on the OpenShim Options screens: row names, values and this box. Text that "
      "cannot fit its place stays at the largest size that does. Mission text follows the game's own "
      "HUD scale, not this row. Applies live; this box follows when the page is reopened. GOG 2.2.301." },
    { "Hit Markers", "Display", "HitMarkers", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1, ShimSettingApplyGroup::HudFeedback,
      "Ticks pop out when your weapon actually lowers health, larger when one shot hits several targets. "
      "None for zero damage, collisions, self hits or AI shots. Also runs online." },
    { "Marker Duration", "Display", "HitMarkerDuration", nullptr, 0,
      kShimHitDurations, kShimHitDurationLabels, 4, 1, ShimSettingApplyGroup::HudFeedback,
      "How long confirmed-hit ticks remain visible before fading. Applies live." },
    { "Marker Color", "Display", "HitMarkerColor", nullptr, 0,
      kShimReticleColors, kShimReticleColors, 4, 0, ShimSettingApplyGroup::HudFeedback,
      "Hit tick color, independent of reticle color. Applies live." },
    { "Marker Size", "Display", "HitMarkerSize", nullptr, 0,
      kShimReticleSizes, kShimReticleSizeLabels, 3, 1, ShimSettingApplyGroup::HudFeedback,
      "Hit tick scale, independent of reticle size. Applies live." },
    { "Marker Opacity", "Display", "HitMarkerOpacity", nullptr, 0,
      kShimReticleOpacity, kShimReticleOpacityLabels, 3, 2, ShimSettingApplyGroup::HudFeedback,
      "Hit tick opacity, independent of reticle opacity. Applies live." },
    { "Stock Shader", "Display", "StockReticleShader", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0, ShimSettingApplyGroup::HudFeedback,
      "Stock artwork on DX11: tint it red/green with Reactive Reticle and ripple its own art on hits. "
      "Off keeps stock colors with a sprite-only ripple. Applies live." },
    { "Scrap Color", "Display", "ScrapHudColor", nullptr, 0,
      kShimMeterColors, kShimMeterColors, 9, 0, ShimSettingApplyGroup::GlobalImprovement,
      "Scrap title/value color. Default preserves the selected Stock/Legacy palette. Layout and plates stay as selected." },
    { "Pilot Color", "Display", "PilotHudColor", nullptr, 0,
      kShimMeterColors, kShimMeterColors, 9, 0, ShimSettingApplyGroup::GlobalImprovement,
      "Pilot title/value color. Default preserves the selected Stock/Legacy palette. Independent of scrap color." },
    { "Base Palette", "Display", "HudColorPreset", nullptr, 0,
      kShimPalettePresets, kShimPalettePresetLabels, 3, 0, ShimSettingApplyGroup::HudPalette,
      "Base colors for Default rows. Classic: green/amber/red health, blue ammo. High Contrast: "
      "cyan/amber/magenta health, white ammo, darker radar. Explicit colors stay independent." },
    { "Color Vision", "Display", "HudColorVision", nullptr, 0,
      kShimColorVisionValues, kShimColorVisionValues, 4, 0, ShimSettingApplyGroup::HudPalette,
      "Recolors friendly, enemy and neutral blips and the health bars so they stay apart for that type "
      "of color vision. Deuteranopia and Protanopia use blue, yellow and red or amber; Tritanopia uses "
      "green, amber and red. Rows you set yourself keep your color." },
    { "Radar Backdrop", "Display", "RadarBackgroundOpacity", nullptr, 0,
      kShimBackgroundOpacity, kShimBackgroundOpacity, 6, 0, ShimSettingApplyGroup::HudPalette,
      "Radar backdrop opacity (percent). Default follows the base palette. Terrain lines and contacts remain visible independently." },
    { "Radar Lines", "Display", "RadarGridColor", nullptr, 0,
      kShimPaletteColors, kShimPaletteColors, 9, 0, ShimSettingApplyGroup::HudPalette,
      "Terrain grid tint. Native line opacity, radar geometry and contacts remain unchanged. Default follows the base palette." },
    { "Friendly Blips", "Display", "RadarFriendlyColor", nullptr, 0,
      kShimPaletteColors, kShimPaletteColors, 9, 0, ShimSettingApplyGroup::HudPalette,
      "Normal friendly radar contact tint. Native dimming and alpha animation remain; disguised or ambiguous identities retain native colors. Default follows the base palette." },
    { "Enemy Blips", "Display", "RadarEnemyColor", nullptr, 0,
      kShimPaletteColors, kShimPaletteColors, 9, 0, ShimSettingApplyGroup::HudPalette,
      "Normal enemy radar contact tint. Special alert markers retain their stock appearance. Default follows the base palette." },
    { "Neutral Blips", "Display", "RadarNeutralColor", nullptr, 0,
      kShimPaletteColors, kShimPaletteColors, 9, 0, ShimSettingApplyGroup::HudPalette,
      "Normal neutral radar contact tint. Contacts are only recolored when native identity is unambiguous. Default follows the base palette." },
    { "Hull Healthy", "Display", "HullHighColor", nullptr, 0,
      kShimPaletteColors, kShimPaletteColors, 9, 0, ShimSettingApplyGroup::HudPalette,
      "Cockpit health color at 50 percent or more. Native smoothing, fill and warnings remain. Default follows the base palette." },
    { "Hull Damaged", "Display", "HullMediumColor", nullptr, 0,
      kShimPaletteColors, kShimPaletteColors, 9, 0, ShimSettingApplyGroup::HudPalette,
      "Cockpit health color from 25 to below 50 percent. Thresholds remain native. Default follows the base palette." },
    { "Hull Critical", "Display", "HullLowColor", nullptr, 0,
      kShimPaletteColors, kShimPaletteColors, 9, 0, ShimSettingApplyGroup::HudPalette,
      "Cockpit health color below 25 percent. Thresholds remain native. Default follows the base palette." },
    { "Cockpit Ammo", "Display", "AmmoHudColor", nullptr, 0,
      kShimPaletteColors, kShimPaletteColors, 9, 0, ShimSettingApplyGroup::HudPalette,
      "Cockpit ammo bar and label tint. Shot-cost ticks and remaining-shots text keep their native colors. Default follows the base palette." },
    { "Unit Healthy", "Display", "UnitHealthHighColor", nullptr, 0,
      kShimPaletteColors, kShimPaletteColors, 9, 0, ShimSettingApplyGroup::HudPalette,
      "Command and selection health bars at 50 percent or more. Native recent-damage flashes remain. Default follows the base palette." },
    { "Unit Damaged", "Display", "UnitHealthMediumColor", nullptr, 0,
      kShimPaletteColors, kShimPaletteColors, 9, 0, ShimSettingApplyGroup::HudPalette,
      "Command and selection health bars from 25 to below 50 percent. Native recent-damage flashes remain. Default follows the base palette." },
    { "Unit Critical", "Display", "UnitHealthLowColor", nullptr, 0,
      kShimPaletteColors, kShimPaletteColors, 9, 0, ShimSettingApplyGroup::HudPalette,
      "Command and selection health bars below 25 percent. Native recent-damage flashes remain. Default follows the base palette." },
    { "Unit Ammo", "Display", "UnitAmmoColor", nullptr, 0,
      kShimPaletteColors, kShimPaletteColors, 9, 0, ShimSettingApplyGroup::HudPalette,
      "Command and selection ammo-bar fill color, independent of cockpit ammo. Default follows the base palette." },
    { "Empty Bars", "Display", "UnitEmptyColor", nullptr, 0,
      kShimPaletteColors, kShimPaletteColors, 9, 0, ShimSettingApplyGroup::HudPalette,
      "Unfilled portions of command and selection health/ammo bars. Does not affect cockpit textures. Default follows the base palette." },
    { "Field of View", "Display", "FieldOfView", nullptr, 0,
      kShimSettingsFovValues, kShimSettingsFovLabels, 8, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Cockpit and chase base FOV in degrees (4:3 reference); widescreen expands horizontally. "
      "Stock is 80. Satellite and target cameras keep their own angles. Restart required." },
    // Read once at startup by the backend seam (startup_backend_seam.cpp),
    // which rewrites Ogre.cfg's "Render System=" before the game reads it.
    // Stock builds its own renderer row and hides it (FUN_007AF4A0), so this
    // is the only in-game control. Auto writes nothing and keeps whatever
    // Ogre.cfg last held. Inert if [Startup] BackendTransport = 0.
    { "Renderer", "Graphics", "Renderer", nullptr, 0,
      kShimSettingsRendererValues, kShimSettingsRendererLabels, 3, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Graphics API the game starts on. Auto keeps the game's last choice. The Enhanced profile and the DX11 rows need DirectX 11. Restart required." },
    { "Render Profile", "Graphics", "RenderProfile", nullptr, 0,
      kShimSettingsRenderProfileValues, kShimSettingsRenderProfileValues, 3, 2,
      ShimSettingApplyGroup::RenderProfile,
      "Visual rendering policy: Redux (stock baseline), Enhanced, or Retro. Applies live." },
    // [DX11Enhanced] is the experimental DX11 pipeline. Both rows fail
    // closed when the key is absent, which is what keeps an install
    // that never opted into this ini on the stock path; the shipped
    // openshim.ini opts in explicitly.
    // [Graphics] AntiAliasing (anti_aliasing_policy.h) owns Ogre.cfg FSAA, [DX11Enhanced] FXAA
    // and [DX11Enhanced] TemporalAA, so no contradictory mix can be picked. Auto keeps the
    // legacy keys and Ogre.cfg as they are. FSAA is written at startup by the backend seam.
    { "Anti-Aliasing", "Graphics", "AntiAliasing", nullptr, 0,
      kShimSettingsAntiAliasingValues, kShimSettingsAntiAliasingLabels, 7, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Edge smoothing. FXAA is cheapest. MSAA 2x/4x/8x is the sharpest and costs the most. "
      "TAA (DX11 Enhanced with DX11 HDR & Bloom) also calms shimmer at a lower cost than MSAA. "
      "Auto keeps your current settings. Restart required." },
    // Absent key = off (DiagnosticSwitch::Requested), so defaultIndex 1 selects "0" (Off).
    { "DX11 Refraction", "DX11Enhanced", "SpecialRefraction", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Shimmer over cloaked (Phantom VIR) units and a red haze bubble around RED Field units, "
      "and a screen-edge cue in the cockpit when your own craft runs one. "
      "DX11 Enhanced only. Restart required." },
    // Absent key = off. Read per frame; the options apply re-reads them live.
    { "DX11 SSAO", "DX11Enhanced", "ScreenSpaceAO", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Screen-space ambient occlusion: darkens creases and contact points in ambient light. "
      "DX11 Enhanced only. Applies live." },
    { "SSAO Strength", "DX11Enhanced", "ScreenSpaceAOStrength", nullptr, 0,
      kShimSettingsSsaoStrengthValues, kShimSettingsSsaoStrengthLabels, 6, 2,
      ShimSettingApplyGroup::LiveEngineToggle,
      "How strongly ambient occlusion darkens ambient light. DX11 Enhanced only. Applies live." },
    { "SSAO Sunlight", "DX11Enhanced", "ScreenSpaceAODirect", nullptr, 0,
      kShimSettingsSsaoSunValues, kShimSettingsSsaoSunLabels, 6, 2,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Share of the occlusion applied to direct sunlight, so contact shadows still read on bright maps. "
      "0% darkens ambient light only. DX11 Enhanced only. Applies live." },
    { "DX11 Cinematic Look", "DX11Enhanced", "CinematicLook", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Filmic tone curve, per-world colour grade, local contrast and sharpening on the 3D scene. "
      "The HUD is not graded. DX11 Enhanced only. Applies live." },
    { "Look Strength", "DX11Enhanced", "CinematicLookStrength", nullptr, 0,
      kShimSettingsLookStrengthValues, kShimSettingsLookStrengthLabels, 4, 3,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Blend from the original image (0%) to the full Cinematic Look. DX11 Enhanced only. Applies live." },
    { "Look Sharpen", "DX11Enhanced", "CinematicSharpen", nullptr, 0,
      kShimSettingsLookSharpenValues, kShimSettingsLookSharpenLabels, 6, 2,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Sharpening applied with the Cinematic Look. DX11 Enhanced only. Applies live." },
    { "DX11 HDR & Bloom", "DX11Enhanced", "HdrPipeline", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::LiveEngineToggle,
      "FP16 linear HDR world rendering with 4-mip Dual-Kawase bloom and ACES Filmic tonemapping. "
      "The HUD is not tonemapped. DX11 Enhanced only. Applies live." },
    { "HDR Bloom", "DX11Enhanced", "HdrBloomStrength", nullptr, 0,
      kShimSettingsHdrBloomValues, kShimSettingsHdrBloomLabels, 6, 2,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Strength of the Dual-Kawase linear bloom when DX11 HDR & Bloom is enabled. "
      "DX11 Enhanced only. Applies live." },
    { "Volumetric Fog", "DX11Enhanced", "VolumetricFog", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::LiveEngineToggle,
      "3D froxel volumetric sunlight, headlights, and explosions in atmospheric fog, shadowed by terrain and units. "
      "Auto-off on airless worlds. Requires DX11 HDR & Bloom. DX11 Enhanced only. Applies live." },
    { "HDR Auto-Exposure", "DX11Enhanced", "HdrAutoExposure", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Smooth eye adaptation from scene brightness so dark worlds stay readable and bright worlds never blow out. "
      "Requires DX11 HDR & Bloom. DX11 Enhanced only. Applies live." },
    { "Screen-Space Reflections", "DX11Enhanced", "ScreenSpaceReflections", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Half-resolution glossy reflections on smooth Europa ice, flat plains, and metallic hulls. "
      "Requires DX11 HDR & Bloom. DX11 Enhanced only. Applies live." },
    { "HDR Sun Glow", "DX11Enhanced", "HdrSun", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Lets the sun disc bloom into a bright white core instead of a flat sprite. Requires DX11 HDR & Bloom. DX11 Enhanced only. Applies live." },
    { "Sun Light Shafts", "DX11Enhanced", "HdrLightShafts", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Soft light rays from the sun that streak past anything crossing it. Requires DX11 HDR & Bloom. DX11 Enhanced only. Applies live." },
    { "Heat Haze", "DX11Enhanced", "HdrHeatHaze", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Fire, explosions and engine glow make the air above them shimmer. Requires DX11 HDR & Bloom. DX11 Enhanced only. Applies live." },
    { "Horizon Fog Fade", "DX11Enhanced", "TerrainCullFade", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Distant hills fade fully into the fog before the draw distance cuts them off, instead of ending in stepped grey or dark cut-outs. Far units fog a little more. Requires DX11 HDR & Bloom. DX11 Enhanced only. Applies live." },
    { "Sky Horizon Haze", "DX11Enhanced", "SkyHorizonHaze", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Fades the sky into the fog colour near the horizon, so fogged hills blend into the sky on maps whose fog and sky colours differ. Requires DX11 HDR & Bloom. DX11 Enhanced only. Applies live." },
    { "Soft Particles", "DX11Enhanced", "SoftParticles", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Smoke, fire and explosion sprites fade where they meet the ground or a hull instead of cutting off in a hard line. DX11 Enhanced only. Restart required." },
    { "Soft Sun Flare Occlusion", "Display", "SunFlareSoftOcclusion", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "The sun flare fades smoothly as units or terrain cross the sun instead of popping on and off. Restart required." },
    // Absent key = off (DiagnosticSwitch::Requested), so defaultIndex 1 selects "0" (Off).
    { "DX11 Flip Model", "Graphics", "DxgiFlipModel", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Present through a flip-model swap chain with a frame-latency wait, to even out frame pacing. "
      "Experimental. DX11 windowed only. Restart required." },
    // HDR10 display output (#1481, dx11_hdr_output.cpp). Absent key = off. The
    // swap chain is chosen at startup, so the switch needs a restart; paper
    // white is read again on every options apply. HdrOutputPeak and
    // HdrOutputSdrGamma are ini-only.
    { "HDR Display Output", "Graphics", "HdrOutput", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Send the picture to an HDR display as HDR10: menus and HUD stay at paper white, and with DX11 HDR & Bloom "
      "the sun and explosions go brighter. Experimental. DX11 only, needs HDR turned on in Windows. "
      "Fullscreen becomes borderless. Restart required." },
    { "HDR Paper White", "Graphics", "HdrOutputPaperWhite", nullptr, 0,
      kShimSettingsHdrPaperWhiteValues, kShimSettingsHdrPaperWhiteLabels, 8, 4,
      ShimSettingApplyGroup::LiveEngineToggle,
      "How bright menus, the HUD and ordinary white are when HDR Display Output is on. "
      "Raise it in a bright room. Applies live." },
    // [Graphics] BorderlessFullscreen has no row here: it is the third value of
    // the stock Full Screen row (fullscreen_mode_choice.cpp).
    // Read once when the shadow far-distance detour installs; absent = 256 m.
    { "Shadow Distance", "Graphics", "ShadowFarDistance", nullptr, 0,
      kShimSettingsShadowFarValues, kShimSettingsShadowFarLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "How far sun shadows reach. Full covers the 256 m the shadow shader was built for; "
      "Stock clips at 128 m for slightly sharper near shadows. Restart required." },
    { "DX11 Local Lights", "DX11Enhanced", "EnhancedLightSelectionV2", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Contribution-ranked per-object local-light ordering. DX11 only. Restart required." },
    { "HD Terrain Tiles", "Terrain", "TerrainHdEnabled", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Full-resolution authored terrain tiles, with optional normal/specular maps, from a compatible "
      "pack. DX11 Enhanced only; other profiles keep the original atlas. Restart required." },
    { "Global CR Assets", "Mods", "GlobalCrAssets", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Use Campaign Reimagined's fixed models, textures, materials, shaders, rigs, and sounds "
      "across all single-player content (no CR ODFs, missions, or scripts). Active mods still win. "
      "Stands down in multiplayer unless all peers match with MP gates lifted. Restart required." },
    { "Workshop Auto-Download", "Mods", "GogWorkshopAutoDownload", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::ReadOnNextUse,
      "GOG only: automatically download missing Steam Workshop maps anonymously via SteamCMD "
      "when joining a lobby. Fetches SteamCMD from Valve on first use. Inactive on Steam builds." },
    { "Terrain Tessellation", "Terrain", "TerrainMicroRelief", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Experimental shallow ground relief. Visual only; collision is unchanged. "
      "DX11 only. Increases GPU cost. Restart required." },
    { "Live Terrain Paint", "Terrain", "TerrainPaintLive", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Generates HD terrain paint at load for maps with no pre-built entry. Needs HD Terrain Tiles "
      "and a pack with live recipes. DX11 Enhanced only. Visual only. Single player only. Restart required." },
    { "Ice Depth", "Terrain", "TerrainIceParallax", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Parallax depth on HD terrain ice layers only, with the ground seen through clear ice. Needs HD Terrain "
      "Tiles and a pack that marks its ice layers. DX11 Enhanced only. Visual only, so it also runs online. Restart required." },
    { "Terrain Self-Shadow", "Terrain", "TerrainPaintSelfShadow", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Sun shadows cast by the small rocks and ridges of HD terrain paint, within about 30 m. Needs HD "
      "Terrain Tiles and a pack with height. DX11 Enhanced only. Visual only. Increases GPU cost. Restart required." },
    { "Terrain Cavity Shading", "Terrain", "TerrainPaintCavity", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Darkens the hollows between rocks on HD terrain paint, within about 30 m. Needs HD Terrain Tiles "
      "and a pack with height. DX11 Enhanced only. Visual only. Increases GPU cost. Restart required." },
    { "Hull Scorch", "LocalDamage", "HullScorch", kShimSettingsHullScorchAltKeys, 1,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Charred, glowing hull marks where weapon hits land. DX11 Enhanced only. Applies live." },
    // [Graphics] CraftLights (#1592, craft_lights.cpp): read at mission start. Absent key = off.
    { "Craft Lights", "Graphics", "CraftLights", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::ReadOnNextUse,
      "A craft with nobody in it shows its running lights off. DX11 Enhanced, single player. "
      "Takes effect at the next mission start." },
    { "Sun Glare", "Display", "SunFlashbang", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Off suppresses the fullscreen white flash when looking near the sun. The sun disc and flare sprites are untouched. On is the stock flash." },
    { "Explosion Flash", "Display", "ExplosionFlash", nullptr, 0,
      kShimSettingsExplosionFlashValues, kShimSettingsExplosionFlashValues, 3, 0,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Stock: a nearby explosion turns the whole screen white for one frame. Soft keeps a faint flicker. Off removes it." },
    { "Damage Flash", "Display", "DamageFlash", nullptr, 0,
      kShimSettingsExplosionFlashValues, kShimSettingsExplosionFlashValues, 3, 0,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Stock: taking damage tints the whole screen red or orange. Soft makes the tint fainter. Off removes it." },
    // Changes only the drawn view, but shake weapons disturb aim on purpose, so
    // the feature gates itself to single player (#1477).
    { "Camera Shake", "Display", "CameraShake", nullptr, 0,
      kShimSettingsCameraShakeValues, kShimSettingsCameraShakeValues, 3, 0,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Reduced halves the screen shake from a hard collision, Off removes it. A Day Wrecker or Thumper ground "
      "wave, a big explosion nearby and an earthquake rock the craft itself: Reduced steadies the view halfway, "
      "Off as much as it can. Only the picture changes. Single player only. Applies live." },
    { "Attack Alert", "Display", "UnderAttackAlert", nullptr, 0,
      kShimSettingsUnderAttackValues, kShimSettingsUnderAttackValues, 3, 0,
      ShimSettingApplyGroup::UnderAttackAlert,
      "How often the under-attack growl can play: Normal (once a second at most), Minimal "
      "(once every 10 seconds at most) or None (never)." },
    { "Hop-Out Alert Fix", "General", "SuppressHopOutAttackAlert", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Suppress the stale under-attack growl that fires the instant you hop out. Audio only." },
    { "Target Popup", "Display", "TargetPolicy",
      kShimSettingsTargetPolicyAltKeys, 1,
      kShimSettingsTargetPolicyValues, kShimSettingsTargetPolicyLabels, 3, 0,
      ShimSettingApplyGroup::TargetReticle,
      "Stock pops up target info on anything you recently hit. Suppress Neutral stops that on neutral "
      "objects; Suppress All stops it everywhere, so it shows only for a target you select." },
    { "Legacy 1.5 HUD", "Display", "LegacyHud", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Draw the hull, ammo and weapon display, the radar backdrop, the target cam and the command panel with Battlezone 1.5's art and layout, "
      "with the 1.5 scrap/pilot gauge and the mission timer at the top center." },
    { "1998 Intro Cockpit", "Display", "IntroFilmCockpit", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Start with the cockpit from Battlezone's 1998 intro film in every craft: hull on the left bar, ammo on the right, "
      "scrap on the screen and the radar on its dish. Ctrl+\\ switches it at any time." },
    { "1998 Intro Clean View", "Display", "IntroFilmCleanView", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Hide the weapon list while the 1998 intro cockpit is up, for the film's empty view. The reticle stays." },
    // Local HUD geometry, so this one is not single-player only.
    { "Radar Size", "Display", "RadarSizeScale", nullptr, 0,
      kShimSettingsRadarScaleValues, kShimSettingsRadarScaleLabels, 5, 0,
      ShimSettingApplyGroup::GlobalImprovement,
      "Scale the cockpit radar. The projection re-anchors to the backdrop so the "
      "mesh and its underlay stay concentric." },
    { "Satellite Zoom", "SinglePlayer", "SatelliteZoomOut", nullptr, 0,
      kShimSettingsSatelliteValues, kShimSettingsSatelliteLabels, 4, 0,
      ShimSettingApplyGroup::GlobalImprovement,
      "How much further than stock the satellite view can pull out. Single player only." },
    { "Satellite Pan", "SinglePlayer", "SatellitePanSpeed", nullptr, 0,
      kShimSettingsSatelliteValues, kShimSettingsSatelliteLabels, 4, 0,
      ShimSettingApplyGroup::GlobalImprovement,
      "Satellite view pan speed, as a multiple of stock. Single player only." },
    // Absent or blank key = off.
    { "Inspect Weapon", "SinglePlayer", "WeaponInspectKey", nullptr, 0,
      kShimSettingsInspectKeyValues, kShimSettingsInspectKeyLabels, 5, 0,
      ShimSettingApplyGroup::RestartRequired,
      "On foot, standing still: press this key to look over your weapon. Needs a pilot with an inspect "
      "animation, as in Campaign Reimagined. Also online. Restart required." },
    // Display only: draws terrain the player already sees, so not gated online.
    { "Satellite Terrain", "Display", "SatelliteTerrainStyle", nullptr, 0,
      kShimSettingsSatelliteTerrainValues, kShimSettingsSatelliteTerrainLabels, 3, 0,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Satellite view terrain: the stock line grid, a denser grid in one dull green (no "
      "height or material shading), or the shaded terrain as in Battlezone II. Applies live." },
    { "Faction-Specific VFX", "Display", "FactionVfx", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::JetFlames,
      "Faction-colored engine flames, and per-faction construction and portal blobs. Flames apply now; blobs need a restart." },
    { "Unit Voices", "Display", "UnitVoFeedback", nullptr, 0,
      kShimSettingsUnitVoValues, kShimSettingsUnitVoValues, 3, 0,
      ShimSettingApplyGroup::UnitVo,
      "Unit voice feedback: Normal, Reduced chatter, or None." },
    { "Subtitles", "Display", "Subtitles", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1, ShimSettingApplyGroup::HudFeedback,
      "Shows the text of mission voice lines at the bottom of the HUD while they play. Built-in text covers "
      "the stock campaigns and training in English; a mod can add its own. Visual only. Applies live." },
    { "Subtitle Size", "Display", "SubtitleSize", nullptr, 0,
      kShimSubtitleSizes, kShimSubtitleSizes, 3, 0, ShimSettingApplyGroup::HudFeedback,
      "Text size of the subtitles. Normal follows the game's HUD scale, Large is one and a half times that, Extra Large is double. Applies live." },
    { "Subtitle Background", "Display", "SubtitleBackground", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0, ShimSettingApplyGroup::HudFeedback,
      "Puts a dark panel behind the subtitles so they stay readable over bright terrain. Applies live." },
    { "MP Vehicle Flags", "Display", "MultiplayerFlags", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Multiplayer vehicle flags: the selection screen and the in-match renderer. "
      "Leave off for BZP/BZP-T; their waiting room is faction-only. Restart required." },
    { "Menu Caching", "General", "FastMenuTransitions", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Instant Action, Multiplayer and Custom Campaigns open and close without reloading every "
      "material; content loads once, before the mission or in the game room. Restart required." },
    { "Sound Channels", "General", "SoundChannels", nullptr, 0,
      kShimSettingsSoundChannelValues, kShimSettingsSoundChannelLabels, 5, 4,
      ShimSettingApplyGroup::RestartRequired,
      "Voices that can play at once; Stock keeps Redux's 64. The 100-sound limit is "
      "separately raised to 512, whatever this is set to. Restart required." },
    { "Background Music", "General", "MusicGlobalFocus", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Keep the soundtrack playing and fed while the game is not the foreground window. Restart required." },
    { "Master Volume", "Audio", "MasterVolume", nullptr, 0,
      kShimSettingsMasterVolumeValues, kShimSettingsMasterVolumeLabels, 11, 10,
      ShimSettingApplyGroup::LiveEngineToggle,
      "One volume over music, effects, voices and videos, on top of the game's own three sliders. "
      "100% leaves the game untouched. Applies live." },
    { "Mono Audio", "Audio", "MonoAudio", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Plays the same sound in both ears, for one-sided hearing or a single speaker. Distance still "
      "changes loudness. Applies live; stereo effects already loaded follow on the next mission." },
    { "Custom Keybinds", "General", "CustomBindsUi",
      kShimSettingsBindsUiAltKeys, 1,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Replaces the stock Input options page with the key-binding editor. Turn Off to get the stock input menu back. Restart required." },
    { "Raw Mouse Input", "General", "RawMouseInput", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Reads the mouse as raw input, bypassing Windows pointer acceleration. Does not remove aim smoothing; see Input Smoothing. Restart required." },
    // DisableControlSmoothing is inverted: On (stock easing) writes 0; absent key = On.
    { "Input Smoothing", "General", "DisableControlSmoothing", nullptr, 0,
      kShimSettingsInvertedOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "On is stock eased input. Off makes steer, aim, throttle and strafe follow input directly, like BZ2's Control Smoothing Off. Affects mouse, keys and joystick. Restart required." },
    { "Per-Frame Mouse", "Experimental", "MouseEveryFrame", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Experimental. Apply mouse steer and aim every frame instead of 60 times a second, so aim keeps up with high refresh rates. Sensitivity is unchanged. Single player only. Restart required." },
    // Read once at startup; absent key = off, so defaultIndex 1 selects "0" (Off).
    { "Fog Wakes", "Experimental", "InteractiveFogWakes", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Experimental. Low-lying ground fog pools in hollows, and moving craft clear a trail through it that refills over about 10 s. DX11 Enhanced only. Visual only. Single player only. Restart required." },
    { "Material Guard", "General", "OgreMaterialCollisionGuard", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Survive duplicate Ogre material declarations that otherwise terminate the game. Restart required." },
    { "Map List Fixes", "General", "MapRefreshFixes", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Multiplayer map-list refresh and selection-preservation fixes. Restart required." },
    { "Briefing Pages", "Features", "BriefingPages", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::ReadOnNextUse,
      "Extra briefing pages with arrows for missions that ship them. Applies at the next briefing screen." },
    { "Database", "Features", "Database", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::ReadOnNextUse,
      "DATABASE button on Single Player: unit entries and campaign briefings. Applies next time Single Player is built." },
    { "Save List", "Features", "SaveList", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::ReadOnNextUse,
      "Load Game lists every save and can delete them; Save Game has 100 slots. Applies next time either screen opens." },
    { "Map Filters+", "General", "MapFilterExtras", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Create Game map list: Favorites, 5+ Players, Stock (BZ98/TRO), MPI, and CR Co-op filters, plus a search box. Restart required." },
    { "Map Mode Colors", "General", "MapListModeColors", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Color Create Game map list rows by game mode (Strategy, Deathmatch, KOTH, MPI). Restart required." },
    { "Editor Placement", "General", "EditorOverheadPlacementOrder", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "BZ 1.5 view order so object placement works in the running overhead view. Needs /edit. Restart required." },
    { "AutoSave", "AutoSave", "Enabled", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::AutoSave,
      "Rolling recovery save for single-player missions; manual saves remain your checkpoints." },
    { "AutoSave Interval", "AutoSave", "IntervalSeconds", nullptr, 0,
      kShimSettingsAutoSaveIntervalValues, kShimSettingsAutoSaveIntervalLabels, 5, 1,
      ShimSettingApplyGroup::AutoSave,
      "How often OpenShim refreshes the rolling AutoSave recovery slot." },
    // Absent key = on (autosave.cpp default 1), so defaultIndex 0 selects "1" (On).
    { "AutoSave Backups", "AutoSave", "BackupExisting", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::AutoSave,
      "Before OpenShim first replaces Save\\auto.sav, keep one copy of the file that was already there." },
    // Absent key = on (quicksave.cpp default 1), so defaultIndex 0 selects "1" (On).
    { "QuickSave Keys", "QuickSave", "QuickSaveEnabled", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::AutoSave,
      "Saves and loads a QuickSave slot in single-player missions (Ctrl+Home / Ctrl+End by default; rebind in Input > RTS Actions)." },
    { "Target Convergence", "SinglePlayer", "WeaponConvergence", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::GlobalImprovement,
      "Converges hardpoint shots on the locked target, for the player and all AI craft. Single player only." },
    { "Muzzle Flashes", "SinglePlayer", "MuzzleFlash", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Authored muzzle flash meshes and smoke/light effects from weapon ODFs. Needs mod assets and "
      "ODF setup; no generic fallback. Experimental GOG cannons; also online. Restart required." },
    { "Muzzle Recoil", "SinglePlayer", "MeshRecoil", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Authored barrel-node or animation recoil from craft ODFs. Needs model nodes/clips and ODF "
      "setup; clips need EXU. Experimental GOG cannons; also online. Restart required." },
    // Absent key = off, so defaultIndex 1 selects "0" (Off).
    { "Shell Casings", "General", "ShellCasings", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Eject brass casings from cannons, mortars and machine guns (visual only). A weapon ODF's casingType picks the casing or opts out. Restart required." },
    // Absent key = off, so defaultIndex 1 selects "0" (Off).
    { "Laser Sight", "General", "LaserSight", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::LiveEngineToggle,
      "A thin beam from your vehicle's selected cannon, mortar or rocket weapon to whatever it points at, up to 500 m (visual only). Off in multiplayer unless a mod allows it. Applies at once." },
    // Absent key = on (inverted env mapping OPENSHIM_DISABLE_SKINNED_GIBS), so defaultIndex 0 selects "1" (On).
    { "Person Gibs", "General", "SkinnedGibs", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "When a pilot or soldier is fully fragmented, replace the body chunks with limb gibs cut from "
      "the posed model (visual only). Restart required." },
    // Absent key = off (env mapping OPENSHIM_SKINNED_GIBS_GORE), so defaultIndex 1 selects "0" (Off).
    { "Person Gore", "General", "SkinnedGibsGore", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Adds micro-giblets, arterial mist, blood trails, and terrain-conforming blood splats/pools to "
      "Person Gibs deaths (visual only). Restart required." },
    // One row for three keys (see kShimChunkModePairedKeys). Absent keys read as
    // FractureOnePiece = 1, FracturePerPart = 0 and ChunkMeshes = any, which is
    // Whole Hull, so defaultIndex is 2. A mix no index matches shows Off.
    { "Destruction Chunks", "General", "FractureOnePiece", nullptr, 0,
      kShimChunkModeValues, kShimChunkModeLabels, 4, 2,
      ShimSettingApplyGroup::RestartRequired,
      "How destroyed craft and buildings break up (visual only). Stock throws the original model "
      "pieces with no cutting. Whole Hull also cuts single-piece models into capped chunks. Per "
      "Part also cuts parts shed before death and is always off in multiplayer. Restart required.",
      kShimChunkModePairedKeys, 2 },
    // Absent key = on, so defaultIndex 0 selects "1" (On).
    { "GPU Skinning", "Experimental", "GpuSkinning", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::ReadOnNextUse,
      "DX11 only: animate craft on the GPU instead of the CPU, freeing CPU time with many "
      "craft on screen. Edges may differ from stock by a fraction of a pixel. Next mission." },
    // Read when a mission starts; absent key = on, so defaultIndex 0 selects "1" (On).
    { "GPU Instancing", "Experimental", "GpuInstancing", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::ReadOnNextUse,
      "DX11 only, needs GPU Skinning: craft that share a mesh are drawn in one "
      "batch instead of one by one. Any fault turns it off until restart. Next mission." },
    // Read once at startup; absent key = on, so defaultIndex 0 selects "1" (On).
    { "Primary Monitor Fix", "Graphics", "D3D11PrimaryMonitor", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "DX11 only: open the game window on the Windows primary monitor instead of a "
      "side monitor. DX9 is untouched. Restart required." },
    // Read once at startup; absent key = on, so defaultIndex 0 selects "1" (On).
    { "Resolution Filter", "Graphics", "ResolutionListFilter", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Keep the Video options resolution list short: the current setting, the desktop size "
      "and common sizes matching the desktop's aspect. Restart required." },
    // Read once at startup; absent key = on, so defaultIndex 0 selects "1" (On).
    { "Resolution List", "Graphics", "ResolutionDropdown", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Left click on the Video options resolution opens a list to pick from instead of "
      "cycling. Right click keeps the stock behaviour. Restart required." },
    { "Reticle Convergence", "SinglePlayer", "PlayerReticleConvergence",
      kShimSettingsReticleConvAltKeys, 1,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::GlobalImprovement,
      "Converges your hardpoints on the crosshair line at the distance of the unit or ground under it; no target lock needed. Player only, single player only." },
    { "Reticle Range", "SinglePlayer", "SmartReticleRange", nullptr, 0,
      kShimSettingsReticleRangeValues, kShimSettingsReticleRangeLabels, 4, 3,
      ShimSettingApplyGroup::GlobalImprovement,
      "Smart-reticle targeting distance; Stock is Redux's 200. This value is single player "
      "and CR co-op only (per player); a mission calling EXU SetReticleRange (BZP, Reloaded) "
      "also sets it online." },
    // Opens the Customize Ship screen (customize_ship_screen.cpp). Legacy
    // [SinglePlayer] PlayerPaint = t2/t3/t4 values remain supported.
    { "Paint", "SinglePlayer", "PlayerPaint", nullptr, 0,
      kShimSettingsPlayerPaintValues, kShimSettingsPlayerPaintLabels, 4, 0,
      ShimSettingApplyGroup::CustomizeShip,
      "Open the Customize Ship screen to pick solid colors or camo patterns for all "
      "ships or individual craft and pilots (DX11 Enhanced High)." },
    // Absent key = off, so defaultIndex 1 selects "0" (Off).
    { "Smart Scavengers", "SinglePlayer", "SmartScavengerPathing",
      kShimSettingsScavengerAltKeys, 1,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Smarter scavenger pathing to scrap; built scavengers start at once and idle 0.5 s "
      "instead of 5 s; idle scavengers move out of your path. Single player only." },
    { "Turret AA Pitch", "SinglePlayer", "TurretAimPitch", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::GlobalImprovement,
      "Lets turrets aim higher than the stock pitch limit (0.5) so they can engage air targets. Single player only." },
    { "Jump-Snipe Crouch", "SinglePlayer", "JumpSnipeCrouch", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::GlobalImprovement,
      "Classic crouch while sniping mid-jump. Single player only." },
    // Ships off, so the default index is "Off" (1) -- what an absent
    // key does -- not what any preset happens to write.
    { "Ordnance Velocity", "SinglePlayer", "OrdnanceVelocityInheritance", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Shots inherit the shooter's velocity, and cannon lead compensates for it. "
      "Single player only." },
    // AI behaviour switches that change stock content without any
    // mission script, so they belong on the page rather than staying
    // ini-only. Each default index is what an ABSENT key does, which
    // is not the same as what a preset happens to ship.
    { "Legacy Tank AI", "SinglePlayer", "LegacyTankAi", nullptr, 0,
      kShimSettingsLegacyTankAiValues, kShimSettingsLegacyTankAiLabels, 3, 0,
      ShimSettingApplyGroup::GlobalImprovement,
      "1.4/TRO attack AI: units strafe their target; a unit shot while holding position "
      "retreats. All teams or AI only. Rocket tanks and turrets are unchanged. "
      "ODF legacyAI = 0 opts out. Single player only." },
    { "Howitzer Volley", "SinglePlayer", "AiWeaponMaskArtillery", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Artillery AI fires every hardpoint its weaponMask names as one volley instead of the "
      "first. A stock howitzer fires four rounds per cycle. Single player only." },
    // Read once at startup; absent key = off, so defaultIndex 1 selects "0" (Off).
    { "Howitzer Approach", "SinglePlayer", "HowitzerAttackApproach", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "An out-of-reach attack order makes your howitzer pack up, drive toward the target, "
      "then deploy and fire once in reach. Your team only. Single player only. Restart "
      "required." },
    // Read once at startup; absent key = off, so defaultIndex 1 selects "0" (Off).
    { "Legacy Cliff Avoidance", "SinglePlayer", "LegacyCliffAvoidance", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Units steer around cliffs as in version 1.4, so large units no longer jam in the narrow "
      "canyons of old maps. Single player only. Restart required." },
    // Read once at startup; absent key = on, so defaultIndex 0 selects "1" (On).
    { "Turret Attack Orders", "SinglePlayer", "TurretAttackOrders", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Your turret tanks accept ATTACK orders: they pack up, close in, deploy and fire. "
      "Your team only. Single player only. Restart required." },
    // Read once at startup; absent key = off, so defaultIndex 1 selects "0" (Off).
    { "Daywrecker Defence", "SinglePlayer", "DaywreckerDefence", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Units can be ordered to ATTACK an incoming enemy Daywrecker or Comet, and nearby units "
      "dodge it the way stock AI dodges ordnance. Single player only. Restart required." },
    // [Gameplay] NearestArmoryPods (nearest_armory.cpp).
    { "Nearest Armory Pods", "Gameplay", "NearestArmoryPods", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "With more than one Armory, repair and ammo pods come from the nearest free one instead of "
      "always the first. Single player and co-op maps only." },
    { "Depot Multi-Service", "SinglePlayer", "DepotMultiUnitService", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Hangars, Supply Depots, and Service Depots repair and reload all eligible friendly units "
      "in range each tick instead of one at a time. Single player only (or MP mission opt-in)." },
    { "AI Mine Volley", "SinglePlayer", "AiWeaponMaskMinelayer", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Minelayer AI honours weaponMask instead of hard-coding hardpoint 0. "
      "Single player only." },
    { "AI ODF Tuning", "SinglePlayer", "AiOdfGameplayTuning", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Honours the AI ODF keys engageRangeAI, weaponRangeMinAI, retargetPeriodAI and the "
      "scrap pathing weights; bombers get their weapon's range. Stock ODFs set none of "
      "these. Single player only." },
    // [Fixes] rather than [SinglePlayer], and it ships ON, so the
    // default index is "On" (0).
    { "AI Multi-Producer", "Fixes", "AiMultiProducerMakers", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::GlobalImprovement,
      "A built class gets every producer that can make it, not just the first one found. "
      "Single player only." },
    { "Attack Neutrals", "Gameplay", "AllowNeutralAttackOrders", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Allow explicit player attack orders against team-0 neutral objects. "
      "Diplomacy and autonomous targeting remain stock." },
    // [Gameplay], listed on the Gameplay page. Ships ON: default "On" (0).
    { "Rally Points", "Gameplay", "ProducerRallyPoints", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::GlobalImprovement,
      "Pick a Recycler or Factory, press V, aim, press Space to set its rally point (V "
      "cancels, Shift+V clears). Units drive there (not scavengers or constructors). "
      "Single player; co-op if allowed." },
    // [Gameplay], Controls page. Ships OFF: default "Off" (1).
    { "Auto Group", "Gameplay", "AutoGroupNewUnits", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "New Recycler or Factory units join an F1-F7 group: the first same-type group under "
      "10, else the first empty one. Scavengers, constructors and pilots are skipped. "
      "Single player only." },
    // [Gameplay]. Ships OFF: default "Off" (1).
    { "Extended Unit Cap", "Gameplay", "ExtendedUnitCap", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Build more than 10 Offense, Defense or Utility units: past a category's 10 slots, a "
      "unit builds only if it can join a same-type F1-F7 group under 10, or an empty one. "
      "Alt shows page 2 of the unit list. Turns Auto Group on too. Single player; in co-op "
      "the host's setting applies." },
    // [Gameplay], shown on the AI Behavior page (Gameplay is full). Both ship
    // OFF: default "Off" (1). team_regen.cpp; the speed and range dials
    // (PilotRegenSeconds, ScrapRegenSeconds, ScrapRegenGeyserRadius) are
    // ini-only.
    { "Pilot Regen", "Gameplay", "PilotRegen", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Pilots regenerate up to the team's pilot limit: one every 10 s per barracks "
      "(PilotRegenSeconds in openshim.ini). The AI gets it too. Single player only." },
    { "Scrap Regen", "Gameplay", "ScrapRegen", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Scrap regenerates up to the team's cap: one every 10 s per geyser a recycler, factory "
      "or armory of the team stands on (ScrapRegenSeconds, ScrapRegenGeyserRadius). The AI "
      "gets it too. Single player only." },
    // [Gameplay]. Ships OFF: default "Off" (1).
    { "Extended Building Cap", "Gameplay", "ExtendedBuildingCap", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Build past a structure type's team slots (power, comm, repair, supply, silo, barracks, "
      "gun tower). Extra structures carry no team slot; the engine's \"has a barracks, silo "
      "or pad\" checks also count them. Single player; in co-op the host's setting applies." },
    // [Gameplay]. Ships ON: default "On" (0).
    { "Group Member Menu", "Gameplay", "GroupMemberMenu", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::GlobalImprovement,
      "Press a group's F-key twice to list its units on keys 1-0. Ctrl turns Offense, "
      "Defense and Utility into \"All ...\"; with Extended Unit Cap, Ctrl+Offense selects "
      "grouped units. Single player only." },
    // [Gameplay]. Ships ON: default "On" (0).
    { "Group Strip", "Gameplay", "GroupStrip", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::GlobalImprovement,
      "Shows each F1-F7 group that has units in a strip beside the scrap and pilot gauge: "
      "key, live unit count and first unit's name (+ if types are mixed). Read only, so it "
      "works in multiplayer too." },
    // [Gameplay]. Ships OFF: default "Off" (1).
    { "BZ2 Control Scheme", "Gameplay", "Bz2ControlScheme", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Full Battlezone II / BZCC control scheme parity: 1 Recycler, 2 Factory, 3 Armory, "
      "4 Satellite, 5/` Navs; Offense/Defense/Utility/Constructor decoupled into F1-F10 "
      "(toggle add, Ctrl+F1-F10 move/split); BZ2 unit order slots; BZ2 keys from "
      "input_bz2.map (C deploy, K link, LeftShift multi-select), L headlights. "
      "Works in multiplayer and co-op; new units are auto-grouped in single player only. "
      "Switch back to Off at any time." },
    // [Gameplay]. Ships OFF: default "Off" (1).
    { "Command Pings", "Gameplay", "RtsCommandPings", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Each order draws a short ground ring: green where units go, red around an attack "
      "target (it follows), yellow for other orders. Only you see it, so it also works in "
      "multiplayer." },
    // [Gameplay], HUD page next to Command Pings. Ships OFF: default "Off" (index 1).
    { "Radar Pings", "Gameplay", "RtsRadarPings", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "The radar also shows a short fading ring at the position of each order you give, in "
      "the same colour as the ground ring. Orders beyond radar range show on the rim. Only "
      "you see it." },
    // [Gameplay]. Ships OFF: default "Off" (1).
    { "Artillery Range", "Gameplay", "RtsArtilleryRange", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Draws the maximum range around selected howitzers (not your own vehicle) and a ring "
      "at the aim point: green if one can reach it, red if none can. Only you see it, so it "
      "works in multiplayer too." },
    // Native range rings for the selected own units (rts_markers.cpp,
    // Docs/RTS_RANGE_RINGS.md). Local draw only. All rings ship OFF; the label row switches the ring names for every kind.
    { "Weapon Range", "Gameplay", "RtsWeaponRange", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Draws an orange ring on the ground at the direct-fire reach of each selected unit of "
      "yours (not your own vehicle), for as long as it is selected. Only you see it, so it "
      "also works in multiplayer." },
    { "Radar Range", "Gameplay", "RtsRadarRange", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Draws a mint ring on the ground at the scan range of each selected unit of yours that "
      "has radar (Recycler, Scavenger, turrets...). Only you see it." },
    { "Mine Range", "Gameplay", "RtsMineRange", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Shows the trigger radius of your team's proximity mines that lie near a selected unit "
      "of yours, as lime rings (the nearest 24). Only you see it." },
    { "Range Labels", "Gameplay", "RtsRangeLabels", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Writes the name of each range ring (Weapon Range, Radar Range, Mine Trigger) along the "
      "ring in its colour, on the side facing you. Only matters while a range ring is on." },
    { "Satellite Unit Ranges", "Gameplay", "SatelliteAllUnitRanges", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "In satellite view, draws a ring at the direct-fire reach of every armed unit you can "
      "see: green for yours, blue for allies, red for enemies, white for neutrals. Enemies "
      "only while your team detects them. Only you see it." },
    // [Gameplay] RTS command extras (rts_commands.cpp), on the Commands
    // pages. All ship OFF: default "Off" (1) / Hold "Off" (2).
    { "Remote Target", "Gameplay", "RtsRemoteTarget", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Shift+T targets your selected units one after another without changing the selection; "
      "B cycles the target through your buildings, newest first. Keys in Input > RTS Actions. "
      "Single player and co-op maps only; off on BZP maps." },
    { "Smart Command Menu", "Gameplay", "RtsSmartCommandMenu", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "A mixed selection keeps Hunt, Follow Close and Defend in the unit menu; each order goes "
      "only to the units that have it, and the others keep their orders. "
      "Single player and co-op maps only; off on BZP maps." },
    { "Smart Repair/Reload", "Gameplay", "RtsSmartRepairReload", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Get Repair and Get Reload show when any selected unit needs them, and go only to the "
      "units that do. Single player and co-op maps only; off on BZP maps." },
    // [Gameplay], AI Behavior page. Ships OFF: default "Off" (index 3).
    { "Auto Resupply", "Gameplay", "RtsAutoResupply", nullptr, 0,
      kShimSettingsRtsAutoResupplyValues, kShimSettingsRtsAutoResupplyLabels, 4, 3,
      ShimSettingApplyGroup::GlobalImprovement,
      "Depleted units get serviced on their own: a unit standing still for a minute calls an "
      "Armory pod; an idle unit under fire walks to the nearer repair or supply depot. Player "
      "and AI teams alike. The setting is the reload / repair threshold. Single player; in "
      "co-op the host turns it on and each player's level applies to their own units." },
    { "Area Select", "Gameplay", "RtsAreaSelect", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "X adds your units of the same type as the one under the reticle (else the first selected) "
      "within 100 m to the selection; Shift+X within 200 m. Single player and co-op maps only; "
      "off on BZP maps." },
    { "Hold", "Gameplay", "RtsHold", nullptr, 0,
      kShimSettingsRtsHoldValues, kShimSettingsRtsHoldLabels, 3, 2,
      ShimSettingApplyGroup::GlobalImprovement,
      "Z holds the selected units in place. With Shift held the Defend entry reads Hold and does "
      "the same; turn that off if Shift+number is bound elsewhere. Single player only." },
    // Ships OFF: new key actions (Numpad 1/2/3/5).
    { "Quick Commands", "Gameplay", "RtsQuickCommands", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Numpad 1, 2, 3 and 5 order the selected units: Follow Me, Defend Me, Attack My "
      "Target (your locked target) and Stop. Rebind under Input > RTS Actions. Needs "
      "NumLock. Single player only." },
    // Ships OFF: new gameplay (persons take orders).
    { "Person Orders", "Gameplay", "RtsPersonOrders", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Select your soldiers and pilots on foot with the reticle, X or J and order them to Go To, "
      "Follow, Attack or Defend. A pilot sent to an empty craft gets in. Single player only." },
    // Ships OFF: new gameplay (gun towers take orders).
    { "Gun Tower Orders", "Gameplay", "RtsGunTowerOrders", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Select your gun towers with the reticle or in the satellite view and order them to attack "
      "an enemy. Single player only." },
    { "Build at Nav", "Gameplay", "RtsBuildAtNav", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "With a building picked on a selected Construction Rig, Go To Nav reads Build at Nav: the rig "
      "builds it at the nav you pick, facing your way. A spot it cannot build on buzzes and keeps "
      "the selection. Single player and co-op maps only; off on BZP maps." },
    // RTS placement aids (rts_placement.cpp, drawn by rts_markers.cpp), same
    // subpage. All ship OFF.
    { "Build Ghost", "Gameplay", "RtsBuildGhost", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Placing a building shows a see-through copy where it will stand: green if good, "
      "yellow without power, red if blocked. With Build at Nav, the Go To Nav list shows it "
      "at every nav. Only you see it." },
    { "Pending Build Ghost", "Gameplay", "RtsPendingBuildGhost", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "A dim see-through copy of each building your Construction Rigs have been ordered to "
      "build stands where it will go, from the order until construction starts. Only you see "
      "it." },
    { "Power Range", "Gameplay", "RtsPowerRange", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "While you place a building that needs power (gun towers, the Comm Bunker), the reach of "
      "every allied power plant shows as a ring on the ground. Only you see it." },
    { "Strict Power Placement", "Gameplay", "RtsStrictPowerPlacement", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "A gun tower, Comm Bunker or shield tower can only be placed where the building itself, "
      "not just part of it, sits inside an allied power plant's reach with a metre to spare, so "
      "a tower built at the edge never ends up unpowered. Power Range rings shrink to match." },
    { "Waypoint Lines", "Gameplay", "RtsWaypointLines", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Selected units show a line on the ground to where their current order takes them, and a "
      "fainter one on to their next order. Only you see it." },
    // Ships OFF: an extra HUD overlay.
    { "Producer Badges", "Gameplay", "RtsProducerBadges", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Your Recycler, Factories, Armories and Construction Rigs show the name of what they are "
      "building and its build percent above them. Only you see it." },
    // Ships OFF: the key (RtsIdleUnitKey) is always available; this only adds the sound.
    { "Idle Unit Alert", "Gameplay", "RtsIdleUnitAlert", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Plays a short sound when one of your units finishes its orders and goes idle, at most "
      "once every 5 seconds. J selects the next idle unit; Shift+J selects them all." },
    // Ships OFF: an extra voice line.
    { "Ammo Alert", "Gameplay", "RtsAmmoAlert", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Plays the out-of-ammo voice line when one of your armed units drops under 5% ammo, at most "
      "once every 30 seconds." },
    // Ships OFF: an extra voice line.
    { "Scrap Full Alert", "Gameplay", "RtsScrapFullAlert", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Plays the scrap-full voice line when your scrap reaches its maximum, at most once every "
      "60 seconds. Silent when a mission starts full." },
    // Ships OFF: a new key action (Shift+C in the satellite view).
    { "Satellite Follow", "Gameplay", "RtsFollowCamera", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "In satellite view, Shift+C keeps the view centred on your first selected unit (or "
      "your vehicle) as it moves; Shift+C again or leaving satellite view stops it. Only "
      "your camera moves." },
    { "Attack Marks", "Gameplay", "RtsAttackMarks", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "A pulsing red ring shows around each of your units and buildings for 2 seconds after an "
      "enemy hits it, the same window the radar blip flashes. Only you see it." },
    { "Queue Orders", "Gameplay", "RtsOrderQueue", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Hold Shift: the Space and Alt command labels read Queue plus the order, and the key "
      "adds it to the end of each selected unit's queue (8 deep) instead of replacing its "
      "orders. Single player only." },
    { "Attack-Move", "Gameplay", "RtsAttackMove", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Hold Ctrl while issuing a ground Go To order (Space) to Attack-Move: units engage "
      "enemies along the route and resume moving when clear. Single player / MP gate lift." },
    { "Squad Formations", "Gameplay", "SquadFormations", nullptr, 0,
      kShimSettingsSquadFormationsValues, kShimSettingsSquadFormationsLabels, 6, 0,
      ShimSettingApplyGroup::GlobalImprovement,
      "Structured squad formations for Follow groups and multi-unit Go To / Attack-Move "
      "destination fan-out. Single player / MP gate lift." },
    { "Squad Combat AI", "Gameplay", "SquadCombatAi", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Spreads attackers into a firing arc around targets and side-steps laterally when "
      "friendly-fire checks block a shot. Single player / MP gate lift." },
    { "Squad Focus Fire", "Gameplay", "SquadFocusFire", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Player combat squads prefer enemies already targeted by nearby squadmates instead "
      "of splitting fire. Single player / MP gate lift." },
    { "Scav Threat Avoid", "Gameplay", "ScavengerThreatAvoidance", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Scavengers remember danger zones after taking fire, retreat proactively from nearby "
      "enemies, and avoid scrap in danger zones. Single player / MP gate lift." },
    { "Smart Stuck Escape", "Gameplay", "SmartStuckRecovery", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Replaces blind straight-back reversing on rock wedges with escalating turn/strafe "
      "escape arcs and blacklists wedged scrap. Single player / MP gate lift." },
    { "Build Queue", "Gameplay", "RtsBuildQueue", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Picking an item while your Recycler or Factory is busy queues it (10 deep) to build "
      "in order. Shift+pick removes the last queued copy. Scrap is charged as each item "
      "starts. Single player only." },
    { "Unit Loadouts", "Gameplay", "UnitLoadouts", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "Alt+pick a unit in a Recycler or Factory menu to choose Armory weapons; "
      "each changed slot adds its Armory price. This mission only. Needs [ProducerBuildMenus] "
      "Enabled = 1. Single player only." },
    { "Global Turbo", "SinglePlayer", "Turbo", nullptr, 0,
      kShimSettingsTurboValues, kShimSettingsTurboLabels, 4, 0,
      ShimSettingApplyGroup::GlobalTurbo,
      "Turbo available on drivable units of all teams, enemy teams only or your team only. "
      "A mission script's turbo setting wins. Single player, plus CR co-op where the host "
      "value is broadcast to every peer (2/3 run as every team)." },
    { "No Damage Slowdown", "SinglePlayer", "NoDamageSlowdown", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::NoDamageSlowdown,
      "Damaged vehicles keep full speed, acceleration and turning, as in BZ 1.4 and earlier. "
      "Affects all units. Single player only." },
    // Read live by precise_timestep.cpp's SetLoopTimes wrapper.
    { "Game Speed", "SinglePlayer", "GameSpeed", nullptr, 0,
      kShimSettingsGameSpeedValues, kShimSettingsGameSpeedLabels, 6, 1,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Run single-player missions slower or faster than real time. Below about 20 fps at 4x "
      "the game runs slower than chosen. Single player only." },
    { "Satellite Fog", "SinglePlayer", "SatelliteVisibilityFix", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::LiveEngineToggle,
      "In satellite view, hide enemies your team has not lit up, as BZ 1.5 did. Also applies "
      "online, where you then see less than players without it." },
    { "Brightness", "Graphics", "Brightness", nullptr, 0,
      kShimSettingsBrightnessValues, kShimSettingsBrightnessLabels, 9, 3,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Brightens or darkens the 3D scene. 100% is the game's own image. The HUD and menus "
      "are not changed. DirectX 11 only. Applies live." },
    { "Player Headlight", "SinglePlayer", "Headlights", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::Headlights,
      "Headlight on your vehicle." },
    { "Headlight Power", "SinglePlayer", "HeadlightBrightness", nullptr, 0,
      kShimSettingsHeadlightBrightnessValues, kShimSettingsHeadlightBrightnessLabels, 5, 2,
      ShimSettingApplyGroup::Headlights,
      "Player-vehicle headlight intensity relative to stock. Applies live." },
    { "AI Headlights", "SinglePlayer", "OtherHeadlights", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::Headlights,
      "AI vehicles run headlights too." },
    { "Headlight Color", "SinglePlayer", "HeadlightColor", nullptr, 0,
      kShimSettingsHeadlightColorValues, kShimSettingsHeadlightColorValues, 12, 0,
      ShimSettingApplyGroup::Headlights,
      "Headlight beam color; Rainbow cycles through colors." },
    { "Headlight Beam", "SinglePlayer", "HeadlightBeam", nullptr, 0,
      kShimSettingsCraftHeadlightBeamValues, kShimSettingsCraftHeadlightBeamValues, 4, 0,
      ShimSettingApplyGroup::Headlights,
      "Headlight beam shape: Stock, Focused (narrow), Wide, or Natural (softer, shorter reach)." },
    { "Headlight Reach", "SinglePlayer", "HeadlightReach", nullptr, 0,
      kShimSettingsHeadlightReachValues, kShimSettingsHeadlightReachLabels, 6, 0,
      ShimSettingApplyGroup::Headlights,
      "How far the headlight carries: half strength at a quarter of this distance. Automatic is 120 m for Natural and the game's own long curve otherwise." },
    // Pilot flashlight. Not a stock light: no pilot skeleton has an
    // hlgt bone, so OpenShim creates this one on the pilot's own scene
    // node and destroys it when the player boards or the world ends.
    // Default off, so the default index is "Off" (1), matching what an
    // absent key does.
    { "Pilot Flashlight", "SinglePlayer", "PilotFlashlight", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::PilotFlashlight,
      "Flashlight on your pilot while on foot." },
    { "Pilot Light Color", "SinglePlayer", "PilotFlashlightColor", nullptr, 0,
      kShimSettingsHeadlightColorValues, kShimSettingsHeadlightColorValues, 12, 0,
      ShimSettingApplyGroup::PilotFlashlight,
      "Pilot flashlight color; Rainbow cycles through colors." },
    { "Pilot Light Beam", "SinglePlayer", "PilotFlashlightBeam", nullptr, 0,
      kShimSettingsHeadlightBeamValues, kShimSettingsHeadlightBeamValues, 3, 0,
      ShimSettingApplyGroup::PilotFlashlight,
      "Pilot flashlight beam shape: Stock, Focused (narrow), or Wide." },
    // [Fixes]: confirmed Redux engine defects. All seven default ON and
    // normal single-player play wants them on -- they are switches so a
    // suspected regression is bisectable. Each one changes simulation
    // behaviour and none is negotiated with peers, so all seven stand
    // down for the duration of a network game and a mixed OpenShim /
    // stock lobby stays behaviourally identical.
    { "Background Mouse", "Fixes", "UnfocusedMouseRelease", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Stop Redux clipping and re-centring the mouse while it is minimized or in the background. Restart required." },
    // Absent key = off, so defaultIndex 1 selects "0" (Off).
    { "Run in Background", "Testing", "RunInBackground", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Keep a single-player windowed game running while it is unfocused, without taking the mouse. "
      "Inert in fullscreen and network games. Restart required." },
    { "Thread Scheduling", "Fixes", "ThreadScheduling", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Give the frame thread MMCSS Games priority and opt out of Windows power throttling. Restart required." },
    // Written into Ogre.cfg's VSync lines at the next start by the bootstrap
    // (startup_backend_seam.cpp). Absent key = Ogre.cfg left alone, which is
    // On for an untouched install, so defaultIndex 0 selects "1" (On). The
    // row does not read Ogre.cfg: with the key absent it shows On even when
    // Ogre.cfg was hand-edited to VSync=No.
    { "VSync", "Graphics", "VSync", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Wait for the monitor's refresh before showing each frame. Off removes that wait: lower input "
      "delay and a higher frame rate, with possible tearing. DX9 and DX11. Restart required." },
    // Read live by frame_limiter.cpp's renderOneFrame wrapper.
    { "Frame Limit", "Graphics", "FrameLimit", nullptr, 0,
      kShimSettingsFrameLimitValues, kShimSettingsFrameLimitLabels, 8, 0,
      ShimSettingApplyGroup::LiveEngineToggle,
      "Cap the frame rate to save power, heat and fan noise, or to hold a steady rate below the "
      "monitor's refresh. Menus and missions, also online. DX9 and DX11. Applies live." },
    { "Vehicle Geometry", "SinglePlayer", "VehicleGeometryContact", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Experimental vehicle contact against legacy hull geometry. All supported vehicles; single player, GOG only. Restart required." },
    // Read once at startup; absent key = off, so defaultIndex 1 selects "0" (Off).
    { "Mesh-Accurate Hits", "SinglePlayer", "MeshAccurateHits", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Trial. Shots hit a craft's real mesh: a shot that passes between parts misses and keeps "
      "flying. Single player, GOG only. Restart required." },
    // Read once at startup; absent key = off, so defaultIndex 1 selects "0" (Off).
    { "Mesh-Accurate Impacts", "Display", "MeshAccurateImpacts", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Impact sparks and explosions are drawn where a shot meets the hull, not on the hit "
      "sphere. Damage is unchanged. Single player, GOG only. Restart required." },
    { "APC Allied Deploy", "Fixes", "ApcAlliedTargetDeploy", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "With an allied unit targeted, an APC still deploys its soldiers near valid enemies "
      "instead of ignoring the order. Stock deploys only on an enemy target. Single player "
      "only. Restart required." },
    { "Splinter Fix", "Fixes", "SplinterUndead", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Stop a destroyed splinter from spawning payload ordnance. Single player, and multiplayer while Splinter Sync is on. Restart required." },
    // [Fixes] PodWaitFix: ships OFF (default "Off", index 1); live toggle.
    // service_pod_wait.cpp.
    { "Pod Wait Fix", "Fixes", "PodWaitFix", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "A unit waiting for an Armory repair or ammo pod no longer spins in place: it is free while "
      "the pod flies and drives onto it when it lands. Single player; co-op follows the host." },
    // [Fixes] AiMapCellSpots and AiSkipUnbuildableItems: ship OFF; live
    // toggles. gated_stock_fixes.cpp.
    { "AI Map Spots Fix", "Fixes", "AiMapCellSpots", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "AI squads, patrols and turrets go to the spots the AI checked instead of one corner of each "
      "map cell, and blocked cells are left out. Single player; co-op follows the host." },
    { "AI Build Plan Fix", "Fixes", "AiSkipUnbuildableItems", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::GlobalImprovement,
      "An AI factory keeps building when its plan asks for a unit the team can no longer make, "
      "for example after its Recycler died. Single player; co-op follows the host." },
    { "Howitzer Fix", "Fixes", "HowitzerUndeployedRetaliation", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Stop an undeployed howitzer counter-sniping its attacker. Single player only. Restart required." },
    { "Sniper Eject Aim", "Fixes", "SniperEjectAimFix", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Keep an ejected or tilted pilot's shot on the reticle. Single player only. Restart required." },
    { "Tug Cargo Deploy", "Fixes", "TugCargoPostLoad", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Arm the stock deploy transition after a tug loads cargo. Single player only. Restart required." },
    { "Recycle Fix", "Fixes", "ConstructorRecycleStaleTarget", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Free a constructor left deployed when another recycles its target first. Single player only. Restart required." },
    { "Build Order Fix", "Fixes", "ConstructorBuildOrderFix", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Stop a constructor jumping off across the map, or the game crashing, when you pick a "
      "building while it is still moving. Single player only. Restart required." },
    { "Precise Timestep", "Fixes", "PreciseTimestep", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Step the simulation by the measured frame time, not whole milliseconds. Single player only. Restart required." },
    { "Music Track Start", "Fixes", "MusicSingleFill", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Decode a new music track's first buffer once instead of twice, shortening the hitch at each track change. Restart required." },
    { "Music Refill", "Fixes", "MusicRefillCatchUp", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Keep music refills level with playback so missed buffer updates cannot replay stale audio (the skip like a scratched CD). Restart required." },
    { "Menu Narration", "General", "MenuNarration", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1, ShimSettingApplyGroup::MenuAccessibility,
      "Reads the OpenShim Options screens aloud with the Windows voice: the page name, the row under "
      "the pointer or controller focus with its value and description, and each change. Silent where "
      "no Windows speech voice is installed. Applies live." },
    { "Builder Cleanup", "Fixes", "ConstructorRemoteBuild", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Clear a dead constructor's remote build state. Single player only. Restart required." },
    { "Craft Culling", "Fixes", "RestoreCraftBounds", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Give craft their real bounding boxes so off-screen and distant craft are "
      "skipped by the camera and shadows. Rendering only. Restart required." },
    { "Fog Culling", "Fixes", "FogDistanceCull", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Skip drawing objects and particles that sit wholly inside the fully fogged distance. "
      "Rendering only. Restart required." },
    { "Distant Animation LOD", "Fixes", "AnimationRateLod", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Update skeletal animations at half rate past 80 m and quarter rate past 150 m, "
      "and throttle off-screen bone pose syncing to save CPU in large battles. Rendering only. Restart required." },
    { "Half-Rate Far Shadows", "Fixes", "HalfRateFarShadows", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Update mid shadows at half rate and far shadows at quarter rate while keeping near "
      "shadows at full rate. Cuts shadow-pass CPU cost by about 42% in busy battles. Rendering only. Restart required." },
    { "Skip Debris Shadows", "Fixes", "SkipDebrisShadows", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Stop destruction chunks, shell casings and gibs from casting shadows to save CPU "
      "during heavy explosions. Rendering only. Restart required." },
    { "Skip Non-Glowing Bloom", "Fixes", "SkipNonEmissiveGlow", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Skip drawing meshes with no glowing material in the bloom pass to cut draw calls in busy "
      "fights. Distant glow may occasionally show through unlit hulls. Rendering only. Restart required." },
    { "Effect Batching", "Fixes", "DynamicGeometryPieceReuse", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Add smoke, fire and tracer sprites to the current batch when they would be "
      "merged into it anyway, instead of opening a new one. Same pixels, less CPU. Restart required." },
    { "Effect Sort", "Fixes", "DynamicGeometryFastSort", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Sort effect-sprite batches without calling into Ogre for every compare. "
      "Same order, same pixels. Restart required." },
    { "Scrap Shadows", "Fixes", "ScrapShadowDistance", nullptr, 0,
      kShimSettingsScrapShadowValues, kShimSettingsScrapShadowLabels, 4, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Stop scrap pieces beyond this distance from casting shadows. Scrap stays "
      "visible and collectable; only its tiny shadow goes. Saves CPU on scrap-heavy "
      "maps. Rendering only. Restart required." },
    { "Scrap Draw Distance", "Fixes", "ScrapDrawDistance", nullptr, 0,
      kShimSettingsScrapDrawValues, kShimSettingsScrapDrawLabels, 4, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Stop drawing scrap pieces beyond this distance. Far scrap disappears from view "
      "but still exists and can be collected. Saves CPU in big battles. Rendering only. "
      "Restart required." },
    { "Scrap Glow", "Fixes", "ScrapGlow", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Let scrap pieces glow. Off leaves scrap out of the glow pass, so it no "
      "longer glows or hides the glow of things behind it. Rendering only. "
      "Restart required." },
    { "Net Route", "Network", "RoutePreference", nullptr, 0,
      kShimSettingsNetRouteValues, kShimSettingsNetRouteLabels, 3, 0,
      ShimSettingApplyGroup::BzrNetRoute,
      "Peer path: Stock leaves Redux's choice; Prefer Direct tries LAN, then direct WAN, then "
      "the relay; Force Relay always uses BZRNet. Does not add LAN or direct-IP hosting." },
    // Parsed once at startup (0 = Winsock picks an ephemeral port); a hand-set port shows as Custom.
    { "UDP Port", "Network", "UdpPort", nullptr, 0,
      kShimSettingsUdpPortValues, kShimSettingsUdpPortLabels, 5, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Fixed local UDP port for multiplayer peer traffic, for hosts who forward a router port. "
      "Automatic lets Windows choose; set others in openshim.ini. Restart required." },
    { "Net Improvements", "Network", "NetImprovements", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "OpenShim's socket tuning as a whole: socket options, bandwidth governor and auto-kick "
      "relaxation. Off keeps the game's own socket behaviour, to rule the tuning out of a "
      "connection problem. Server choice, LAN and Steam joins still work when it is off." },
    // Read once at startup (remote_object_smoothing.cpp); absent key = 50 ms, so defaultIndex 1.
    { "Remote Smoothing", "Network", "RemoteSmoothingMs", nullptr, 0,
      kShimSettingsRemoteSmoothingValues, kShimSettingsRemoteSmoothingLabels, 5, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Eases other players' craft toward each network update instead of snapping, "
      "for high-ping games. 50 ms suits most; higher looks smoother but lags more. "
      "Local only. Restart required." },
    // Read once at startup; absent key = on, so defaultIndex 0 selects "1" (On).
    { "Ping-Aware Retry", "Network", "ReliableRetryAdaptToPing", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Wait at least 1.5x each peer's round trip before resending a reliable packet, so "
      "high-ping links only resend real losses. Same wire format. Restart required." },
    // Read once at startup; absent key = on, so defaultIndex 0 selects "1" (On).
    { "Map Letter Jump", "General", "MapListLetterJump", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "In the multiplayer map list, Ctrl+letter jumps to the next map starting with that "
      "letter. Restart required." },
    // Read once at startup; absent key = on, so defaultIndex 0 selects "1" (On).
    { "List Wheel Scroll", "General", "MissionListWheelScroll", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "The mouse wheel scrolls the list under the cursor in Instant Action, custom "
      "campaign and other mission lists. Restart required." },
    // Opt-in (defaultIndex 1 selects "0" / Off). Refreshed live on the UI frame tick.
    { "Controller UI", "General", "ControllerUi", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::ReadOnNextUse,
      "Navigate shell, pause, lobby and OpenShim menus with an XInput gamepad or Steam "
      "Controller (via Steam Input): left stick moves cursor, D-pad steps buttons, A clicks, "
      "B backs out, right stick scrolls. Off by default." },
    // defaultIndex 3 selects "900", the ini/code default.
    { "Controller Cursor Speed", "General", "ControllerUiCursorSpeed", nullptr, 0,
      kShimSettingsControllerSpeedValues, kShimSettingsControllerSpeedLabels, 8, 3,
      ShimSettingApplyGroup::ReadOnNextUse,
      "How fast the left stick moves the menu cursor. Refreshed live." },
    // defaultIndex 3 selects "20", the ini/code default.
    { "Controller Deadzone", "General", "ControllerUiDeadzone", nullptr, 0,
      kShimSettingsControllerDeadzoneValues, kShimSettingsControllerDeadzoneLabels, 7, 3,
      ShimSettingApplyGroup::ReadOnNextUse,
      "Stick deadzone (percent) for menu cursor and in-mission driving. Refreshed live." },
    // Read once per refresh; absent key = on, so defaultIndex 0 selects "1".
    { "Controller D-pad Focus", "General", "ControllerUiDpadFocus", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::ReadOnNextUse,
      "D-pad steps between menu buttons (and adjusts a focused slider left/right). "
      "Off leaves D-pad unused; the left stick cursor still works." },
    // Opt-in (defaultIndex 1 selects "0" / Off). SendInput synthesis against
    // the stock default binds (input.map); refreshed live on the frame tick.
    { "Controller Mission", "General", "ControllerMission", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::ReadOnNextUse,
      "Drive and fight in mission with the gamepad: left stick throttle/strafe, right stick "
      "aims, RT fires, LT cycles weapon, A jumps, B deploys, Start pauses. Follows your "
      "key binds. If Steam Input also maps the pad to keyboard/mouse, inputs fire "
      "twice - remove those bindings. Off by default." },
    // #1476. All five need Controller Mission on and are read live on the
    // frame tick. defaultIndex 0 selects "0" (Off).
    { "Controller Vibration", "General", "ControllerVibration", nullptr, 0,
      kShimSettingsControllerVibrationValues, kShimSettingsControllerVibrationLabels, 4, 0,
      ShimSettingApplyGroup::ReadOnNextUse,
      "Rumble the gamepad when your craft takes a hit and, lightly, when you fire. Needs "
      "Controller Mission. Works in single player and multiplayer; nothing is sent to other "
      "players. Off by default." },
    // defaultIndex 3 selects "100", the built-in stick speed.
    { "Controller Look Sensitivity", "General", "ControllerLookSensitivity", nullptr, 0,
      kShimSettingsControllerLookValues, kShimSettingsControllerLookLabels, 8, 3,
      ShimSettingApplyGroup::ReadOnNextUse,
      "How fast the aim stick turns and pitches in mission, as a percentage of the built-in "
      "speed. The game's own mouse sensitivity still applies on top. Refreshed live." },
    { "Controller Invert Look", "General", "ControllerInvertLook", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::ReadOnNextUse,
      "Push the aim stick up to look down. Affects the gamepad only; the game's Reverse Mouse "
      "option also flips the stick, so turn on one or the other. Off by default." },
    // defaultIndex 0 selects "default", the layout Controller Mission shipped with.
    { "Controller Layout", "General", "ControllerLayout", nullptr, 0,
      kShimSettingsControllerLayoutValues, kShimSettingsControllerLayoutLabels, 3, 0,
      ShimSettingApplyGroup::ReadOnNextUse,
      "In-mission button layout. Southpaw swaps the sticks (right drives, left aims) and "
      "their clicks. Bumper Jumper puts jump on LB and zoom out on A. Single buttons can be "
      "changed with ControllerButtons in openshim.ini." },
    { "Controller Hints", "General", "ControllerMissionHints", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::ReadOnNextUse,
      "Show the gamepad buttons for your layout on screen for a few seconds when a mission "
      "starts. Hold View to show or hide them at any time. Needs Controller Mission. Off by "
      "default." },
    { "Net Tuning", "Network", "GovernorTuning", nullptr, 0,
      kShimSettingsGovernorTuningValues, kShimSettingsGovernorTuningValues, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Bandwidth governor and host auto-kick. Stock matches players who "
      "are not running OpenShim; net.ini still overrides per value." },
    // defaultIndex 1 selects "0", which is what an absent key does.
    // RestartRequired here means "no live apply step": the hook re-reads
    // the ini every time the multiplayer vehicle list is built, so the
    // change lands on the next list load without a relaunch.
    { "Stock Factions", "Network", "StockFactionsOnly", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Restrict multiplayer starting vehicles to NSDF and CCA, as 1.5 did with "
      "Any Nation off. Local only, and it never adds craft the map withheld. "
      "Applies next time a vehicle list loads." },
    { "Lobby Ban Button", "Network", "LobbyBanButton", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Ban User button on the multiplayer waiting room. Off leaves BZP/BZP-T's "
      "faction picker alone; /ban still works. Restart required." },
    // defaultIndex 0 selects "1": an absent key persists, which is what
    // the feature did before it had a key at all.
    { "Persistent Mutes", "Network", "PersistentPlayerMute", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::ReadOnNextUse,
      "Remember muted players across sessions by stable identity, so a rename or reconnect "
      "does not undo it. Off is stock: mutes last the session; your list is kept." },
    { "Lobby Briefing", "Features", "LobbyBriefing", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::ReadOnNextUse,
      "Briefing button and panel in the multiplayer waiting room. Applies next time a lobby is built." },
    { "Lobby Readouts", "Network", "LobbyReadouts", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Network route readout in the waiting-room left column. "
      "Does not cover BZP's faction picker. Restart required." },
    // defaultIndex 0 selects "1": the block ships on; 0 is the stock kill switch.
    { "Block Free Camera", "Network", "BlockFreeCamInMultiplayer", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::ReadOnNextUse,
      "Ignore the free camera key (Shift/Ctrl+F11) in multiplayer so nobody scouts with it. "
      "Off is stock. Enforced by your own game only." },
    // defaultIndex 0 selects "1", matching an absent key (default on).
    { "MP Setup Screen", "Network", "PreLobby", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::ReadOnNextUse,
      "Multiplayer opens a setup screen first (nickname, flag, server: Rebellion, Custom or "
      "Local); those pickers leave the lobby. Read when Multiplayer is clicked." },
    // defaultIndex 0 selects "1", matching an absent key (default on).
    { "Auto-Install", "Updater", "AutoStage", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::ReadOnNextUse,
      "Check the Steam Workshop once when the main menu first appears and stage a newer OpenShim "
      "to install when you quit. Never runs in multiplayer." },
    // Steam on Windows only: writes or removes Launcher\d3d9.dll (steam_launcher_skip.cpp).
    { "Skip Launcher", "Steam", "SkipRebellionLauncher", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::SteamLauncher,
      "Steam only: start the game directly instead of Rebellion's launcher. Hold Shift while "
      "launching to see the launcher. The first launch still shows it." },
    // defaultIndex 0 selects "1", which is what an absent key does: the
    // native tracker has always run, and turning the row off must be a
    // deliberate choice rather than the effect of a missing ini key.
    { "Career Stats", "Career", "StatsTracking", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Record kills, deaths and missions played to career_stats.cfg across "
      "single player and multiplayer. Local file only; nothing is uploaded, "
      "and no mission script is required." },
    // Action row: no ini key, no cycling. Section/key stay null so the
    // settings reader and the lossless ini writer never touch it.
    { "Reset Career", nullptr, nullptr, nullptr, 0,
      kShimSettingsActionValues, kShimSettingsActionValues, 2, 0,
      ShimSettingApplyGroup::CareerStatsReset,
      "Clear every recorded kill, death and mission play. Takes two clicks, "
      "and keeps the previous record as career_stats.cfg.openshim.bak. "
      "Does not turn tracking off." },
    // Action row: writes kShimSettingsStockValues in one save. Same
    // null section/key contract as Reset Career Stats.
    { "Reset to Stock", nullptr, nullptr, nullptr, 0,
      kShimSettingsActionValues, kShimSettingsActionValues, 2, 0,
      ShimSettingApplyGroup::ResetToStock,
      "Set every OpenShim feature back to the stock game in one save. Bug fixes stay on, and each "
      "row can still be turned back on by itself. Most rows take effect after a restart." },
    // Action row: zips logs, settings and the newest crash dump into logs\.
    // Same null section/key contract; one click, and it changes nothing.
    { "Bug Report Zip", nullptr, nullptr, nullptr, 0,
      kShimSettingsBuildValues, kShimSettingsBuildValues, 2, 0,
      ShimSettingApplyGroup::TroubleshootingBundle,
      "Pack the logs, settings and newest crash dump into one zip in the logs folder. They "
      "can hold player names and addresses, so send it privately. Built in the background; "
      "named here when ready." },
    // Action row: launches the benchmark map. Same null section/key contract.
    { "Run Benchmark", nullptr, nullptr, nullptr, 0,
      kShimSettingsRunValues, kShimSettingsRunValues, 2, 0,
      ShimSettingApplyGroup::RunBenchmark,
      "Play the Battlezone benchmark: an AI battle with set camera shots, about three and a half minutes. "
      "Uses Campaign Reimagined's dressed Achilles map when installed, otherwise the stock one. "
      "The average frame rate shows on the Mission Completed screen." },
    // Action rows: one-click graphics quality presets (#1478). Same null
    // section/key contract. The Video row only reports the state and opens
    // the preset page; a preset row writes the bzr_options_quality_presets.inc
    // table in one save after a confirming click.
    { "HUD Fading", nullptr, nullptr, nullptr, 0,
      kShimHudFadingValues, kShimHudFadingValues, 4, 0, ShimSettingApplyGroup::HudFadingPreset,
      "Fades the radar, hull, ammo, weapon, scrap, pilot and command displays while idle. Subtle dims them to 25%, "
      "Hidden hides them until something changes. Fading by Meter sets each one. Applies live." },
    { "Quality Preset", nullptr, nullptr, nullptr, 0,
      kShimSettingsQualityStateValues, kShimSettingsQualityStateValues, 5, 4,
      ShimSettingApplyGroup::QualityPresetState,
      "Which graphics quality preset the costly rows match: Low, Medium, High or Ultra, or Custom "
      "when they match none. Click to open the presets. Nothing changes until you confirm one there." },
    { "Low Preset", nullptr, nullptr, nullptr, 0,
      kShimSettingsQualityApplyValues, kShimSettingsQualityApplyValues, 3, 0,
      ShimSettingApplyGroup::QualityPresetApply,
      "Fastest. Turns off anti-aliasing, HD terrain, hull scorch and the screen effects, keeps stock "
      "destruction and turns on every draw-saving switch. Takes two clicks; most rows need a restart." },
    { "Medium Preset", nullptr, nullptr, nullptr, 0,
      kShimSettingsQualityApplyValues, kShimSettingsQualityApplyValues, 3, 0,
      ShimSettingApplyGroup::QualityPresetApply,
      "Balanced. Anti-aliasing, HD terrain, local lights and hull scorch on, screen effects off, and "
      "most draw-saving switches stay on. Takes two clicks; most rows need a restart." },
    { "High Preset", nullptr, nullptr, nullptr, 0,
      kShimSettingsQualityApplyValues, kShimSettingsQualityApplyValues, 3, 0,
      ShimSettingApplyGroup::QualityPresetApply,
      "Sharper picture at a higher cost. Adds ambient occlusion, refraction, ice depth, terrain cavity "
      "shading and shell casings, and turns most draw-saving switches off. Takes two clicks; most rows need a restart." },
    { "Ultra Preset", nullptr, nullptr, nullptr, 0,
      kShimSettingsQualityApplyValues, kShimSettingsQualityApplyValues, 3, 0,
      ShimSettingApplyGroup::QualityPresetApply,
      "Everything on. Adds HDR and bloom, the cinematic look, terrain self-shadow and per-part "
      "destruction, with no scrap shadow limit. Takes two clicks; most rows need a restart." },
    { "Crash Dumps", "Diagnostics", "CrashMinidumps", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 0,
      ShimSettingApplyGroup::RestartRequired,
      "Write a small minidump to the logs folder when the game crashes, keeping the newest 3. "
      "Dumps stay on this PC and are never uploaded; send one with a bug report only if you "
      "choose to. Restart required." },
    // HitchLog is off when the key is absent (IsHitchLogRequested reads "0"),
    // so the row's default is Off (index 1), like the other absent-key rows (#1434).
    { "Hitch Logging", "Diagnostics", "HitchLog", nullptr, 0,
      kShimSettingsOnOffValues, kShimSettingsOnOffLabels, 2, 1,
      ShimSettingApplyGroup::RestartRequired,
      "Records every frame time and samples the game's CPU call stacks so hitches can be traced to "
      "their cause. Writes openshim_frames_* and openshim_cpu_samples_* to the logs folder (up to "
      "about 256 MB, roughly 2 hours). Lowers frame rate slightly; turn off when done. Stays on "
      "this PC. Restart required." },
};

// Reset to Stock writes these values, by canonical key, and nothing else.
// defaultIndex is what an absent key does, which for many rows is the
// OpenShim feature, so stock has to be written explicitly rather than by
// removing keys. Every non-action row must appear here or in
// kShimSettingsStockKeepKeys (tests/options_ui_l10n_tests.cpp).
struct ShimSettingStockValue
{
    const char* key;
    const char* value;  // one of the row's values
};

static const ShimSettingStockValue kShimSettingsStockValues[] =
{
    { "RadarHudFade", "0" }, { "HullHudFade", "0" }, { "AmmoHudFade", "0" },
    { "CommandHudFade", "0" }, { "WeaponListFade", "0" }, { "ScrapHudFade", "0" },
    { "PilotHudFade", "0" }, { "DamageIndicators", "0" }, { "ReticleStyle", "Stock" },
    { "ReactiveReticle", "0" }, { "ReticleWeaponRange", "0" }, { "HitMarkers", "0" }, { "KillTicker", "0" }, { "OfflineDisplayMessage", "0" }, { "FpsOverlay", "0" }, { "PhotoMode", "0" },
    { "ScrapHudColor", "Default" }, { "PilotHudColor", "Default" }, { "HudColorPreset", "Stock" }, { "HudColorVision", "Off" },
    { "RadarBackgroundOpacity", "Default" }, { "RadarGridColor", "Default" },
    { "RadarFriendlyColor", "Default" }, { "RadarEnemyColor", "Default" },
    { "RadarNeutralColor", "Default" }, { "HullHighColor", "Default" },
    { "HullMediumColor", "Default" }, { "HullLowColor", "Default" }, { "AmmoHudColor", "Default" },
    { "UnitHealthHighColor", "Default" }, { "UnitHealthMediumColor", "Default" },
    { "UnitHealthLowColor", "Default" }, { "UnitAmmoColor", "Default" },
    { "UnitEmptyColor", "Default" },
    { "FieldOfView", "0" }, { "RenderProfile", "Redux" }, { "SpecialRefraction", "0" }, { "DxgiFlipModel", "0" },
    { "FrameLimit", "0" },
    { "HdrOutput", "0" }, { "HdrOutputPaperWhite", "200" },
    { "ShadowFarDistance", "stock" }, { "EnhancedLightSelectionV2", "0" },
    { "TerrainHdEnabled", "0" }, { "TerrainMicroRelief", "0" }, { "TerrainPaintLive", "0" }, { "TerrainIceParallax", "0" }, { "TerrainPaintSelfShadow", "0" }, { "TerrainPaintCavity", "0" }, { "HullScorch", "0" }, { "CraftLights", "0" },
    // Stock draws the sun flash, so this one is On.
    { "SunFlashbang", "1" }, { "PlayerPaint", "stock" }, { "ExplosionFlash", "Stock" }, { "DamageFlash", "Stock" }, { "CameraShake", "Stock" },
    { "UnderAttackAlert", "Normal" }, { "SuppressHopOutAttackAlert", "0" },
    { "MenuTextSize", "Normal" }, { "MenuNarration", "0" },
    { "TargetPolicy", "Default" }, { "LegacyHud", "0" }, { "IntroFilmCockpit", "0" }, { "IntroFilmCleanView", "0" }, { "RadarSizeScale", "1.0" },
    { "SatelliteZoomOut", "1.0" }, { "SatellitePanSpeed", "1.0" }, { "WeaponInspectKey", "off" }, { "SatelliteTerrainStyle", "0" }, { "FactionVfx", "0" },

    { "UnitVoFeedback", "Normal" }, { "MultiplayerFlags", "0" },
    { "Subtitles", "0" },

    { "FastMenuTransitions", "0" }, { "SoundChannels", "0" }, { "CustomBindsUi", "0" },
    { "MasterVolume", "100" }, { "MonoAudio", "0" },
    { "RawMouseInput", "0" }, { "DisableControlSmoothing", "0" }, { "MouseEveryFrame", "0" }, { "InteractiveFogWakes", "0" },
    { "BriefingPages", "0" }, { "Database", "0" }, { "SaveList", "0" }, { "LobbyBriefing", "0" },
    { "MapFilterExtras", "0" }, { "MapListModeColors", "0" }, { "Enabled", "0" }, { "QuickSaveEnabled", "0" }, { "WeaponConvergence", "0" },
    { "MuzzleFlash", "0" }, { "MeshRecoil", "0" }, { "ShellCasings", "0" }, { "LaserSight", "0" },
    { "SkinnedGibs", "0" }, { "SkinnedGibsGore", "0" }, { "FractureOnePiece", "0" }, { "GpuSkinning", "0" }, { "GpuInstancing", "0" }, { "PlayerReticleConvergence", "0" },
    { "SmartReticleRange", "200" }, { "SmartScavengerPathing", "0" }, { "TurretAimPitch", "0" },
    { "OrdnanceVelocityInheritance", "0" }, { "LegacyTankAi", "0" },
    { "AiOdfGameplayTuning", "0" }, { "AiWeaponMaskArtillery", "0" }, { "AiWeaponMaskMinelayer", "0" }, { "HowitzerAttackApproach", "0" }, { "LegacyCliffAvoidance", "0" }, { "PodWaitFix", "0" }, { "NearestArmoryPods", "0" }, { "AiMapCellSpots", "0" }, { "AiSkipUnbuildableItems", "0" }, { "DepotMultiUnitService", "0" }, { "GlobalCrAssets", "0" }, { "GogWorkshopAutoDownload", "0" },
    { "AllowNeutralAttackOrders", "0" }, { "ProducerRallyPoints", "0" }, { "AutoGroupNewUnits", "0" }, { "ExtendedUnitCap", "0" }, { "ExtendedBuildingCap", "0" }, { "PilotRegen", "0" }, { "ScrapRegen", "0" }, { "GroupMemberMenu", "0" }, { "GroupStrip", "0" }, { "Bz2ControlScheme", "0" }, { "RtsCommandPings", "0" }, { "RtsRadarPings", "0" }, { "RtsArtilleryRange", "0" }, { "RtsWeaponRange", "0" }, { "RtsRadarRange", "0" }, { "RtsMineRange", "0" }, { "SatelliteAllUnitRanges", "0" }, { "RtsRemoteTarget", "0" }, { "RtsSmartCommandMenu", "0" }, { "RtsSmartRepairReload", "0" }, { "RtsAutoResupply", "0" }, { "RtsAreaSelect", "0" }, { "RtsHold", "0" }, { "RtsQuickCommands", "0" }, { "RtsPersonOrders", "0" }, { "RtsGunTowerOrders", "0" }, { "RtsFollowCamera", "0" }, { "RtsBuildAtNav", "0" }, { "RtsBuildGhost", "0" }, { "RtsPendingBuildGhost", "0" }, { "RtsPowerRange", "0" }, { "RtsStrictPowerPlacement", "0" }, { "RtsWaypointLines", "0" }, { "RtsProducerBadges", "0" }, { "RtsIdleUnitAlert", "0" }, { "RtsAmmoAlert", "0" }, { "RtsScrapFullAlert", "0" }, { "RtsAttackMarks", "0" }, { "RtsOrderQueue", "0" }, { "RtsAttackMove", "0" }, { "SquadFormations", "0" }, { "SquadCombatAi", "0" }, { "SquadFocusFire", "0" }, { "ScavengerThreatAvoidance", "0" }, { "SmartStuckRecovery", "0" }, { "RtsBuildQueue", "0" }, { "UnitLoadouts", "0" }, { "Turbo", "0" }, { "NoDamageSlowdown", "0" }, { "GameSpeed", "1.0" }, { "ScreenSpaceAO", "0" }, { "ScreenSpaceAOStrength", "1.0" }, { "ScreenSpaceAODirect", "0.3" }, { "CinematicLook", "0" }, { "CinematicLookStrength", "1.0" }, { "CinematicSharpen", "0.35" }, { "HdrPipeline", "0" }, { "HdrBloomStrength", "0.35" }, { "VolumetricFog", "0" }, { "HdrAutoExposure", "0" }, { "ScreenSpaceReflections", "0" }, { "HdrSun", "0" }, { "HdrLightShafts", "0" }, { "HdrHeatHaze", "0" }, { "TerrainCullFade", "0" }, { "SkyHorizonHaze", "0" }, { "SoftParticles", "0" }, { "SunFlareSoftOcclusion", "0" }, { "HeadlightBrightness", "1.00" },
    { "OtherHeadlights", "0" }, { "HeadlightColor", "Stock" }, { "HeadlightBeam", "Stock" },
    { "HeadlightReach", "0" },
    { "PilotFlashlight", "0" }, { "RunInBackground", "0" }, { "VehicleGeometryContact", "0" }, { "MeshAccurateHits", "0" }, { "MeshAccurateImpacts", "0" }, { "TurretAttackOrders", "0" }, { "DaywreckerDefence", "0" },
    { "RoutePreference", "Stock" }, { "UdpPort", "0" }, { "GovernorTuning", "Stock" },
    { "RemoteSmoothingMs", "0" }, { "MapListLetterJump", "0" }, { "MissionListWheelScroll", "0" }, { "ControllerUi", "0" }, { "ControllerUiCursorSpeed", "900" }, { "ControllerUiDeadzone", "20" }, { "ControllerUiDpadFocus", "1" }, { "ControllerMission", "0" }, { "ScrapShadowDistance", "0" }, { "ScrapGlow", "1" },
    { "ControllerVibration", "0" }, { "ControllerLookSensitivity", "100" }, { "ControllerInvertLook", "0" },
    { "ControllerLayout", "default" }, { "ControllerMissionHints", "0" },
    { "ScrapDrawDistance", "0" },
    { "Brightness", "1.0" },
    { "D3D11PrimaryMonitor", "0" }, { "ResolutionListFilter", "0" }, { "ResolutionDropdown", "0" },
    { "StockFactionsOnly", "0" }, { "LobbyBanButton", "0" }, { "PersistentPlayerMute", "0" },
    { "LobbyReadouts", "0" }, { "BlockFreeCamInMultiplayer", "0" }, { "PreLobby", "0" },
    { "SkipRebellionLauncher", "0" }, { "FogDistanceCull", "0" }, { "AnimationRateLod", "0" },
    { "HalfRateFarShadows", "0" }, { "SkipDebrisShadows", "0" }, { "SkipNonEmissiveGlow", "0" },
};

// Rows Reset to Stock leaves alone:
// - confirmed stock-bug fixes, and the MP net fixes behind Net Improvements;
// - Thread Scheduling and the two effect-batching rows, which change cost,
//   not output;
// - the updater and career rows;
// - Renderer (Auto writes nothing to Ogre.cfg) and Player Headlight (stock
//   is an absent key, and both values force an override);
// - VSync, for the same reason: stock is an absent key, and writing "1"
//   would start forcing VSync=Yes over a hand-edited Ogre.cfg;
// - AntiAliasing: Auto is an absent key and writes nothing to Ogre.cfg;
// - sub-options that only matter while their parent row is on.
static const char* const kShimSettingsStockKeepKeys[] =
{
    "MusicGlobalFocus", "OgreMaterialCollisionGuard", "MapRefreshFixes",
    "EditorOverheadPlacementOrder", "JumpSnipeCrouch", "AiMultiProducerMakers",
    "SatelliteVisibilityFix", "UnfocusedMouseRelease", "ApcAlliedTargetDeploy", "SplinterUndead",
    "HowitzerUndeployedRetaliation", "SniperEjectAimFix", "TugCargoPostLoad", "ConstructorRecycleStaleTarget",
    "ConstructorBuildOrderFix",
    "PreciseTimestep", "MusicSingleFill", "MusicRefillCatchUp", "ConstructorRemoteBuild", "RestoreCraftBounds",
    "NetImprovements", "ReliableRetryAdaptToPing",
    "ThreadScheduling", "DynamicGeometryPieceReuse", "DynamicGeometryFastSort",
    "AutoStage", "StatsTracking", "RtsRangeLabels",
    "Renderer", "Headlights", "VSync", "AntiAliasing",
    "RadarHudIdleOpacity", "RadarHudFadeDelay", "RadarHudFadeDuration", "RadarCompassAlwaysVisible",
    "HullHudIdleOpacity", "HullHudFadeDelay", "HullHudFadeDuration",
    "AmmoHudIdleOpacity", "AmmoHudFadeDelay", "AmmoHudFadeDuration",
    "CommandHudIdleOpacity", "CommandHudFadeDelay", "CommandHudFadeDuration",
    "WeaponListIdleOpacity", "WeaponListFadeDelay", "WeaponListFadeDuration",
    "ScrapHudIdleOpacity", "ScrapHudFadeDelay", "ScrapHudFadeDuration",
    "PilotHudIdleOpacity", "PilotHudFadeDelay", "PilotHudFadeDuration",
    "DamageIndicatorColor", "DamageIndicatorSize", "DamageIndicatorOpacity", "DamageIndicatorDuration",
    "ReticleColor", "ReticleSize", "ReticleThickness", "ReticleOutline", "ReticleOpacity",
    "HitMarkerDuration", "HitMarkerColor", "HitMarkerSize", "HitMarkerOpacity", "StockReticleShader",
    "SubtitleSize", "SubtitleBackground",
    "IntervalSeconds", "BackupExisting", "PilotFlashlightColor", "PilotFlashlightBeam",
    "CrashMinidumps", "HitchLog",
};

// The value the shipped openshim.ini gives a row, where it is not the row's
// default (defaultIndex is what an absent key means). Changed Settings
// compares against this, so a fresh install lists nothing.
// tests/options_ui_l10n_tests.cpp checks it against openshim.ini.
static const ShimSettingStockValue kShimSettingsShippedValues[] =
{
    { "EnhancedLightSelectionV2", "0" }, { "SoundChannels", "0" },
    { "BackupExisting", "0" }, { "WeaponConvergence", "0" }, { "MuzzleFlash", "1" }, { "MeshRecoil", "1" },
    { "SkinnedGibs", "0" }, { "PlayerReticleConvergence", "0" }, { "TurretAimPitch", "0" }, { "StatsTracking", "0" },
};
