// Included inside BZROpenShim::Hooks (bzr_options_ui.cpp) and by
// tests/options_ui_l10n_tests.cpp: pure data, so the host test sees the same
// category lists the screens show. Labels and descriptions are the English fallback for
// resources/localization/openshim_localization.csv; keep them in sync with
// scripts/sync_options_localization.py.

// Rows that are not openshim.ini settings: they run something or open a page.
constexpr const char* kShimRowUpdateCheck = "OpenShim Updates";
constexpr const char* kShimRowKeyBindings = "Key Bindings";
constexpr const char* kShimRowMenuTheme = "Menu Colors";
constexpr const char* kShimRowBans = "Banned Players";
constexpr const char* kShimRowNextPage = "Next Page";
// Link rows: each opens the category kShimLinkRows pairs it with.
constexpr const char* kShimRowAccessibility = "Accessibility";
constexpr const char* kShimRowReticle = "Reticle & Hits";
constexpr const char* kShimRowPalette = "HUD Colors";
constexpr const char* kShimRowDamage = "Damage Indicators";
constexpr const char* kShimRowFading = "Fading by Meter";
constexpr const char* kShimRowFadeTiming = "Fade Timing";
constexpr const char* kShimRowEffects = "Visual Effects";
constexpr const char* kShimRowTerrain = "Terrain";
constexpr const char* kShimRowScreenFx = "Screen FX";
constexpr const char* kShimRowDebrisGibs = "Debris & Gibs";
constexpr const char* kShimRowLighting = "Lighting";
constexpr const char* kShimRowDisplay = "Display Output";
constexpr const char* kShimRowPerformance = "Performance";
constexpr const char* kShimRowController = "Controller";
constexpr const char* kShimRowEconomy = "Base & Economy";
constexpr const char* kShimRowAiBehavior = "AI Behavior";
constexpr const char* kShimRowRtsOverlays = "RTS Overlays";
constexpr const char* kShimRowRanges = "Ranges";
constexpr const char* kShimRowLobby = "Lobby";
constexpr const char* kShimRowChanged = "Changed Settings";
constexpr const char* kShimRowFixes = "Fixes";
constexpr const char* kShimRowExperimental = "Experimental";
constexpr const char* kShimRowSupport = "Support";

// ---- shortcut pages: rows here also sit on the page they belong to ------
static const char* const kShimCategoryCommon[] = {
    "Quality Preset", "Render Profile", "Field of View", "Brightness", "Anti-Aliasing", "VSync", "Frame Limit", "FPS Overlay",
    "Master Volume", "Subtitles", "Radar Size", "AutoSave", "Controller UI", "BZ2 Control Scheme",
    kShimRowKeyBindings, kShimRowAccessibility };
static const char* const kShimCategoryAccessibility[] = {
    "Menu Text Size", "Menu Narration", "Subtitles", "Subtitle Size", "Subtitle Background", "Mono Audio", "Attack Alert", "Radar Size",
    "Color Vision", "Camera Shake", "Damage Flash", "Explosion Flash", "Sun Glare", kShimRowPalette };

// ---- hub pages ----------------------------------------------------------
static const char* const kShimCategoryVideo[] = {
    "Quality Preset", "Renderer", "Render Profile", "Field of View", "Brightness", "Anti-Aliasing", "Shadow Distance", "VSync",
    "Frame Limit", "FPS Overlay",
    kShimRowEffects, kShimRowScreenFx, kShimRowLighting, kShimRowTerrain, kShimRowDisplay, kShimRowPerformance };
static const char* const kShimCategoryAudio[] = {
    "Master Volume", "Mono Audio", "Background Music", "Unit Voices", "Attack Alert", "Hop-Out Alert Fix", "Sound Channels",
    "Music Track Start", "Music Refill",
    "Menu Narration", "Subtitles", "Subtitle Size", "Subtitle Background" };
