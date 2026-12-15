// Included inside BZROpenShim::Hooks (bzr_options_ui.cpp) and by
// tests/options_ui_l10n_tests.cpp: pure data, so the host test sees the same
// category lists the screens show. Labels and descriptions are the English fallback for
// resources/localization/openshim_localization.csv; keep them in sync with
// scripts/sync_options_localization.py.

// Rows that are not openshim.ini settings: they run something.
constexpr const char* kShimRowUpdateCheck = "OpenShim Updates";
constexpr const char* kShimRowKeyBindings = "Key Bindings";
constexpr const char* kShimRowReticle = "Reticle & Hits";
constexpr const char* kShimRowPalette = "HUD Colors";
constexpr const char* kShimRowDamage = "Damage Indicators";
constexpr const char* kShimRowFading = "HUD Fading";
constexpr const char* kShimRowMeters = "Meter Fading";
constexpr const char* kShimRowRadar = "Radar Fading";
constexpr const char* kShimRowMenuTheme = "Menu Colors";
constexpr const char* kShimRowEffects = "Visual Effects";
constexpr const char* kShimRowBans = "Banned Players";
constexpr const char* kShimRowRtsCommands = "RTS Commands";
constexpr const char* kShimRowRtsOverlays = "RTS Overlays";
constexpr const char* kShimRowExperimental = "Experimental";
constexpr const char* kShimRowPerformance = "Performance";
constexpr const char* kShimRowAiBehavior = "AI Behavior";
constexpr const char* kShimRowScreenFx = "Screen FX";
constexpr const char* kShimRowDebrisGibs = "Debris & Gibs";
constexpr const char* kShimRowRanges = "Ranges";
constexpr const char* kShimRowLobby = "Lobby";
constexpr const char* kShimRowController = "Controller";

static const char* const kShimCategoryVideo[] = {
    "Quality Preset",
    "Renderer", "Render Profile", "Field of View", "Anti-Aliasing", "DX11 Refraction", "DX11 Local Lights",
    "Shadow Distance", "HD Terrain Tiles",
    "Primary Monitor Fix", "Resolution Filter", "Resolution List",
    kShimRowEffects, kShimRowMenuTheme, kShimRowPerformance };
static const char* const kShimCategoryEffects[] = {
    "Faction-Specific VFX",
    "Muzzle Flashes", "Muzzle Recoil", "Laser Sight", "Paint", "Live Terrain Paint", "Fog Wakes", "Ice Depth", "Terrain Self-Shadow", "Terrain Cavity Shading",
    "Satellite Terrain", "Global CR Assets", "Hull Scorch", "Soft Sun Flare Occlusion", kShimRowDebrisGibs, kShimRowScreenFx };
static const char* const kShimCategoryDebrisGibs[] = {
    "Destruction Chunks", "Shell Casings", "Person Gibs", "Person Gore", "Mesh-Accurate Impacts" };
static const char* const kShimCategoryScreenFx[] = {
    "DX11 SSAO", "SSAO Strength", "SSAO Sunlight",
    "DX11 Cinematic Look", "Look Strength", "Look Sharpen",
    "DX11 HDR & Bloom", "HDR Bloom",
    "Volumetric Fog", "HDR Auto-Exposure",
    "Screen-Space Reflections",
    "HDR Sun Glow", "Sun Light Shafts", "Heat Haze",
    "Soft Particles" };
static const char* const kShimCategoryLighting[] = {
    "Brightness",
    "Player Headlight", "Headlight Power", "Headlight Color", "Headlight Beam", "Headlight Reach",
    "AI Headlights", "Pilot Flashlight", "Pilot Light Color", "Pilot Light Beam",
    "Explosion Flash", "Sun Glare", "Fog Culling", "Scrap Shadows",
    "Scrap Glow", "Scrap Draw Distance" };
static const char* const kShimCategoryAudio[] = {
    "Sound Channels", "Background Music", "Unit Voices", "Attack Alert", "Hop-Out Alert Fix", "Music Refill",
    "Subtitles", "Subtitle Size", "Subtitle Background", "Menu Narration",
    "Master Volume", "Mono Audio" };
static const char* const kShimCategoryHud[] = {
    "Scrap/Pilot HUD", "Scrap Color", "Pilot Color", "Radar Size", "Target Popup",
    "MP Vehicle Flags", "Kill Ticker", "Weapon Range HUD", "Menu Text Size", "Photo Mode", kShimRowReticle, kShimRowPalette, kShimRowDamage, kShimRowFading, kShimRowMeters, kShimRowRadar };
