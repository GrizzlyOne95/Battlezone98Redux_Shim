#pragma once

#include <cstdint>

struct ID3D11DeviceContext;
struct ID3D11DepthStencilView;
struct ID3D11ShaderResourceView;

namespace BZROpenShim
{
    struct SharedDepthView
    {
        ID3D11ShaderResourceView* singleSampleSrv = nullptr; // R32_FLOAT (sample 0 if MSAA) or direct copy SRV
        ID3D11ShaderResourceView* rawCopySrv = nullptr;      // Texture2DMS or Texture2D copy SRV
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t sampleCount = 1;
    };

    // Copies the bound main DSV once per frameToken and resolves MSAA sample 0
    // into a shared R32_FLOAT texture so VolumetricFog, SSR, and TAA reuse one
    // depth copy instead of duplicating full-res MSAA depth copies and VRAM.
    bool AcquireSharedSceneDepth(ID3D11DeviceContext* ctx,
                                 ID3D11DepthStencilView* mainDsv,
                                 uint64_t frameToken,
                                 SharedDepthView& outView);

    void ShutdownSharedSceneDepth();
}