static const char* const kShimCategoryHud[] = {
    "Radar Size", "Target Popup", "Kill Ticker", "Legacy 1.5 HUD", "1998 Intro Cockpit", "1998 Intro Clean View", "Scrap Color", "Pilot Color", "Offline Messages",
    "HUD Fading", "Photo Mode",
    kShimRowReticle, kShimRowDamage, kShimRowPalette, kShimRowFading, kShimRowMenuTheme };
static const char* const kShimCategoryControls[] = {
    kShimRowKeyBindings, "Custom Keybinds", "Raw Mouse Input", "Input Smoothing", "Background Mouse", "List Wheel Scroll",
    "Satellite Zoom", "Satellite Pan", "Inspect Weapon",
    "BZ2 Control Scheme", "Auto Group", "Group Member Menu", "Group Strip", "Editor Placement",
    "Controller UI", kShimRowController };
static const char* const kShimCategoryGameplay[] = {
    "Target Convergence", "Reticle Convergence", "Reticle Range", "Ordnance Velocity", "Mesh-Accurate Hits",
    "Jump-Snipe Crouch", "Global Turbo", "No Damage Slowdown", "Game Speed", "Satellite Fog", "Attack Neutrals",
    "Save List",
    kShimRowEconomy, kShimRowAiBehavior };
static const char* const kShimCategoryCommands[] = {
    "Remote Target", "Smart Command Menu", "Smart Repair/Reload", "Auto Resupply", "Area Select", "Hold", "Quick Commands", "Queue Orders",
    "Attack-Move", "Person Orders", "Gun Tower Orders", "Build at Nav", "Build Queue", "Unit Loadouts",
    kShimRowRtsOverlays, kShimRowRanges };
static const char* const kShimCategoryMultiplayer[] = {
    "Net Route", "UDP Port", "Net Improvements", "Net Tuning", "Remote Smoothing", "Ping-Aware Retry",
    "Stock Factions", "Block Free Camera", "MP Vehicle Flags", kShimRowLobby, kShimRowBans };
static const char* const kShimCategorySystem[] = {
    kShimRowChanged, "AutoSave", "AutoSave Interval", "AutoSave Backups", "QuickSave Keys", "Career Stats", "Reset Career", "Reset to Stock",
    kShimRowUpdateCheck, "Auto-Install", "Skip Launcher", "Briefing Pages", "Database",
    kShimRowFixes, kShimRowExperimental, kShimRowSupport };

// ---- under Video --------------------------------------------------------
static const char* const kShimCategoryEffects[] = {
    "Faction-Specific VFX", "Muzzle Flashes", "Muzzle Recoil", "Laser Sight", "Paint", "Hull Scorch", "Craft Lights", "Fog Wakes", "Satellite Terrain",
    "Explosion Flash", "Sun Glare", "Soft Sun Flare Occlusion", "Camera Shake", "Global CR Assets", kShimRowDebrisGibs };
static const char* const kShimCategoryDebrisGibs[] = {
    "Destruction Chunks", "Shell Casings", "Person Gibs", "Person Gore", "Mesh-Accurate Impacts" };
static const char* const kShimCategoryScreenFx[] = {
    "DX11 SSAO", "SSAO Strength", "SSAO Sunlight",
    "DX11 Cinematic Look", "Look Strength", "Look Sharpen",
    "DX11 HDR & Bloom", "HDR Bloom",
    "Volumetric Fog", "HDR Auto-Exposure",
    "Screen-Space Reflections",
    "HDR Sun Glow", "Sun Light Shafts", "Heat Haze",
    "Soft Particles", "DX11 Refraction" };
static const char* const kShimCategoryLighting[] = {
    "Player Headlight", "Headlight Power", "Headlight Color", "Headlight Beam", "Headlight Reach",
    "AI Headlights", "DX11 Local Lights", "Pilot Flashlight", "Pilot Light Color", "Pilot Light Beam" };
static const char* const kShimCategoryTerrain[] = {
    "HD Terrain Tiles", "Live Terrain Paint", "Ice Depth", "Terrain Self-Shadow", "Terrain Cavity Shading",
    "Horizon Fog Fade", "Sky Horizon Haze" };
