#pragma once
// OpenShim's own shell screens.
//
// Redux builds every shell screen in one factory switch (ShellScreenFactory)
// and navigates by pushing screen ids onto a history vector. OpenShim screens
// join that system rather than drawing over a stock screen: the factory is
// detoured, and an id registered here is built by OpenShim the way a stock
// screen is built -- the stock "Top Screen" view (background and the four
// border views), a painted 1440x1080 centre panel, and stock widgets on top.
// The shell then treats it like any other screen: it fades in and out, sits
// on the history stack, answers Esc with Back, and is destroyed by the shell.
//
// Internal API. Not part of the plugin SDK.

#include <cstdint>

namespace BZROpenShim::ShellScreens
{
    // History ids for OpenShim screens. Stock ids stop at 0x2A; these sit far
    // above them so a later stock screen cannot collide.
    inline constexpr uint32_t kCustomScreenIdBase = 0x4F530000;  // 'OS' << 16
    inline constexpr uint32_t kCareerScreenId = kCustomScreenIdBase + 1;
    // OpenShim Options: the hub reached from the stock Options screen, and
    // one screen per settings category (base + category index).
    inline constexpr uint32_t kOptionsHubScreenId = kCustomScreenIdBase + 2;
    // Multiplayer pre-lobby ([Network] PreLobby): nickname, flag and server
    // status before the lobby.
    inline constexpr uint32_t kPreLobbyScreenId = kCustomScreenIdBase + 3;
    // +4 is the existing Menu Colors screen (menu_theme.h).
    inline constexpr uint32_t kLanScreenId = kCustomScreenIdBase + 5;
    // Banned Players list with per-entry Unban (bans_screen.cpp).
    inline constexpr uint32_t kBansScreenId = kCustomScreenIdBase + 6;
    // Single-player Database: unit entries and campaign briefings (database_screen.cpp).
    inline constexpr uint32_t kDatabaseScreenId = kCustomScreenIdBase + 7;
    // Stock campaign RESET PROGRESS confirmation (campaign_reset.cpp).
    inline constexpr uint32_t kCampaignResetScreenId = kCustomScreenIdBase + 8;
    // Skirmish setup (skirmish_screen.cpp), opened from Single Player.
    inline constexpr uint32_t kSkirmishScreenId = kCustomScreenIdBase + 9;
    // Customize Ship screen (customize_ship_screen.cpp), opened from Options > Video > Effects > Paint.
    inline constexpr uint32_t kCustomizeShipScreenId = kCustomScreenIdBase + 10;
    inline constexpr uint32_t kOptionsCategoryScreenIdBase = kCustomScreenIdBase + 0x10;
    // Category screens are kOptionsCategoryScreenIdBase + 0 .. + count - 1.
    inline constexpr uint32_t kOptionsCategoryScreenIdCount = 48;

    // Adds the screen's children to `screen` (a constructed Top Screen). Runs
    // inside the shell's factory call, on the UI thread, which is the point
    // where stock screens build theirs; a widget built later, from a click,
    // draws its caption but not its frame. Returning false only logs: the
    // shell still gets the (partly built) screen, and Esc still leaves it.
    using BuildFn = bool (*)(void* screen);
    // Called as the shell destroys the screen, before its children go.
    using ClosedFn = void (*)(void* screen);
    // Runs every frame the screen is live, after the stock per-frame update
    // (cUI_View slot 13), on the UI thread. Runs under SEH; a fault is logged
    // once and the screen carries on.
    using TickFn = void (*)(void* screen);
    // A typed character (cUI_View slot 2). Return true when consumed; false
    // hands the character to the stock dispatcher.
    using CharFn = bool (*)(void* screen, uint8_t ch);

    struct ScreenDef
    {
        uint32_t id;
        const char* name;
        BuildFn build;
        ClosedFn closed;
        TickFn tick = nullptr;
        CharFn onChar = nullptr;
    };

    // Binds the engine rows and installs the factory detour on first use.
    // False when this build cannot host OpenShim screens.
    bool RegisterScreen(const ScreenDef& def);
    bool IsAvailable();

    // Runs `built` on each stock screen of id `stockId` right after the stock
    // factory returns it, still inside the factory call (so widgets added
    // there draw their frames). Runs under SEH; a fault is logged and the
    // screen is returned as built. Installs the factory detour on first use.
    using StockBuiltFn = void (*)(void* screen);
    bool ObserveStockScreen(uint32_t stockId, StockBuiltFn built);

