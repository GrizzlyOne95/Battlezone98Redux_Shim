#pragma once

namespace BZROpenShim
{
    // Opt-in DX11 Enhanced FP16 HDR world render target + 4-mip Dual-Kawase
    // linear bloom + unified ACES Filmic tonemap/dither at the world/HUD seam
    // ([DX11Enhanced] HdrPipeline = 1 / OPENSHIM_DX11_HDR=1).
    void InitializeDx11HdrPipeline();
    void ReloadDx11HdrPipelineConfig();
    void Dx11HdrPipelineRenderFrameTick();
    void ShutdownDx11HdrPipeline();
}