static const char* const kShimCategoryDisplay[] = {
    "Primary Monitor Fix", "Resolution Filter", "Resolution List", "HDR Display Output", "HDR Paper White", "Menu Text Size" };
static const char* const kShimCategoryPerformance[] = {
    "Thread Scheduling", "GPU Skinning", "GPU Instancing", "Effect Batching", "Effect Sort", "Craft Culling", "Fog Culling",
    "Distant Animation LOD", "Half-Rate Far Shadows", "Skip Debris Shadows", "Skip Non-Glowing Bloom",
    "Scrap Shadows", "Scrap Glow", "Scrap Draw Distance", "Menu Caching" };
// Quality presets (#1478): the four two-click preset rows.
static const char* const kShimCategoryQuality[] = {
    "Low Preset", "Medium Preset", "High Preset", "Ultra Preset" };

// ---- under HUD ----------------------------------------------------------
static const char* const kShimCategoryReticle[] = {
    "Reticle Style", "Reticle Color", "Reticle Size", "Reticle Thickness", "Reticle Outline",
    "Reticle Opacity", "Reactive Reticle", "Hit Markers", "Marker Duration",
    "Marker Color", "Marker Size", "Marker Opacity", "Stock Shader" };
static const char* const kShimCategoryPalette[] = {
    "Base Palette", "Color Vision", "Radar Lines", "Radar Backdrop", "Friendly Blips", "Enemy Blips", "Neutral Blips",
    "Hull Healthy", "Hull Damaged", "Hull Critical", "Cockpit Ammo", "Unit Healthy", "Unit Damaged",
    "Unit Critical", "Unit Ammo", "Empty Bars" };
static const char* const kShimCategoryDamage[] = {
    "Incoming Damage", "Damage Color", "Damage Size", "Damage Opacity", "Damage Duration",
    "Damage Flash" };
// Left column on/off, right column the idle opacity of the same meter.
static const char* const kShimCategoryFading[] = {
    "Radar Fade", "Hull Fade", "Ammo Fade", "Weapon Fade", "Scrap Fade", "Pilot Fade", "Cmd Fade", "Keep Compass",
    "Radar Idle", "Hull Idle", "Ammo Idle", "Weapon Idle", "Scrap Idle", "Pilot Idle", "Cmd Idle", kShimRowFadeTiming };
static const char* const kShimCategoryFadeTiming[] = {
    "Radar Delay", "Radar Speed", "Hull Delay", "Hull Speed", "Ammo Delay", "Ammo Speed", "Weapon Delay", "Weapon Speed",
    "Scrap Delay", "Scrap Speed", "Pilot Delay", "Pilot Speed", "Cmd Delay", "Cmd Speed" };

// ---- under Controls, Gameplay, Commands, Multiplayer --------------------
static const char* const kShimCategoryController[] = {
    "Controller Mission", "Controller Cursor Speed", "Controller Deadzone", "Controller D-pad Focus",
    "Controller Layout", "Controller Look Sensitivity", "Controller Invert Look",
    "Controller Vibration", "Controller Hints" };
static const char* const kShimCategoryEconomy[] = {
    "Rally Points", "Extended Unit Cap", "Extended Building Cap", "Pilot Regen", "Scrap Regen", "Depot Multi-Service",
    "Nearest Armory Pods" };
static const char* const kShimCategoryAiBehavior[] = {
    "Smart Scavengers", "Scav Threat Avoid", "Smart Stuck Escape", "Squad Formations", "Squad Combat AI",
    "Squad Focus Fire", "Legacy Tank AI", "AI ODF Tuning",
    "Turret AA Pitch", "Turret Attack Orders", "Howitzer Approach", "Howitzer Volley", "Legacy Cliff Avoidance",
    "AI Mine Volley", "Daywrecker Defence" };
static const char* const kShimCategoryRtsOverlays[] = {
    "Build Ghost", "Pending Build Ghost", "Power Range", "Strict Power Placement", "Waypoint Lines", "Producer Badges",
    "Idle Unit Alert", "Ammo Alert", "Scrap Full Alert", "Satellite Follow", "Attack Marks" };
