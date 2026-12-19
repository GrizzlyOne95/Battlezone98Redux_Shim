#pragma once
// Single-player player paint ([SinglePlayer] PlayerPaint, Docs/SP_PLAYER_PAINT.md).
// Render-only: the local player's own ship gets a per-variant clone of its
// materials whose en-high passes bind a team mask and set teamPaint. Other
// units keep stock paint. Off outside DX11 Enhanced; also runs in network games, except co-op maps.

#include <cstdint>
#include <string>
#include <string_view>

namespace BZROpenShim::SpPlayerPaint
{
    inline constexpr const char* kOverridesIniSection = "SinglePlayerPaintOverrides";

    // Options-menu change (any thread): the frame tick re-reads the ini.
    void RequestReload();

    // True when the active render profile supports player paint (DX11 Enhanced
    // with Ogre exports resolved).
    bool CanPaintOnCurrentProfile();

    // Active [SinglePlayer] PlayerPaint key ("stock" when unset/unknown).
    const char* ReadConfiguredVariantKey();

    // Per-ship override from [SinglePlayerPaintOverrides] <hullKey>, or "" when
    // none is set (inherits global). Returns "stock" when explicitly overridden
    // to stock, or a valid kVariants key.
    std::string ReadOverrideVariantKey(std::string_view hullKey);

    // Effective variant key for `hullKey`: override if set, else global PlayerPaint.
    std::string ReadEffectiveVariantKey(std::string_view hullKey);

    // Effective variant key for an arbitrary Ogre::Entity (inspects its hull
    // material to find hullKey, then checks override -> global).
    std::string ReadEffectiveVariantKeyForEntity(void* entity);

    // True if any per-ship override is currently set in openshim.ini.
    bool HasAnyOverrides();

    // Persist [SinglePlayer] PlayerPaint (and trigger RequestReload()).
    bool SaveGlobalVariantKey(std::string_view variantKey);

    // Persist [SinglePlayerPaintOverrides] <hullKey> = <variantKey> (pass "" or
    // "inherit" to clear the override so the ship inherits global). Triggers
    // RequestReload().
    bool SaveOverrideVariantKey(std::string_view hullKey, std::string_view variantKey);

    // Paint an arbitrary Ogre::Entity (e.g. VehiclePreview's 3D preview model)
    // with `variantKey` (or restore stock when null/"stock"). Safe to call on
    // the render/engine thread outside a mission. Supports calling repeatedly
    // on the same entity without recreating it. Returns true if at least one
    // SubEntity was painted or restored cleanly.
    bool PaintExternalEntity(void* entity, const char* variantKey);

    // Co-op maps only (SDK OpenShimSetCraftPaint / OpenShimGetLocalCraftPaint,
    // any thread): the mission script asks for a craft to show a paint, and
    // reads the one the local player chose for the craft they are in. Display
    // only. Null/"stock" gives the craft its own material back. False when
    // paint is not running in a co-op map, or the key is unknown.
    bool SetCraftPaint(uint32_t handle, const char* variantKey);
    bool GetLocalCraftPaint(uint32_t& handle, const char*& variantKey);

    // Release material clones created for external/preview entities.
    void ReleaseExternalClones();
}

namespace BZROpenShim
{
    // World render-queue hook (bzr_hooks.cpp): evaluates the mission at its
    // first world render and installs the frame listener once.
    void SpPlayerPaintRenderFrameTick();
    void SpPlayerPaintNotifyMissionRunStateChanged(bool running);
    void SpPlayerPaintNotifySceneEntitiesDestroyed();
    void SpPlayerPaintSetSceneTeardownSeam(bool installed);
}
