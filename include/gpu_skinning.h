#pragma once

#include <cstdint>

namespace BZROpenShim
{
    // Name prefix of every material clone this feature creates.
    constexpr const char* kGpuSkinCloneRoot = "OpenShim/GpuSkin/";

    // Hardware skinning for skeletal craft on Direct3D 11.
    //
    // On unless [Experimental] GpuSkinning = 0 (or OPENSHIM_GPU_SKINNING=0).
    // The setting is read when a mission starts, so a change applies on the
    // next mission load. Each eligible entity gets runtime clones of its
    // materials whose vertex programs (and shadow caster program) are
    // hardware-skinned twins of the installed ones; anything the transform
    // cannot prove compatible stays on Ogre's CPU path. Any fault disables the
    // feature for the rest of the process.
    //
    // Output is not bit-identical to the CPU path: shader float math reorders
    // the blend, so silhouettes can move by sub-pixel amounts.
    // See reverse_engineering/notes/gpu_skinning_investigation_20261020.md.

    void GpuSkinningNotifyMissionRunStateChanged(bool running);

    // From SceneManager::destroyAllEntities, the real end of a mission's
    // world. Once the seam is installed, a new generation starts only after
    // it; without the seam, at the next world render.
    void GpuSkinningSetSceneTeardownSeam(bool installed);
    void GpuSkinningNotifySceneEntitiesDestroyed();

    // Called from the render queue hook on the render thread. Installs the
    // frame listener that does the work at frame start; otherwise one load.
    void GpuSkinningRenderFrameTick();

    // Instanced twins for gpu_instancing.h. True while the mission's
    // GpuSkinning and GpuInstancing settings are both on and nothing failed.
    bool GpuSkinningInstancingActive();
    // How much of a renderable's light list a twin pass's programs read: the
    // first `depth` entries, and the list's length when `count`. Members whose
    // lists agree on that much render identically from one instanced draw.
    struct GpuSkinningTwinLights
    {
        uint16_t depth = 0xFFFF;
        bool count = true;
        // The twin's fragment program reads local-damage marks (Renderable
        // custom parameters 1400..1410): a member that has them set draws
        // singly, since one instanced draw carries only the leader's.
        bool singleIfMarked = false;
    };
    // The instanced twin of a skinned clone's pass (render thread), or null.
    void* GpuSkinningInstancedTwinPass(const void* pass, GpuSkinningTwinLights* lights);
    // True for a pass whose vertex program skins on the GPU, with or without an
    // instanced twin (transparent and per-light passes never get one). Render
    // thread.
    bool GpuSkinningIsSkinnedPass(void* pass);
    // For the craft material owner (craft_material_owner.cpp): true when
    // `material` is what GPU skinning has on this SubEntity now, or what a
    // queued surface variant will put there. The owner then copies that
    // material, which keeps its vertex programs, and hands the copy over
    // through OpenShimAdoptSurfaceVariant. Render thread.
    bool GpuSkinningHoldsPart(void* entity, unsigned int index, const char* material);
    // Increments at every mission start that enables the feature.
    uint32_t GpuSkinningGeneration();
}