static const char* const kShimCategoryRanges[] = {
    "Weapon Range", "Radar Range", "Mine Range", "Range Labels", "Satellite Unit Ranges", "Artillery Range", "Weapon Range HUD",
    "Command Pings", "Radar Pings" };
static const char* const kShimCategoryLobby[] = {
    "Map Filters+", "Map Letter Jump", "Map Mode Colors", "Lobby Ban Button", "Lobby Readouts", "Lobby Briefing", "Persistent Mutes",
    "MP Setup Screen", "Workshop Auto-Download" };

// ---- under System -------------------------------------------------------
// Filled when the page opens: every row that differs from the shipped
// openshim.ini, with Next Page in the last slot when they do not all fit.
static const char* const kShimCategoryChanged[] = { kShimRowNextPage };
static const char* const kShimCategoryFixes[] = {
    "Pod Wait Fix", "AI Map Spots Fix", "AI Build Plan Fix", "AI Multi-Producer", "APC Allied Deploy", "Splinter Fix", "Howitzer Fix",
    "Tug Cargo Deploy", "Recycle Fix", "Build Order Fix", "Builder Cleanup", "Material Guard", "Sniper Eject Aim",
    "Precise Timestep", "Map List Fixes" };
static const char* const kShimCategoryExperimental[] = {
    "Per-Frame Mouse", "Run in Background", "Vehicle Geometry", "DX11 Flip Model", "Terrain Tessellation" };
static const char* const kShimCategorySupport[] = {
    "Bug Report Zip", "Crash Dumps", "Hitch Logging", "Run Benchmark" };

struct ShimSettingsCategory
{
    const char* name;   // tile caption
    const char* title;  // screen title
    const char* blurb;  // hub hover text, and the description of the row that opens the page
    const char* const* rows;
    size_t rowCount;
};

#define BZR_SHIM_CATEGORY(name, title, blurb, rows) \
    { name, title, blurb, rows, sizeof(rows) / sizeof(rows[0]) }
