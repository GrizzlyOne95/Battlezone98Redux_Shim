#pragma once

namespace BZROpenShim
{
    // Hardware comparison sampler (s15) + magic flag (t31) for DX11 Enhanced
    // PSSM v2 rotated Vogel-disk PCF. Fails closed on non-DX11 / non-Enhanced.
    void InitializeDx11EnhancedShadowPcf();
    void Dx11EnhancedShadowPcfRenderFrameTick();
    void ShutdownDx11EnhancedShadowPcf();
}
