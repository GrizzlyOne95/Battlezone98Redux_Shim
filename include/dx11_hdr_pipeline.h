#pragma once

#include <string>

namespace BZROpenShim
{
    // Opt-in DX11 Enhanced FP16 HDR world render target + 4-mip Dual-Kawase
    // linear bloom + unified ACES Filmic tonemap/dither at the world/HUD seam
    // ([DX11Enhanced] HdrPipeline = 1 / OPENSHIM_DX11_HDR=1).
    void InitializeDx11HdrPipeline();
    void ReloadDx11HdrPipelineConfig();
    void Dx11HdrPipelineRenderFrameTick();
    // After a resource group is parsed: rebinds the stock sniper scope screen
    // to an HDR-aware twin (#1697).
    void Dx11HdrScopeDecodeAfterResourceGroup(const std::string& group);
    // If the FP16 HDR scene pass is currently active on the main viewport,
    // resolves bloom + tonemap into the original 8-bit LDR target and restores
    // it so post-tonemap passes (FXAA, cinematic look) run on encoded LDR
    // regardless of Ogre RenderQueueListener registration order. Render thread.
    void ResolveDx11HdrPipelineAtSceneBoundary();
    void ShutdownDx11HdrPipeline();
}
