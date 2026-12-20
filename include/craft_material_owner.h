#pragma once
// Craft material owner (issue #1592, Docs/CRAFT_MATERIAL_OWNER.md).
//
// One owner for the material a craft part shows on top of its own. A feature
// sets state on a craft (player paint, SetPaint; craft lights, SetLightsOff)
// and the owner makes every part show the material for that state: the part's own material when
// the state is empty, else one copy per root and state, shared by every part
// with the same root and state. Nothing is restored from memory; the decision
// logic is include/craft_material_owner_policy.h.
//
// GPU skinning stays the owner of the vertex stage. The owner asks it whether
// it has a part (GpuSkinningHoldsPart) and hands its copies over through
// OpenShimAdoptSurfaceVariant; it does not read GPU skinning's names.
//
// No lifecycle of its own yet: player paint (sp_player_paint.cpp) is the only
// client and drives it from its frame listener, under its fault guards.
// Everything here runs on the render thread.
#include <cstdint>
#include <string>

namespace BZROpenShim::SpPlayerPaint
{
    struct Variant;
}

namespace BZROpenShim::CraftMaterials
{
    // True once the OgreMain exports the owner calls are resolved.
    bool Available();

    // Frame start, before any other call of the frame.
    void BeginFrame();

    // The craft's root Ogre::Entity while the live scene owns it, else null.
    void* CraftEntity(uint32_t handle);

    // The [SinglePlayerPaintOverrides] key of an entity's hull, "" when none
    // of its parts has a paint mask.
    std::string HullKey(void* entity);

    // The craft's paint: a SpPlayerPaint variant, null for none. Takes effect
    // at the next Settle().
    void SetPaint(uint32_t handle, const SpPlayerPaint::Variant* variant);

    // The craft's lights: off for a craft with nobody in it ([Graphics]
    // CraftLights, craft_lights.cpp). Takes effect at the next Settle().
    void SetLightsOff(uint32_t handle, bool off);

    // Makes every craft show its state. A craft whose state is empty gets its
    // own materials back and is forgotten.
    void Settle();

    // Mission end, world still drawn: every craft gets its own materials
    // back, then as Forget().
    void RestoreAll();

    // World gone: drops every craft and removes the materials the owner made.
    void Forget();

    // A material that refused one paint may take another (setting changed).
    void RetryRefused();

    // Where the owner was, for a fault message.
    const char* Stage();

    // The Customize Ship preview model, outside a mission: paints an entity
    // directly (null: its own materials). True when a part was painted or
    // put back.
    bool PaintPreviewEntity(void* entity, const SpPlayerPaint::Variant* variant);
    void ReleasePreviewMaterials();
}