static constexpr ShimSettingsCategory kShimSettingsCategories[] =
{
    // The nine hub tiles, in tile order. Everything after them is a subpage.
    BZR_SHIM_CATEGORY("Common", "COMMON SETTINGS",
        "The settings most players look for, in one place. Each one is also on its own page.", kShimCategoryCommon),
    BZR_SHIM_CATEGORY("Video", "VIDEO",
        "Renderer, quality, brightness, VSync and frame rate; effects, lighting, terrain, display and performance open from here.", kShimCategoryVideo),
    BZR_SHIM_CATEGORY("Audio", "AUDIO",
        "Master volume, background music, unit voices, alerts and subtitles.", kShimCategoryAudio),
    BZR_SHIM_CATEGORY("HUD", "HUD",
        "Radar size, resource readouts, target popup and HUD fading; reticle, damage and color pages open from here.", kShimCategoryHud),
    BZR_SHIM_CATEGORY("Controls", "CONTROLS",
        "Key bindings, raw mouse input, input smoothing and the satellite view.",
        kShimCategoryControls),
    BZR_SHIM_CATEGORY("Gameplay", "GAMEPLAY",
        "Single-player aiming, turbo and game speed; base, economy and AI behaviour open from here.", kShimCategoryGameplay),
    BZR_SHIM_CATEGORY("Commands", "COMMANDS",
        "Unit command extras: target your own units and buildings, area select, Hold, queues and building at navs; overlays and ranges open from here.",
        kShimCategoryCommands),
    BZR_SHIM_CATEGORY("Multiplayer", "MULTIPLAYER",
        "Connection route, the socket layer, vehicle flags, lobby features and bans.",
        kShimCategoryMultiplayer),
    BZR_SHIM_CATEGORY("System", "SYSTEM",
        "Changed settings, AutoSave, career statistics and OpenShim updates; fixes, experiments and support open from here.", kShimCategorySystem),

    BZR_SHIM_CATEGORY("Accessibility", "ACCESSIBILITY",
        "Text size, narration, subtitles, mono audio, color vision, and calmer flashes and shake.", kShimCategoryAccessibility),
    BZR_SHIM_CATEGORY("Reticle", "RETICLE / HIT FEEDBACK",
        "Custom reticle appearance and single-player feedback.", kShimCategoryReticle),
    BZR_SHIM_CATEGORY("HUD Colors", "HUD COLORS",
        "Radar, cockpit meters and unit-bar colors. Default rows follow the base palette.", kShimCategoryPalette),
    BZR_SHIM_CATEGORY("Damage", "DAMAGE INDICATORS",
        "Directional feedback for incoming weapon damage in single player.", kShimCategoryDamage),
    BZR_SHIM_CATEGORY("Fading", "HUD FADING BY METER",
        "Choose which HUD parts fade while idle and how faint they get. Critical warnings stay visible.", kShimCategoryFading),
    BZR_SHIM_CATEGORY("Fade Timing", "FADE TIMING",
        "How long each HUD part waits before it fades, and how fast it fades.", kShimCategoryFadeTiming),
    BZR_SHIM_CATEGORY("Effects", "VISUAL EFFECTS",
        "Faction color jets, destruction chunks, muzzle effects, shell casings, person gibs and player paint.",
        kShimCategoryEffects),
    BZR_SHIM_CATEGORY("Terrain", "TERRAIN",
        "HD ground tiles, live terrain paint, ice depth and ground shading.", kShimCategoryTerrain),
    BZR_SHIM_CATEGORY("Screen FX", "SCREEN EFFECTS",
        "Screen-space ambient occlusion and the cinematic look. DX11 Enhanced only; changes apply live.",
        kShimCategoryScreenFx),
    BZR_SHIM_CATEGORY("Debris & Gibs", "DEBRIS & GIBS",
        "Destruction chunks, shell casings, skinned person gibs, gore and mesh-accurate impacts.",
        kShimCategoryDebrisGibs),
    BZR_SHIM_CATEGORY("Lighting", "LIGHTING",
        "Headlights, the pilot flashlight and DX11 local lights.", kShimCategoryLighting),
    BZR_SHIM_CATEGORY("Display", "DISPLAY OUTPUT",
        "Which monitor the game opens on, the resolution list, and HDR displays.", kShimCategoryDisplay),
    BZR_SHIM_CATEGORY("Performance", "PERFORMANCE",
        "CPU, GPU and drawing savings for busy scenes. Rendering and timing only.",
        kShimCategoryPerformance),
    BZR_SHIM_CATEGORY("Quality", "QUALITY PRESETS",
        "One click sets the costly graphics rows together. Every other row is left alone, and each row can still be changed by itself afterwards.",
        kShimCategoryQuality),
    BZR_SHIM_CATEGORY("Controller", "CONTROLLER",
        "Gamepad in-mission controls and menu-cursor tuning.",
        kShimCategoryController),
    BZR_SHIM_CATEGORY("Economy", "BASE & ECONOMY",
        "Rally points, unit and building caps, pilot and scrap regeneration, and the supply depot.", kShimCategoryEconomy),
    BZR_SHIM_CATEGORY("AI Behavior", "AI BEHAVIOR",
        "Single-player scavenger, turret, tank and artillery AI behaviour.",
        kShimCategoryAiBehavior),
    BZR_SHIM_CATEGORY("RTS Overlays", "RTS OVERLAYS",
        "Build ghosts, power range, waypoint lines, producer badges, alerts and attack marks.",
        kShimCategoryRtsOverlays),
    BZR_SHIM_CATEGORY("Ranges", "RANGES & PINGS",
        "Weapon, radar, mine and artillery range rings, arc labels and command/radar pings.",
        kShimCategoryRanges),
    BZR_SHIM_CATEGORY("Lobby", "LOBBY",
        "Map list filters, lobby readouts, ban button, briefing, persistent mutes and MP setup screen.",
        kShimCategoryLobby),
    BZR_SHIM_CATEGORY("Changed", "CHANGED SETTINGS",
        "Every setting that differs from how OpenShim ships. Click a value here to change it.", kShimCategoryChanged),
    BZR_SHIM_CATEGORY("Fixes", "FIXES",
        "Switches for confirmed Redux engine defects. Leave these on unless "
        "you are chasing a regression.", kShimCategoryFixes),
    BZR_SHIM_CATEGORY("Experimental", "EXPERIMENTAL",
        "Features still being tested. Check the notes before turning one on.",
        kShimCategoryExperimental),
    BZR_SHIM_CATEGORY("Support", "SUPPORT",
        "The bug report zip, crash dumps, hitch logging and the benchmark.", kShimCategorySupport),
};
#undef BZR_SHIM_CATEGORY

