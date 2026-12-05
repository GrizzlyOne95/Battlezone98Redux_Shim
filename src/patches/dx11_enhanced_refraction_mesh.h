// dx11_enhanced_refraction_mesh.h
//
// Mesh method of the DX11 Enhanced special refraction (internal to
// dx11_enhanced_refraction.cpp; Docs/DX11_ENHANCED_SPECIAL_REFRACTION.md,
// "Mesh method"). Render thread only.
#pragma once

#include "dx11_enhanced_refraction_policy.h"

#include <d3d11.h>

#include <cstddef>

namespace BZROpenShim::RefractionMesh
{
    struct Candidate
    {
        void* object = nullptr; // GameObject (arena slot)
        RefractionPolicy::SpecialKind kind = RefractionPolicy::SpecialKind::None;
        float seed = 0.0f;
    };

    // frameStarted, after the sim frame's bridge update (FUN_00680bd0) and
    // before the scene is traversed. `enabled` false restores everything.
    // `candidates` are the units that passed the visibility rule this frame.
    void Update(const Candidate* candidates, size_t count, bool enabled);

    // Ogre frameEnded: puts the stock materials back on cloaked Entities for
    // the sim frame (Update swaps again at frameStarted), so game code that
    // captures SubEntity materials (the fade wrapper FUN_006616a0) never
    // captures ours. A unit that is no longer provably the same is forgotten.
    void FrameEnded();

    // Drawn with the mesh this frame (no ellipse for it).
    bool Covers(const void* object);

    // Any unit drawn with the mesh this frame: the seam pass must copy.
    bool WantsSceneCopy();

    // At the seam, render thread, inside the caller's saved context state
    // with the render targets unbound: copies (or resolves) the scene target
    // into the Ogre texture the mesh materials sample. False when the
    // texture does not match yet (it is resized at the next frameStarted).
    bool CopyScene(ID3D11DeviceContext* context, ID3D11Texture2D* source, const D3D11_TEXTURE2D_DESC& sourceDesc,
                   DXGI_FORMAT viewFormat);

    // The seam found a target it cannot copy: the mesh path stands down for
    // the session (restored at the next frameStarted; ellipses remain).
    void NotifySceneTargetUnsupported();

    // Mission end (the debrief still renders this world): put every proven
    // Entity back and destroy the shells, then forget.
    void RestoreAll(const char* reason);

    // Mission start: forget whatever survived (no Ogre calls).
    void ForgetAll(const char* reason);

    // SceneManager::destroyAllEntities of the world scene, before Ogre frees
    // anything: destroy the shells, forget the swaps.
    void SceneTeardown(void* sceneManager);

    // Plugin shutdown: forget only; Ogre may already be gone.
    void Shutdown();
}
