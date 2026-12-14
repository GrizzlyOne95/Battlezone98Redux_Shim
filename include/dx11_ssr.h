#pragma once

#include <cstdint>

struct ID3D11DeviceContext;
struct ID3D11DepthStencilView;
struct ID3D11ShaderResourceView;

namespace BZROpenShim
{
    struct SsrCompositeBinding
    {
        ID3D11ShaderResourceView* ssrSrv = nullptr; // half-res R16G16B16A16F (rgb = reflection, a = weight)
        float strength = 0.0f;                      // 0 = inactive
    };

    void InitializeDx11Ssr();
    void ReloadDx11SsrConfig();
    bool Dx11SsrRender(ID3D11DeviceContext* ctx,
                       ID3D11ShaderResourceView* hdrColorSrv,
                       ID3D11DepthStencilView* mainDsv,
                       uint32_t fullWidth,
                       uint32_t fullHeight,
                       uint64_t frameToken,
                       SsrCompositeBinding& outBinding);
    void ShutdownDx11Ssr();
}
