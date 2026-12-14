#pragma once

#include <cstdint>

struct ID3D11DeviceContext;
struct ID3D11DepthStencilView;
struct ID3D11ShaderResourceView;

namespace BZROpenShim
{
    struct VolumetricFogCompositeBinding
    {
        ID3D11ShaderResourceView* froxelSrv = nullptr; // 3D integrated scatter+transmittance
        ID3D11ShaderResourceView* depthSrv = nullptr;  // single-sample R32F full-res depth
        float projParams[4] = {};                      // P22, P23, P32, clearDepth
        float froxelParams[4] = {};                    // nearZ, invNearZ, invLogRatio, intensity (0 = inactive)
    };

    void InitializeDx11VolumetricFog();
    void ReloadDx11VolumetricFogConfig();
    void Dx11VolumetricFogRenderFrameTick();
    bool Dx11VolumetricFogRender(ID3D11DeviceContext* ctx,
                                 ID3D11DepthStencilView* mainDsv,
                                 uint32_t fullWidth,
                                 uint32_t fullHeight,
                                 VolumetricFogCompositeBinding& outBinding);
    void ShutdownDx11VolumetricFog();
}