static const char* const kShimCategoryRadar[] = {
    "Radar Fade", "Radar Idle", "Radar Delay", "Radar Speed", "Keep Compass" };
static const char* const kShimCategoryMeters[] = {
    "Hull Fade", "Hull Idle", "Hull Delay", "Hull Speed",
    "Ammo Fade", "Ammo Idle", "Ammo Delay", "Ammo Speed",
    "Legacy Mission Timer" };
static const char* const kShimCategoryFading[] = {
    "Weapon Fade", "Weapon Idle", "Weapon Delay", "Weapon Speed",
    "Scrap Fade", "Scrap Idle", "Scrap Delay", "Scrap Speed",
    "Pilot Fade", "Pilot Idle", "Pilot Delay", "Pilot Speed",
    "Cmd Fade", "Cmd Idle", "Cmd Delay", "Cmd Speed" };
static const char* const kShimCategoryDamage[] = {
    "Incoming Damage", "Damage Color", "Damage Size", "Damage Opacity", "Damage Duration",
    "Damage Flash" };
static const char* const kShimCategoryReticle[] = {
    "Reticle Style", "Reticle Color", "Reticle Size", "Reticle Thickness", "Reticle Outline",
    "Reticle Opacity", "Reactive Reticle", "Hit Markers", "Marker Duration",
    "Marker Color", "Marker Size", "Marker Opacity", "Stock Shader" };
static const char* const kShimCategoryPalette[] = {
    "Base Palette", "Color Vision", "Radar Lines", "Radar Backdrop", "Friendly Blips", "Enemy Blips", "Neutral Blips",
    "Hull Healthy", "Hull Damaged", "Hull Critical", "Cockpit Ammo", "Unit Healthy", "Unit Damaged",
    "Unit Critical", "Unit Ammo", "Empty Bars" };
static const char* const kShimCategoryControls[] = {
    kShimRowKeyBindings, "Custom Keybinds", "Raw Mouse Input", "Input Smoothing",
    "Satellite Zoom", "Satellite Pan", "Editor Placement", "Background Mouse", "List Wheel Scroll",
    "Controller UI", kShimRowController,
    "Auto Group", "Group Member Menu", "Group Strip", "BZ2 Control Scheme",
    kShimRowRtsCommands };
static const char* const kShimCategoryRtsCommands[] = {
    "Remote Target", "Smart Command Menu", "Smart Repair/Reload", "Area Select", "Hold", "Howitzer Approach",
    "Quick Commands", "Person Orders", "Gun Tower Orders", "Build at Nav", "Queue Orders", "Attack-Move",
    "Build Queue", "Unit Loadouts", "Extended Building Cap",
    kShimRowRtsOverlays };
static const char* const kShimCategoryRtsOverlays[] = {
    "Build Ghost", "Pending Build Ghost", "Power Range", "Strict Power Placement", "Waypoint Lines", "Producer Badges",
    "Idle Unit Alert", "Ammo Alert", "Scrap Full Alert", "Satellite Follow", "Attack Marks",
    kShimRowRanges };
static const char* const kShimCategoryRanges[] = {
    "Weapon Range", "Radar Range", "Mine Range", "Range Labels", "Satellite Unit Ranges",
    "Command Pings", "Radar Pings", "Artillery Range" };
static const char* const kShimCategoryGameplay[] = {
    "Target Convergence", "Reticle Convergence", "Reticle Range", "Ordnance Velocity",
    "Jump-Snipe Crouch", "Global Turbo", "No Damage Slowdown", "Game Speed", "Satellite Fog", "Attack Neutrals",
    "Rally Points", "Extended Unit Cap", "Depot Multi-Service", "Mesh-Accurate Hits", "Camera Shake", kShimRowAiBehavior };
static const char* const kShimCategoryAiBehavior[] = {
    "Smart Scavengers", "Scav Threat Avoid", "Smart Stuck Escape", "Squad Formations", "Squad Combat AI",
    "Squad Focus Fire", "Turret AA Pitch", "Legacy Tank AI", "Howitzer Volley",
    "AI Mine Volley", "AI ODF Tuning", "Turret Attack Orders", "Daywrecker Defence", "Pilot Regen",
    "Scrap Regen", "Auto Resupply" };
