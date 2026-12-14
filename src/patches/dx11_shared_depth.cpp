// dx11_shared_depth.cpp
//
// Shared per-frame DX11 scene-depth cache (single CopyResource + MSAA sample-0
// R32_FLOAT resolve per frame, reused by VolumetricFog, SSR, and TAA).
#include "dx11_shared_depth.h"
#include "d3d_compile_cache.h"
#include "shim_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstring>
#include <mutex>

namespace BZROpenShim
{
    namespace
    {
        using Microsoft::WRL::ComPtr;

        constexpr char kComponent[] = "dx11-depth";

        constexpr char kResolveShader[] = R"(
Texture2DMS<float> depthMsTex : register(t0);
RWTexture2D<float> depthOut : register(u0);
cbuffer Params : register(b0) { uint4 dims; };
[numthreads(8, 8, 1)]
void CSResolveDepthMsaa(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= dims.x || id.y >= dims.y)
        return;
    depthOut[id.xy] = depthMsTex.Load(int2(id.xy), 0);
}
)";

        struct Runtime
        {
            ComPtr<ID3D11Device> device;
            ComPtr<ID3D11DeviceContext> context;
            ComPtr<ID3D11ComputeShader> csResolve;
            ComPtr<ID3D11Buffer> constants;

            D3D11_TEXTURE2D_DESC desc{};
            ComPtr<ID3D11Texture2D> depthCopy;
            ComPtr<ID3D11ShaderResourceView> depthCopySrv;
            ComPtr<ID3D11Texture2D> depthResolved;
            ComPtr<ID3D11ShaderResourceView> depthResolvedSrv;
            ComPtr<ID3D11UnorderedAccessView> depthResolvedUav;

            uint64_t cachedFrameToken = 0;
            void* cachedSourceTex = nullptr;
            bool failed = false;

            void ReleaseSized()
            {
                desc = {};
                depthResolvedUav.Reset(); depthResolvedSrv.Reset(); depthResolved.Reset();
                depthCopySrv.Reset(); depthCopy.Reset();
                cachedFrameToken = 0;
                cachedSourceTex = nullptr;
            }

            void Reset()
            {
                ReleaseSized();
                constants.Reset();
                csResolve.Reset();
                context.Reset();
                device.Reset();
                failed = false;
            }
        };

        std::mutex g_Mutex;
        Runtime g_Runtime;

        DXGI_FORMAT DepthTypeless(DXGI_FORMAT f)
        {
            switch (f)
            {
            case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24G8_TYPELESS;
            case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_TYPELESS;
            case DXGI_FORMAT_R32G8X24_TYPELESS: case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: return DXGI_FORMAT_R32G8X24_TYPELESS;
            case DXGI_FORMAT_R16_TYPELESS: case DXGI_FORMAT_D16_UNORM: return DXGI_FORMAT_R16_TYPELESS;
            default: return DXGI_FORMAT_UNKNOWN;
            }
        }

        DXGI_FORMAT DepthSrvFmt(DXGI_FORMAT f)
        {
            switch (f)
            {
            case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
            case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
            case DXGI_FORMAT_R32G8X24_TYPELESS: case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
            case DXGI_FORMAT_R16_TYPELESS: case DXGI_FORMAT_D16_UNORM: return DXGI_FORMAT_R16_UNORM;
            default: return DXGI_FORMAT_UNKNOWN;
            }
        }

        bool EnsureDevice(ID3D11DeviceContext* ctx)
        {
            ComPtr<ID3D11Device> dev;
            ctx->GetDevice(&dev);
            if (!dev || dev->GetDeviceRemovedReason() != S_OK)
            {
                g_Runtime.Reset();
                return false;
            }
            if (g_Runtime.device.Get() == dev.Get() && g_Runtime.context.Get() == ctx)
                return !g_Runtime.failed;

            g_Runtime.Reset();
            g_Runtime.device = dev;
            g_Runtime.context = ctx;

            ComPtr<ID3DBlob> code, err;
            const HRESULT hr = CompileHlslCached(
                kResolveShader, std::strlen(kResolveShader), "dx11_shared_depth", nullptr,
                "CSResolveDepthMsaa", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
            D3D11_BUFFER_DESC cbDesc{};
            cbDesc.ByteWidth = 16;
            cbDesc.Usage = D3D11_USAGE_DEFAULT;
            cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;

            if (FAILED(hr) || !code ||
                FAILED(dev->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_Runtime.csResolve)) ||
                FAILED(dev->CreateBuffer(&cbDesc, nullptr, &g_Runtime.constants)))
            {
                g_Runtime.Reset();
                g_Runtime.failed = true;
                LogShimA(LogLevel::Warn, kComponent, "[DEPTH] failed to init shared depth resolver");
                return false;
            }
            return true;
        }

        bool EnsureSized(ID3D11Device* dev, const D3D11_TEXTURE2D_DESC& srcDesc)
        {
            if (g_Runtime.depthCopy &&
                g_Runtime.desc.Width == srcDesc.Width &&
                g_Runtime.desc.Height == srcDesc.Height &&
                g_Runtime.desc.Format == srcDesc.Format &&
                g_Runtime.desc.SampleDesc.Count == srcDesc.SampleDesc.Count &&
                g_Runtime.desc.SampleDesc.Quality == srcDesc.SampleDesc.Quality)
            {
                return true;
            }
            g_Runtime.ReleaseSized();

            const DXGI_FORMAT typeless = DepthTypeless(srcDesc.Format);
            const DXGI_FORMAT srvFmt = DepthSrvFmt(srcDesc.Format);
            if (typeless == DXGI_FORMAT_UNKNOWN || srvFmt == DXGI_FORMAT_UNKNOWN)
                return false;

            D3D11_TEXTURE2D_DESC cd{};
            cd.Width = srcDesc.Width; cd.Height = srcDesc.Height;
            cd.MipLevels = 1; cd.ArraySize = 1;
            cd.Format = typeless; cd.SampleDesc = srcDesc.SampleDesc;
            cd.Usage = D3D11_USAGE_DEFAULT; cd.BindFlags = D3D11_BIND_SHADER_RESOURCE;

            D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
            sd.Format = srvFmt;
            if (srcDesc.SampleDesc.Count > 1)
                sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
            else
            {
                sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                sd.Texture2D.MipLevels = 1;
            }

            if (FAILED(dev->CreateTexture2D(&cd, nullptr, &g_Runtime.depthCopy)) ||
                FAILED(dev->CreateShaderResourceView(g_Runtime.depthCopy.Get(), &sd, &g_Runtime.depthCopySrv)))
            {
                g_Runtime.ReleaseSized();
                return false;
            }

            if (srcDesc.SampleDesc.Count > 1)
            {
                D3D11_TEXTURE2D_DESC rd{};
                rd.Width = srcDesc.Width; rd.Height = srcDesc.Height;
                rd.MipLevels = 1; rd.ArraySize = 1;
                rd.Format = DXGI_FORMAT_R32_FLOAT; rd.SampleDesc.Count = 1;
                rd.Usage = D3D11_USAGE_DEFAULT;
                rd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
                if (FAILED(dev->CreateTexture2D(&rd, nullptr, &g_Runtime.depthResolved)) ||
                    FAILED(dev->CreateShaderResourceView(g_Runtime.depthResolved.Get(), nullptr, &g_Runtime.depthResolvedSrv)) ||
                    FAILED(dev->CreateUnorderedAccessView(g_Runtime.depthResolved.Get(), nullptr, &g_Runtime.depthResolvedUav)))
                {
                    g_Runtime.ReleaseSized();
                    return false;
                }
            }

            g_Runtime.desc = srcDesc;
            return true;
        }
    }

    bool AcquireSharedSceneDepth(ID3D11DeviceContext* ctx,
                                 ID3D11DepthStencilView* mainDsv,
                                 uint64_t frameToken,
                                 SharedDepthView& outView)
    {
        outView = {};
        if (!ctx || !mainDsv)
            return false;

        ComPtr<ID3D11Resource> res;
        mainDsv->GetResource(&res);
        ComPtr<ID3D11Texture2D> dsvTex;
        if (!res || FAILED(res.As(&dsvTex)))
            return false;

        D3D11_TEXTURE2D_DESC srcDesc{};
        dsvTex->GetDesc(&srcDesc);
        if (srcDesc.Width < 64 || srcDesc.Height < 64)
            return false;

        std::lock_guard<std::mutex> lock(g_Mutex);
        if (!EnsureDevice(ctx) || !EnsureSized(g_Runtime.device.Get(), srcDesc))
            return false;

        if (frameToken == 0 || g_Runtime.cachedFrameToken != frameToken || g_Runtime.cachedSourceTex != dsvTex.Get())
        {
            ctx->CopyResource(g_Runtime.depthCopy.Get(), dsvTex.Get());
            if (srcDesc.SampleDesc.Count > 1)
            {
                ID3D11ComputeShader* prevCs = nullptr;
                ID3D11ClassInstance* prevInst[D3D11_SHADER_MAX_INTERFACES] = {};
                UINT prevInstCount = D3D11_SHADER_MAX_INTERFACES;
                ID3D11ShaderResourceView* prevSrv = nullptr;
                ID3D11UnorderedAccessView* prevUav = nullptr;
                ID3D11Buffer* prevCb = nullptr;
                ctx->CSGetShader(&prevCs, prevInst, &prevInstCount);
                ctx->CSGetShaderResources(0, 1, &prevSrv);
                ctx->CSGetUnorderedAccessViews(0, 1, &prevUav);
                ctx->CSGetConstantBuffers(0, 1, &prevCb);

                const uint32_t dims[4] = { srcDesc.Width, srcDesc.Height, 0, 0 };
                ctx->UpdateSubresource(g_Runtime.constants.Get(), 0, nullptr, dims, 0, 0);
                ID3D11Buffer* cbuf = g_Runtime.constants.Get();
                ID3D11ShaderResourceView* srv = g_Runtime.depthCopySrv.Get();
                ID3D11UnorderedAccessView* uav = g_Runtime.depthResolvedUav.Get();
                ctx->CSSetShader(g_Runtime.csResolve.Get(), nullptr, 0);
                ctx->CSSetConstantBuffers(0, 1, &cbuf);
                ctx->CSSetShaderResources(0, 1, &srv);
                ctx->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
                ctx->Dispatch((srcDesc.Width + 7u) / 8u, (srcDesc.Height + 7u) / 8u, 1);

                ID3D11ShaderResourceView* nullSrv = nullptr;
                ID3D11UnorderedAccessView* nullUav = nullptr;
                ctx->CSSetShaderResources(0, 1, &nullSrv);
                ctx->CSSetUnorderedAccessViews(0, 1, &nullUav, nullptr);
                ctx->CSSetShader(prevCs, prevInst, prevInstCount);
                ctx->CSSetShaderResources(0, 1, &prevSrv);
                ctx->CSSetUnorderedAccessViews(0, 1, &prevUav, nullptr);
                ctx->CSSetConstantBuffers(0, 1, &prevCb);
                if (prevCs) prevCs->Release();
                for (UINT i = 0; i < prevInstCount; ++i) if (prevInst[i]) prevInst[i]->Release();
                if (prevSrv) prevSrv->Release();
                if (prevUav) prevUav->Release();
                if (prevCb) prevCb->Release();
            }
            g_Runtime.cachedFrameToken = frameToken;
            g_Runtime.cachedSourceTex = dsvTex.Get();
        }

        outView.singleSampleSrv = (srcDesc.SampleDesc.Count > 1)
            ? g_Runtime.depthResolvedSrv.Get()
            : g_Runtime.depthCopySrv.Get();
        outView.rawCopySrv = g_Runtime.depthCopySrv.Get();
        outView.width = srcDesc.Width;
        outView.height = srcDesc.Height;
        outView.sampleCount = srcDesc.SampleDesc.Count;
        return outView.singleSampleSrv != nullptr;
    }

    void ShutdownSharedSceneDepth()
    {
        std::lock_guard<std::mutex> lock(g_Mutex);
        g_Runtime.Reset();
    }
}