    // Navigation from a button callback. `fromScreen` is the live screen the
    // click came from (any stock or OpenShim screen); its shell manager does
    // the transition, at the end of the frame, exactly as for a stock button.
    bool RequestScreen(void* fromScreen, uint32_t id);
    bool Back(void* fromScreen);

    // The live screen built for `id`, or null when it is not on screen.
    void* LiveScreen(uint32_t id);
    // The id the shell factory built `screen` with, when it is the screen the
    // factory built last (stock or OpenShim); 0 otherwise. The shell's
    // current-type global names the loop's entry screen, not a screen a Back
    // button reached by popping the history.
    uint32_t BuiltScreenId(void* screen);

    // ---- widget kit -------------------------------------------------------
    // Coordinates are the shell's 1440x1080 design space, as in the stock
    // screen constructors.
    struct Rect
    {
        float x, y, w, h;
    };

    struct ButtonSkin
    {
        const char* off;
        const char* over;
        const char* on;
    };

    // Native slider owned by its container; values and range are finite 0..255.
    bool SlidersAvailable();
    void* AddSlider(void* container, void* layoutParent, const char* name, const Rect& rect, float maximum, float value);
    bool SetSliderValue(void* slider,float value);
    float SliderValue(void* slider);

    // Stock skins.
    extern const ButtonSkin kSkinTopCorner;   // topcorner / topcrnhv / topcrnck, 342x77
    extern const ButtonSkin kSkinToMainMenu;  // tomnoff / tomnon / tomnclk, 369x68

    // Stock cUI_View flags for a screen-sized panel (as Middle_Overlay and the
    // other stock centre panels) and for controls.
    inline constexpr uint32_t kPanelFlags = 0x60;
    inline constexpr uint32_t kControlFlags = 0x20;
    // Large centred title text, as the stock "MISSION FAILED" header.
    inline constexpr uint32_t kTitleLabelFlags = 0x9020;

    // Every widget is constructed with a layout parent and then attached to a
    // container, which is how the stock constructors do it: the centre panel
    // is attached to the screen, and every control -- including the
    // top-corner Back button, whose layout parent is null -- is attached to
    // the centre panel.
    //
    // A view showing `texture` (may be null).
    void* AddPanel(void* container, void* layoutParent, const char* name, const Rect& r,
                   const char* texture, uint32_t flags = kPanelFlags);
    void* AddLabel(void* container, void* layoutParent, const char* name, const Rect& r,
                   const char* text, uint32_t flags = kControlFlags);
    // `textOffset` is the stock ctor's caption inset (28 for the top-corner
    // Back button). `onClick` is a plain cdecl callback, as stock buttons use.
    // `onHover` fires when the button's hover state changes, entering or
    // leaving, so it cannot tell which by itself; read CursorDesignPoint.
    // A skin whose `off` is null shows nothing at rest, like the stock option
    // buttons, which sit over slots painted into the panel.
    using HoverFn = void(__cdecl*)(void* param);
    void* AddButton(void* container, void* layoutParent, const char* name, const Rect& r,
                    const char* text, const ButtonSkin& skin, float textScale,
                    float textOffset, void(__cdecl* onClick)(), HoverFn onHover = nullptr);
    void SetLabelText(void* label, const char* text);
    // Owned decorative panels only. Rebuilds their quad after a design-space
    // rectangle/tint change. False when the released UI adapter is unavailable.
    bool SetPanelRectColor(void* panel, const Rect& rect, uint32_t argb);
    float WidgetLayoutScale(void* widget);
    float ActiveLayoutScale();
    bool ClientSize(float& width, float& height);

    // The cursor in the 1440x1080 design space of the centred content area
    // (the shell scales by client height and centres horizontally). False
    // when the game window is not in front.
    bool CursorDesignPoint(float& x, float& y);
    inline bool Contains(const Rect& r, float x, float y)
    {
        return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
    }

    // True when an OpenShim UI texture is deployed (loose file in openshim\ui,
    // or for one release the legacy BZ_ASSETS_CORE\common\ui\CustomWidgets
    // folder). Screens fall back to the bare stock background when their
    // panel art is missing rather than showing a missing texture.
    bool IsTextureDeployed(const char* textureName);

    // Registers <game dir>\openshim\ui as a FileSystem location in Ogre's
    // "General" group (non-recursive), so the bare names OpenShim gives the
    // engine (widget textures, odyssey.ogv) resolve there. Main thread only.
    // Registers once; until it succeeds (Ogre not ready, folder not there
    // yet) every call retries, and each failure kind is logged once.
    // Returns true only once openshim\ui is registered with Ogre.
    bool EnsureOpenShimUiResourceLocation();
}