constexpr size_t kShimSettingsCategoryCount = sizeof(kShimSettingsCategories) / sizeof(kShimSettingsCategories[0]);

constexpr bool ShimSameText(const char* a, const char* b)
{
    for (; *a && *a == *b; ++a, ++b)
    {
    }
    return *a == *b;
}

// Index of the category called `name`, or kShimSettingsCategoryCount.
constexpr size_t ShimCategoryIndex(const char* name)
{
    for (size_t i = 0; i < kShimSettingsCategoryCount; ++i)
        if (ShimSameText(kShimSettingsCategories[i].name, name))
            return i;
    return kShimSettingsCategoryCount;
}

// A shortcut page repeats rows that live on another page; every other page
// is a row's one home (tests/options_ui_l10n_tests.cpp).
constexpr bool IsShimShortcutCategory(size_t category)
{
    return category == ShimCategoryIndex("Common") || category == ShimCategoryIndex("Accessibility");
}

struct ShimLinkRow
{
    const char* label;
    size_t category;
};

static constexpr ShimLinkRow kShimLinkRows[] =
{
    { kShimRowAccessibility, ShimCategoryIndex("Accessibility") },
    { kShimRowReticle, ShimCategoryIndex("Reticle") },
    { kShimRowPalette, ShimCategoryIndex("HUD Colors") },
    { kShimRowDamage, ShimCategoryIndex("Damage") },
    { kShimRowFading, ShimCategoryIndex("Fading") },
    { kShimRowFadeTiming, ShimCategoryIndex("Fade Timing") },
    { kShimRowEffects, ShimCategoryIndex("Effects") },
    { kShimRowTerrain, ShimCategoryIndex("Terrain") },
    { kShimRowScreenFx, ShimCategoryIndex("Screen FX") },
    { kShimRowDebrisGibs, ShimCategoryIndex("Debris & Gibs") },
    { kShimRowLighting, ShimCategoryIndex("Lighting") },
    { kShimRowDisplay, ShimCategoryIndex("Display") },
    { kShimRowPerformance, ShimCategoryIndex("Performance") },
    { kShimRowController, ShimCategoryIndex("Controller") },
    { kShimRowEconomy, ShimCategoryIndex("Economy") },
    { kShimRowAiBehavior, ShimCategoryIndex("AI Behavior") },
    { kShimRowRtsOverlays, ShimCategoryIndex("RTS Overlays") },
    { kShimRowRanges, ShimCategoryIndex("Ranges") },
    { kShimRowLobby, ShimCategoryIndex("Lobby") },
    { kShimRowChanged, ShimCategoryIndex("Changed") },
    { kShimRowFixes, ShimCategoryIndex("Fixes") },
    { kShimRowExperimental, ShimCategoryIndex("Experimental") },
    { kShimRowSupport, ShimCategoryIndex("Support") },
};
constexpr size_t kShimLinkRowCount = sizeof(kShimLinkRows) / sizeof(kShimLinkRows[0]);

constexpr bool ShimLinkRowsResolve()
{
    for (const ShimLinkRow& link : kShimLinkRows)
        if (link.category >= kShimSettingsCategoryCount)
            return false;
    return true;
}
static_assert(ShimLinkRowsResolve(), "every link row names a category");