static const char* const kShimCategoryFixes[] = {
    "Pod Wait Fix", "AI Multi-Producer", "APC Allied Deploy", "Splinter Fix", "Howitzer Fix",
    "Tug Cargo Deploy", "Recycle Fix", "Build Order Fix", "Builder Cleanup", "Material Guard", "Sniper Eject Aim",
    "Precise Timestep", "Music Track Start", "Map List Fixes", "Offline Messages" };
static const char* const kShimCategoryPerformance[] = {
    "Thread Scheduling", "Craft Culling", "Distant Animation LOD",
    "Half-Rate Far Shadows", "Skip Debris Shadows", "Skip Non-Glowing Bloom",
    "Effect Batching", "Effect Sort", "FPS Overlay",
    "VSync", "Frame Limit" };
static const char* const kShimCategoryNetwork[] = {
    "Net Route", "UDP Port", "Net Improvements", "Net Tuning", "Remote Smoothing", "Ping-Aware Retry", "Stock Factions",
    "Map Letter Jump", "Block Free Camera", kShimRowLobby, kShimRowBans };
static const char* const kShimCategoryLobby[] = {
    "Map Filters+", "Lobby Ban Button", "Lobby Readouts", "Lobby Briefing", "Persistent Mutes",
    "MP Setup Screen", "Workshop Auto-Download" };
static const char* const kShimCategorySystem[] = {
    kShimRowUpdateCheck, "Auto-Install", "Skip Launcher", "Career Stats", "Reset Career", "Reset to Stock",
    "AutoSave", "AutoSave Interval", "AutoSave Backups", "QuickSave Keys", "Menu Caching", "Map Mode Colors", "Briefing Pages", "Database", "Run Benchmark",
    kShimRowExperimental };
static const char* const kShimCategoryExperimental[] = {
    "Per-Frame Mouse", "GPU Skinning", "GPU Instancing", "Run in Background", "Vehicle Geometry", "DX11 Flip Model",
    "HDR Display Output", "HDR Paper White",
    "Terrain Tessellation", "Crash Dumps", "Hitch Logging", "Bug Report Zip" };
static const char* const kShimCategoryController[] = {
    "Controller Mission", "Controller Cursor Speed", "Controller Deadzone", "Controller D-pad Focus",
    "Controller Layout", "Controller Look Sensitivity", "Controller Invert Look",
    "Controller Vibration", "Controller Hints" };
// Quality presets (#1478): the four two-click preset rows.
static const char* const kShimCategoryQuality[] = {
    "Low Preset", "Medium Preset", "High Preset", "Ultra Preset" };

struct ShimSettingsCategory
{
    const char* name;   // tile caption
    const char* title;  // screen title
    const char* blurb;  // hub hover text
    const char* const* rows;
    size_t rowCount;
};

#define BZR_SHIM_CATEGORY(name, title, blurb, rows) \
    { name, title, blurb, rows, sizeof(rows) / sizeof(rows[0]) }
static const ShimSettingsCategory kShimSettingsCategories[] =
{
    BZR_SHIM_CATEGORY("Video", "VIDEO",
        "Renderer, render profile, the DX11 Enhanced passes, shadows and terrain; visual effects open from here.", kShimCategoryVideo),
    BZR_SHIM_CATEGORY("Lighting", "LIGHTING",
        "Headlights, the pilot flashlight, and explosion and sun flashes.", kShimCategoryLighting),
    BZR_SHIM_CATEGORY("Audio", "AUDIO",
        "Sound channels, background music, unit voices and alerts.", kShimCategoryAudio),
    BZR_SHIM_CATEGORY("HUD", "HUD",
        "Scrap and pilot readout, radar size, target popup, vehicle flags and the kill ticker.", kShimCategoryHud),
    BZR_SHIM_CATEGORY("Controls", "CONTROLS",
        "Key bindings, raw mouse input, input smoothing and the satellite view.",
        kShimCategoryControls),
    BZR_SHIM_CATEGORY("Gameplay", "GAMEPLAY",
        "Single-player aiming, rally points, turbo and more; AI behaviour opens from here.", kShimCategoryGameplay),
    BZR_SHIM_CATEGORY("Fixes", "FIXES",
        "Switches for confirmed Redux engine defects. Leave these on unless "
        "you are chasing a regression.", kShimCategoryFixes),
    BZR_SHIM_CATEGORY("Network", "NETWORK",
        "Connection route, the socket layer, lobby features and map lists.",
        kShimCategoryNetwork),
    BZR_SHIM_CATEGORY("System", "SYSTEM",
        "OpenShim updates, career statistics and AutoSave.", kShimCategorySystem),
    // Subpage reached from HUD; the existing nine-tile hub stays intact.
    BZR_SHIM_CATEGORY("Reticle", "RETICLE / HIT FEEDBACK",
        "Custom reticle appearance and single-player feedback.", kShimCategoryReticle),
    BZR_SHIM_CATEGORY("HUD Colors", "HUD COLORS",
        "Radar, cockpit meters and unit-bar colors. Default rows follow the base palette.", kShimCategoryPalette),
    BZR_SHIM_CATEGORY("Damage", "DAMAGE INDICATORS",
        "Directional feedback for incoming weapon damage in single player.", kShimCategoryDamage),
    BZR_SHIM_CATEGORY("Fading", "CONTEXTUAL HUD",
        "Independent idle opacity and timing for weapons, resources and the command interface.", kShimCategoryFading),
    BZR_SHIM_CATEGORY("Meter Fading", "METER FADING",
        "Independent cockpit hull and ammo fading; critical warnings stay visible.", kShimCategoryMeters),
    BZR_SHIM_CATEGORY("Radar Fading", "RADAR FADING",
        "Cockpit radar opacity and timing, with an independent compass exception.", kShimCategoryRadar),
    BZR_SHIM_CATEGORY("Effects", "VISUAL EFFECTS",
        "Faction color jets, destruction chunks, muzzle effects, shell casings, person gibs and player paint.",
        kShimCategoryEffects),
    // Subpage reached from Controls.
    BZR_SHIM_CATEGORY("RTS Commands", "RTS COMMANDS",
        "Unit command extras: target your own units and buildings, mixed-selection menus, area select, Hold, "
        "building at navs and queues; overlays open from here.",
        kShimCategoryRtsCommands),
    BZR_SHIM_CATEGORY("RTS Overlays", "RTS OVERLAYS",
        "Build ghosts, power range, waypoint lines, producer badges, alerts, attack marks and weapon, radar and mine range rings.",
        kShimCategoryRtsOverlays),
    // Subpage reached from System.
    BZR_SHIM_CATEGORY("Experimental", "EXPERIMENTAL & DIAGNOSTICS",
        "Features still being tested, plus crash dumps and the bug report zip. Check the notes before turning one on.",
        kShimCategoryExperimental),
    // Subpage reached from Video.
    BZR_SHIM_CATEGORY("Performance", "PERFORMANCE",
        "CPU and scheduling tunables for busy scenes, VSync, a frame-rate limit and an FPS readout. Rendering and timing only.",
        kShimCategoryPerformance),
    // Subpage reached from Gameplay.
    BZR_SHIM_CATEGORY("AI Behavior", "AI BEHAVIOR",
        "Single-player scavenger, turret, tank and artillery AI behaviour.",
        kShimCategoryAiBehavior),
    // Subpage reached from Effects.
    BZR_SHIM_CATEGORY("Screen FX", "SCREEN EFFECTS",
        "Screen-space ambient occlusion and the cinematic look. DX11 Enhanced only; changes apply live.",
        kShimCategoryScreenFx),
    BZR_SHIM_CATEGORY("Debris & Gibs", "DEBRIS & GIBS",
        "Destruction chunks, shell casings, skinned person gibs, gore and mesh-accurate impacts.",
        kShimCategoryDebrisGibs),
    // Subpage reached from RTS Overlays.
    BZR_SHIM_CATEGORY("Ranges", "RANGES & PINGS",
        "Weapon, radar, mine and artillery range rings, arc labels and command/radar pings.",
        kShimCategoryRanges),
    // Subpage reached from Network.
    BZR_SHIM_CATEGORY("Lobby", "LOBBY",
        "Map list filters, lobby readouts, ban button, briefing, persistent mutes and MP setup screen.",
        kShimCategoryLobby),
    // Subpage reached from Controls.
    BZR_SHIM_CATEGORY("Controller", "CONTROLLER",
        "Gamepad in-mission controls and menu-cursor tuning.",
        kShimCategoryController),
    // Subpage reached from Video's Quality Preset row.
    BZR_SHIM_CATEGORY("Quality", "QUALITY PRESETS",
        "One click sets the costly graphics rows together. Every other row is left alone, and each row can still be changed by itself afterwards.",
        kShimCategoryQuality),
};
#undef BZR_SHIM_CATEGORY
