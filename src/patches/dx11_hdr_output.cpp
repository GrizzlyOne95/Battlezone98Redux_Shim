// HDR10 display output for the DX11 renderer: [Graphics] HdrOutput (#1481).
//
// The game, and every OpenShim pass before Present, keeps producing the same
// 8-bit SDR frame it always has. With HdrOutput on, dxgi_flip_model.cpp makes
// the real swap chain 10-bit (R10G10B10A2) and hands Ogre an 8-bit proxy to
// draw into. At Present this file writes the proxy into the back buffer:
//
//   display in HDR  -> HDR10. The frame is decoded to linear light, placed at
//                      paper white, converted Rec.709 -> Rec.2020 and
//                      PQ-encoded; the swap chain's color space is
//                      RGB_FULL_G2084_NONE_P2020.
//   display in SDR  -> passthrough. The frame is copied unchanged and the swap
//                      chain stays RGB_FULL_G22_NONE_P709, so the picture is
//                      the one an 8-bit swap chain shows.
//
// The display is asked when the swap chain is created or resized, when DXGI
// reports its view of the desktop stale (Windows HDR toggled, monitor
// plugged) and when the window lands on another monitor.
//
// Highlights. An SDR frame has nothing above white. The DX11 Enhanced HDR
// pipeline does: its FP16 scene holds the sun, explosions and bloom cores
// above 1.0 before the tonemap squeezes them. Dx11HdrOutputSubmitScene is
// called from that pipeline's resolve with those linear inputs and renders a
// small map: how far above SDR white each pixel was, and how bright the
// tonemapped pixel came out. The present pass multiplies the SDR pixel up
// toward the display's peak by that weight, and drops the boost wherever the
// final frame is much darker than the scene was (the HUD drew over it).
// Without the pipeline (Redux profile, HDR & Bloom off, menus) the whole
// frame simply sits at paper white.
//
// This file hooks nothing and never calls a hooked swap-chain method
// (GetDesc, GetBuffer, Present, ResizeBuffers): the flip-model module calls
// in with its own lock held. The math, the shader text and the decisions are
// in include/dx11_hdr_output_policy.h and pinned by
// tests/dx11_hdr_output_policy_tests.cpp. Logged under [HDR Output].
#include "dx11_hdr_output.h"

#include "d3d_compile_cache.h"
#include "diagnostic_switch.h"
#include "dx11_hdr_output_policy.h"
#include "shim_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>

namespace BZROpenShim
{
    namespace
    {
        using Microsoft::WRL::ComPtr;

        constexpr char kComponent[] = "dx11-hdr-output";
        constexpr char kIniSection[] = "Graphics";

        using FnCreateDXGIFactory1 = HRESULT(WINAPI*)(REFIID, void**);

        struct Constants
        {
            float p0[4]; // paper white nits, headroom, SDR gamma, highlight map valid
            float p1[4]; // bloom strength, exposure
        };

        // Config. The switch latches on first read; the tunables are atomics
        // so the options page can re-read them from whichever thread it runs.
        std::once_flag g_RequestedOnce;
        bool g_Requested = false;
        std::atomic<float> g_PaperWhite{ HdrOutput::kDefaultPaperWhiteNits };
        std::atomic<float> g_ConfiguredPeak{ HdrOutput::kAutoPeakNits };
        std::atomic<float> g_SdrGamma{ HdrOutput::kDefaultSdrGamma };
        std::atomic<bool> g_Shutdown{ false };
        // True only while HDR10 is live: lets the pipeline's per-frame call
        // return without taking the lock for everyone who has this off.
        std::atomic<bool> g_Hdr10Live{ false };

        // Runtime state. Present, Attach and Detach arrive on the render
        // thread from the flip-model hooks; SubmitScene arrives on the same
        // thread from the HDR pipeline. The lock is for the invariant, not for
        // contention. Nothing here calls back into either caller.
        std::mutex g_Mutex;
        struct Runtime
        {
            ComPtr<ID3D11Device> device;
            ComPtr<ID3D11VertexShader> vs;
            ComPtr<ID3D11PixelShader> psHighlightMap;
            ComPtr<ID3D11PixelShader> psPassthrough;
            ComPtr<ID3D11PixelShader> psHdr10;
            ComPtr<ID3D11SamplerState> linearClamp;
            ComPtr<ID3D11Buffer> constants;
            ComPtr<ID3D11RasterizerState> rasterizer;
            ComPtr<ID3D11DepthStencilState> depthOff;
            ComPtr<ID3D11BlendState> blendOpaque;
            bool ready = false;
            bool failed = false;

            // Single-sample copy of an MSAA (or non-sampleable) proxy.
            ComPtr<ID3D11Texture2D> sdrCopy;
            ComPtr<ID3D11ShaderResourceView> sdrCopySrv;
            UINT sdrCopyWidth = 0;
            UINT sdrCopyHeight = 0;
            DXGI_FORMAT sdrCopyFormat = DXGI_FORMAT_UNKNOWN;

            // Highlight map from the HDR pipeline.
            ComPtr<ID3D11Texture2D> map;
            ComPtr<ID3D11RenderTargetView> mapRtv;
            ComPtr<ID3D11ShaderResourceView> mapSrv;
            UINT mapWidth = 0;
            UINT mapHeight = 0;
            bool mapSubmitted = false;
            // Identity only, never dereferenced: the IUnknown of the texture
            // the pipeline tonemapped into when it submitted the map.
            const void* mapTarget = nullptr;

            // Display.
            bool attached = false;
            ComPtr<IDXGIFactory1> probeFactory;
            HMONITOR monitor = nullptr;
            bool displayHdr = false;
            float displayPeak = 0.0f;
            HdrOutput::Mode mode = HdrOutput::Mode::Passthrough;
            unsigned presentsSinceCheck = 0;

            unsigned long presentFailures = 0;

            void ReleaseSized()
            {
                sdrCopy.Reset();
                sdrCopySrv.Reset();
                sdrCopyWidth = sdrCopyHeight = 0;
                sdrCopyFormat = DXGI_FORMAT_UNKNOWN;
                map.Reset();
                mapRtv.Reset();
                mapSrv.Reset();
                mapWidth = mapHeight = 0;
                mapSubmitted = false;
                mapTarget = nullptr;
            }

            void ReleaseDisplay()
            {
                attached = false;
                probeFactory.Reset();
                monitor = nullptr;
                displayHdr = false;
                displayPeak = 0.0f;
                mode = HdrOutput::Mode::Passthrough;
                presentsSinceCheck = 0;
            }

            void ReleaseDevice()
            {
                ReleaseSized();
                ReleaseDisplay();
                vs.Reset();
                psHighlightMap.Reset();
                psPassthrough.Reset();
                psHdr10.Reset();
                linearClamp.Reset();
                constants.Reset();
                rasterizer.Reset();
                depthOff.Reset();
                blendOpaque.Reset();
                device.Reset();
                ready = false;
                failed = false;
            }
        };
        // Never destroyed. A static destructor would release a dozen D3D11
        // objects from DLL detach, after Ogre has torn its renderer down; the
        // other D3D modules here avoid exactly that. The objects go with the
        // process (or with ReleaseDevice when Ogre builds a new device).
        Runtime& g_Runtime = *new Runtime;

        float ReadIniFloat(const char* key, float (*parse)(const char*))
        {
            char text[32] = {};
            const std::string ini = DiagnosticSwitch::OpenShimIniPath();
            GetPrivateProfileStringA(kIniSection, key, "", text, static_cast<DWORD>(sizeof(text)), ini.c_str());
            return parse(text);
        }

        void ReadTunables()
        {
            g_PaperWhite.store(ReadIniFloat("HdrOutputPaperWhite", &HdrOutput::ParsePaperWhite),
                               std::memory_order_relaxed);
            g_ConfiguredPeak.store(ReadIniFloat("HdrOutputPeak", &HdrOutput::ParsePeak), std::memory_order_relaxed);
            g_SdrGamma.store(ReadIniFloat("HdrOutputSdrGamma", &HdrOutput::ParseSdrGamma),
                             std::memory_order_relaxed);
        }

        bool Compile(const char* entry, const char* target, ComPtr<ID3DBlob>& bytecode)
        {
            ComPtr<ID3DBlob> errors;
            const HRESULT hr = CompileHlslCached(
                HdrOutput::kShaderSource, std::strlen(HdrOutput::kShaderSource), "dx11_hdr_output", nullptr,
                entry, target, D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                bytecode.GetAddressOf(), errors.GetAddressOf());
            if (FAILED(hr) || !bytecode.Get())
            {
                const bool hasText = errors && errors->GetBufferPointer() && errors->GetBufferSize();
                LogShimA(LogLevel::Error, kComponent, "[HDR Output] %s compile failed hr=0x%08lX: %.*s", entry,
                         static_cast<unsigned long>(hr),
                         hasText ? static_cast<int>((std::min)(static_cast<SIZE_T>(2048), errors->GetBufferSize())) : 0,
                         hasText ? static_cast<const char*>(errors->GetBufferPointer()) : "");
                return false;
            }
            return true;
        }

        bool CreatePS(ID3D11Device* device, const char* entry, ComPtr<ID3D11PixelShader>& out)
        {
            ComPtr<ID3DBlob> blob;
            return Compile(entry, "ps_4_0", blob) &&
                   SUCCEEDED(device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr,
                                                       out.ReleaseAndGetAddressOf()));
        }

        bool BuildDeviceObjectsLocked(ID3D11Device* device)
        {
            bool ok = device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_10_0;
            if (ok)
            {
                ComPtr<ID3DBlob> blob;
                ok = Compile("VSMain", "vs_4_0", blob) &&
                     SUCCEEDED(device->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr,
                                                          g_Runtime.vs.ReleaseAndGetAddressOf()));
            }
            ok = ok && CreatePS(device, "PSHighlightMap", g_Runtime.psHighlightMap) &&
                 CreatePS(device, "PSPassthrough", g_Runtime.psPassthrough) &&
                 CreatePS(device, "PSHdr10", g_Runtime.psHdr10);
            if (ok)
            {
                D3D11_SAMPLER_DESC sam{};
                sam.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
                sam.AddressU = sam.AddressV = sam.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
                sam.MaxAnisotropy = 1;
                sam.ComparisonFunc = D3D11_COMPARISON_NEVER;
                sam.MaxLOD = D3D11_FLOAT32_MAX;
                ok = SUCCEEDED(device->CreateSamplerState(&sam, g_Runtime.linearClamp.ReleaseAndGetAddressOf()));
            }
            if (ok)
            {
                D3D11_BUFFER_DESC cb{};
                cb.ByteWidth = sizeof(Constants);
                cb.Usage = D3D11_USAGE_DEFAULT;
                cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
                ok = SUCCEEDED(device->CreateBuffer(&cb, nullptr, g_Runtime.constants.ReleaseAndGetAddressOf()));
            }
            if (ok)
            {
                D3D11_RASTERIZER_DESC rs{};
                rs.FillMode = D3D11_FILL_SOLID;
                rs.CullMode = D3D11_CULL_NONE;
                rs.DepthClipEnable = TRUE;
                ok = SUCCEEDED(device->CreateRasterizerState(&rs, g_Runtime.rasterizer.ReleaseAndGetAddressOf()));
            }
            if (ok)
            {
                D3D11_DEPTH_STENCIL_DESC ds{};
                ds.DepthEnable = FALSE;
                ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
                ds.DepthFunc = D3D11_COMPARISON_ALWAYS;
                ok = SUCCEEDED(device->CreateDepthStencilState(&ds, g_Runtime.depthOff.ReleaseAndGetAddressOf()));
            }
            if (ok)
            {
                D3D11_BLEND_DESC bd{};
                bd.RenderTarget[0].BlendEnable = FALSE;
                bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
                ok = SUCCEEDED(device->CreateBlendState(&bd, g_Runtime.blendOpaque.ReleaseAndGetAddressOf()));
            }
            return ok;
        }

        // Everything the two fullscreen draws change, saved and put back.
        // Ogre's D3D11 render system caches what it bound and skips calls it
        // believes redundant, so a pass that leaks state breaks later draws.
        struct StateGuard
        {
            explicit StateGuard(ID3D11DeviceContext* c) : ctx(c)
            {
                ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
                for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i)
                    if (rtvs[i])
                        rtvCount = i + 1;
                ctx->VSGetShader(&vs, vsInst, &vsInstCount);
                ctx->PSGetShader(&ps, psInst, &psInstCount);
                ctx->GSGetShader(&gs, gsInst, &gsInstCount);
                ctx->HSGetShader(&hs, hsInst, &hsInstCount);
                ctx->DSGetShader(&ds, dsInst, &dsInstCount);
                ctx->PSGetShaderResources(0, 2, psSrvs);
                ctx->PSGetSamplers(0, 1, &psSam);
                ctx->PSGetConstantBuffers(0, 1, &psCb);
                ctx->RSGetState(&rs);
                ctx->RSGetViewports(&numVps, vps);
                ctx->OMGetDepthStencilState(&dss, &stencilRef);
                ctx->OMGetBlendState(&bs, blendFactor, &sampleMask);
                ctx->IAGetInputLayout(&il);
                ctx->IAGetPrimitiveTopology(&topo);
            }
            ~StateGuard()
            {
                // The pass's inputs come off before the old targets go back:
                // one of them is the texture Ogre renders into.
                ID3D11ShaderResourceView* nullSrvs[2] = {};
                ctx->PSSetShaderResources(0, 2, nullSrvs);
                ctx->OMSetRenderTargets(rtvCount, rtvCount > 0 ? rtvs : nullptr, dsv);
                ctx->VSSetShader(vs, vsInst, vsInstCount);
                ctx->PSSetShader(ps, psInst, psInstCount);
                ctx->GSSetShader(gs, gsInst, gsInstCount);
                ctx->HSSetShader(hs, hsInst, hsInstCount);
                ctx->DSSetShader(ds, dsInst, dsInstCount);
                ctx->PSSetShaderResources(0, 2, psSrvs);
                ctx->PSSetSamplers(0, 1, &psSam);
                ctx->PSSetConstantBuffers(0, 1, &psCb);
                ctx->RSSetState(rs);
                ctx->RSSetViewports(numVps, vps);
                ctx->OMSetDepthStencilState(dss, stencilRef);
                ctx->OMSetBlendState(bs, blendFactor, sampleMask);
                ctx->IASetInputLayout(il);
                ctx->IASetPrimitiveTopology(topo);
                for (auto* view : rtvs) if (view) view->Release();
                if (dsv) dsv->Release();
                if (vs) vs->Release();
                if (ps) ps->Release();
                if (gs) gs->Release();
                if (hs) hs->Release();
                if (ds) ds->Release();
                for (auto* view : psSrvs) if (view) view->Release();
                if (psSam) psSam->Release();
                if (psCb) psCb->Release();
                if (rs) rs->Release();
                if (dss) dss->Release();
                if (bs) bs->Release();
                if (il) il->Release();
                for (UINT i = 0; i < vsInstCount; ++i) if (vsInst[i]) vsInst[i]->Release();
                for (UINT i = 0; i < psInstCount; ++i) if (psInst[i]) psInst[i]->Release();
                for (UINT i = 0; i < gsInstCount; ++i) if (gsInst[i]) gsInst[i]->Release();
                for (UINT i = 0; i < hsInstCount; ++i) if (hsInst[i]) hsInst[i]->Release();
                for (UINT i = 0; i < dsInstCount; ++i) if (dsInst[i]) dsInst[i]->Release();
            }
            StateGuard(const StateGuard&) = delete;
            StateGuard& operator=(const StateGuard&) = delete;

            ID3D11DeviceContext* ctx;
            ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
            ID3D11DepthStencilView* dsv = nullptr;
            UINT rtvCount = 0;
            ID3D11VertexShader* vs = nullptr;
            ID3D11PixelShader* ps = nullptr;
            ID3D11GeometryShader* gs = nullptr;
            ID3D11HullShader* hs = nullptr;
            ID3D11DomainShader* ds = nullptr;
            ID3D11ClassInstance* vsInst[D3D11_SHADER_MAX_INTERFACES] = {};
            ID3D11ClassInstance* psInst[D3D11_SHADER_MAX_INTERFACES] = {};
            ID3D11ClassInstance* gsInst[D3D11_SHADER_MAX_INTERFACES] = {};
            ID3D11ClassInstance* hsInst[D3D11_SHADER_MAX_INTERFACES] = {};
            ID3D11ClassInstance* dsInst[D3D11_SHADER_MAX_INTERFACES] = {};
            UINT vsInstCount = D3D11_SHADER_MAX_INTERFACES;
            UINT psInstCount = D3D11_SHADER_MAX_INTERFACES;
            UINT gsInstCount = D3D11_SHADER_MAX_INTERFACES;
            UINT hsInstCount = D3D11_SHADER_MAX_INTERFACES;
            UINT dsInstCount = D3D11_SHADER_MAX_INTERFACES;
            ID3D11ShaderResourceView* psSrvs[2] = {};
            ID3D11SamplerState* psSam = nullptr;
            ID3D11Buffer* psCb = nullptr;
            ID3D11RasterizerState* rs = nullptr;
            D3D11_VIEWPORT vps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
            UINT numVps = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
            ID3D11DepthStencilState* dss = nullptr;
            UINT stencilRef = 0;
            ID3D11BlendState* bs = nullptr;
            FLOAT blendFactor[4] = {};
            UINT sampleMask = 0xFFFFFFFFu;
            ID3D11InputLayout* il = nullptr;
            D3D11_PRIMITIVE_TOPOLOGY topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
        };

        // One opaque fullscreen triangle into `target`. Call inside a
        // StateGuard scope.
        void DrawFullscreenLocked(ID3D11DeviceContext* ctx, ID3D11PixelShader* ps, ID3D11RenderTargetView* target,
                                  UINT width, UINT height, ID3D11ShaderResourceView* srv0,
                                  ID3D11ShaderResourceView* srv1, const Constants& constants)
        {
            // Inputs off first, then the target: binding a texture as a render
            // target while it is still a shader input makes D3D drop the input.
            ID3D11ShaderResourceView* nullSrvs[2] = {};
            ctx->PSSetShaderResources(0, 2, nullSrvs);
            ctx->OMSetRenderTargets(1, &target, nullptr);

            const D3D11_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f };
            ctx->RSSetViewports(1, &vp);
            ctx->RSSetState(g_Runtime.rasterizer.Get());
            ctx->OMSetDepthStencilState(g_Runtime.depthOff.Get(), 0);
            const FLOAT blendFactor[4] = { 0, 0, 0, 0 };
            ctx->OMSetBlendState(g_Runtime.blendOpaque.Get(), blendFactor, 0xFFFFFFFFu);
            ctx->UpdateSubresource(g_Runtime.constants.Get(), 0, nullptr, &constants, 0, 0);

            ID3D11Buffer* cb = g_Runtime.constants.Get();
            ID3D11SamplerState* sam = g_Runtime.linearClamp.Get();
            ID3D11ShaderResourceView* srvs[2] = { srv0, srv1 };
            ctx->IASetInputLayout(nullptr);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(g_Runtime.vs.Get(), nullptr, 0);
            ctx->PSSetShader(ps, nullptr, 0);
            // A tessellated terrain draw can leave HS/DS/GS bound; a plain
            // triangle draw with them live is invalid (#1435).
            ctx->GSSetShader(nullptr, nullptr, 0);
            ctx->HSSetShader(nullptr, nullptr, 0);
            ctx->DSSetShader(nullptr, nullptr, 0);
            ctx->PSSetConstantBuffers(0, 1, &cb);
            ctx->PSSetSamplers(0, 1, &sam);
            ctx->PSSetShaderResources(0, 2, srvs);
            ctx->Draw(3, 0);
        }

        // Asks DXGI which output the window is on and whether it is in HDR.
        // A fresh factory each time: an existing one keeps its first picture
        // of the desktop, which is exactly what went stale.
        void ProbeDisplayLocked(HWND window)
        {
            g_Runtime.probeFactory.Reset();
            g_Runtime.displayHdr = false;
            g_Runtime.displayPeak = 0.0f;
            g_Runtime.monitor = window ? MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST) : nullptr;
            g_Runtime.presentsSinceCheck = 0;

            HMODULE dxgi = GetModuleHandleW(L"dxgi.dll");
            const auto createFactory = dxgi
                ? reinterpret_cast<FnCreateDXGIFactory1>(GetProcAddress(dxgi, "CreateDXGIFactory1"))
                : nullptr;
            ComPtr<IDXGIFactory1> factory;
            if (!createFactory ||
                FAILED(createFactory(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(factory.GetAddressOf()))) ||
                !factory.Get())
                return;
            g_Runtime.probeFactory = factory;
            if (!g_Runtime.monitor)
                return;

            ComPtr<IDXGIAdapter1> adapter;
            for (UINT a = 0; factory->EnumAdapters1(a, adapter.ReleaseAndGetAddressOf()) == S_OK; ++a)
            {
                ComPtr<IDXGIOutput> output;
                for (UINT o = 0; adapter->EnumOutputs(o, output.ReleaseAndGetAddressOf()) == S_OK; ++o)
                {
                    ComPtr<IDXGIOutput6> output6;
                    DXGI_OUTPUT_DESC1 desc{};
                    if (FAILED(output.As(&output6)) || !output6.Get() || FAILED(output6->GetDesc1(&desc)))
                        continue;
                    if (desc.Monitor != g_Runtime.monitor)
                        continue;
                    g_Runtime.displayHdr = desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
                    g_Runtime.displayPeak = desc.MaxLuminance;
                    return;
                }
            }
        }

        // Sets the swap chain's color space from the last probe and records
        // the mode the present pass must use to match it.
        // `why` null = say nothing (a resize that changed nothing).
        void ApplyColorSpaceLocked(IDXGISwapChain* chain, const char* why)
        {
            bool accepted = false;
            ComPtr<IDXGISwapChain3> chain3;
            if (chain && SUCCEEDED(chain->QueryInterface(__uuidof(IDXGISwapChain3),
                                                         reinterpret_cast<void**>(chain3.GetAddressOf()))) &&
                chain3.Get())
            {
                if (g_Runtime.displayHdr)
                {
                    UINT support = 0;
                    accepted =
                        SUCCEEDED(chain3->CheckColorSpaceSupport(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, &support)) &&
                        (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) != 0 &&
                        SUCCEEDED(chain3->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020));
                }
                if (!accepted)
                    chain3->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
            }
            g_Runtime.mode = HdrOutput::ChooseMode(g_Runtime.displayHdr, accepted);
            const bool hdr10 = g_Runtime.mode == HdrOutput::Mode::Hdr10;
            g_Hdr10Live.store(hdr10 && g_Runtime.ready && !g_Shutdown.load(std::memory_order_acquire),
                              std::memory_order_release);
            if (!hdr10)
                g_Runtime.mapSubmitted = false;

            if (!why)
                return;
            const float paperWhite = g_PaperWhite.load(std::memory_order_relaxed);
            const float peak = HdrOutput::ResolvePeakNits(
                g_ConfiguredPeak.load(std::memory_order_relaxed), g_Runtime.displayPeak, paperWhite);
            LogShimA(LogLevel::Info, kComponent,
                     "[HDR Output] %s: display HDR=%s (reports peak %.0f nits) -> %s%s; paper white %.0f nits, "
                     "highlight peak %.0f nits",
                     why, g_Runtime.displayHdr ? "on" : "off", g_Runtime.displayPeak,
                     hdr10 ? "HDR10 (PQ, Rec.2020)" : "SDR passthrough",
                     g_Runtime.displayHdr && !accepted ? " (swap chain refused the HDR10 color space)" : "",
                     paperWhite, peak);
        }

        bool EnsureSdrCopyLocked(UINT width, UINT height, DXGI_FORMAT format)
        {
            if (g_Runtime.sdrCopy.Get() && g_Runtime.sdrCopyWidth == width && g_Runtime.sdrCopyHeight == height &&
                g_Runtime.sdrCopyFormat == format)
                return true;
            g_Runtime.sdrCopy.Reset();
            g_Runtime.sdrCopySrv.Reset();
            g_Runtime.sdrCopyWidth = g_Runtime.sdrCopyHeight = 0;
            g_Runtime.sdrCopyFormat = DXGI_FORMAT_UNKNOWN;

            D3D11_TEXTURE2D_DESC td{};
            td.Width = width;
            td.Height = height;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = format;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            if (FAILED(g_Runtime.device->CreateTexture2D(&td, nullptr, g_Runtime.sdrCopy.ReleaseAndGetAddressOf())) ||
                FAILED(g_Runtime.device->CreateShaderResourceView(g_Runtime.sdrCopy.Get(), nullptr,
                                                                  g_Runtime.sdrCopySrv.ReleaseAndGetAddressOf())))
            {
                g_Runtime.sdrCopy.Reset();
                g_Runtime.sdrCopySrv.Reset();
                return false;
            }
            g_Runtime.sdrCopyWidth = width;
            g_Runtime.sdrCopyHeight = height;
            g_Runtime.sdrCopyFormat = format;
            return true;
        }

        bool EnsureMapLocked(UINT width, UINT height)
        {
            if (g_Runtime.map && g_Runtime.mapWidth == width && g_Runtime.mapHeight == height)
                return true;
            g_Runtime.map.Reset();
            g_Runtime.mapRtv.Reset();
            g_Runtime.mapSrv.Reset();
            g_Runtime.mapWidth = g_Runtime.mapHeight = 0;
            g_Runtime.mapSubmitted = false;

            D3D11_TEXTURE2D_DESC td{};
            td.Width = width;
            td.Height = height;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R16G16_FLOAT;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            if (FAILED(g_Runtime.device->CreateTexture2D(&td, nullptr, g_Runtime.map.ReleaseAndGetAddressOf())) ||
                FAILED(g_Runtime.device->CreateRenderTargetView(g_Runtime.map.Get(), nullptr,
                                                                g_Runtime.mapRtv.ReleaseAndGetAddressOf())) ||
                FAILED(g_Runtime.device->CreateShaderResourceView(g_Runtime.map.Get(), nullptr,
                                                                  g_Runtime.mapSrv.ReleaseAndGetAddressOf())))
            {
                g_Runtime.map.Reset();
                g_Runtime.mapRtv.Reset();
                g_Runtime.mapSrv.Reset();
                return false;
            }
            g_Runtime.mapWidth = width;
            g_Runtime.mapHeight = height;
            return true;
        }

        // COM identity: the object's IUnknown pointer, as a bare address.
        const void* Identity(IUnknown* object)
        {
            ComPtr<IUnknown> unknown;
            if (!object || FAILED(object->QueryInterface(__uuidof(IUnknown),
                                                         reinterpret_cast<void**>(unknown.GetAddressOf()))))
                return nullptr;
            return unknown.Get();
        }

        bool SameDevice(ID3D11DeviceContext* context)
        {
            ComPtr<ID3D11Device> device;
            context->GetDevice(device.GetAddressOf());
            return device.Get() && device.Get() == g_Runtime.device.Get();
        }
    }

    bool Dx11HdrOutputRequested()
    {
        std::call_once(g_RequestedOnce, []
        {
            g_Requested = DiagnosticSwitch::Requested("OPENSHIM_HDR_OUTPUT", kIniSection, "HdrOutput");
            if (g_Requested)
                ReadTunables();
        });
        return g_Requested;
    }

    void ReloadDx11HdrOutputConfig()
    {
        if (!Dx11HdrOutputRequested())
            return;
        const float paperWhiteBefore = g_PaperWhite.load(std::memory_order_relaxed);
        const float peakBefore = g_ConfiguredPeak.load(std::memory_order_relaxed);
        const float gammaBefore = g_SdrGamma.load(std::memory_order_relaxed);
        ReadTunables();
        const float paperWhite = g_PaperWhite.load(std::memory_order_relaxed);
        const float peak = g_ConfiguredPeak.load(std::memory_order_relaxed);
        const float gamma = g_SdrGamma.load(std::memory_order_relaxed);
        if (paperWhite != paperWhiteBefore || peak != peakBefore || gamma != gammaBefore)
            LogShimA(LogLevel::Info, kComponent,
                     "[HDR Output] settings re-read: paper white %.0f nits, peak %.0f nits (0 = display), SDR gamma %.2f "
                     "(0 = sRGB curve)",
                     paperWhite, peak, gamma);
    }

    bool Dx11HdrOutputPrepare(ID3D11Device* device)
    {
        if (!device || !Dx11HdrOutputRequested())
            return false;
        std::lock_guard<std::mutex> lock(g_Mutex);
        if (g_Runtime.device.Get() == device)
            return g_Runtime.ready && !g_Runtime.failed;

        g_Hdr10Live.store(false, std::memory_order_release);
        g_Runtime.ReleaseDevice();
        g_Runtime.device = device;
        g_Runtime.ready = BuildDeviceObjectsLocked(device);
        g_Runtime.failed = !g_Runtime.ready;
        if (g_Runtime.failed)
            LogShimA(LogLevel::Warn, kComponent,
                     "[HDR Output] could not build the conversion pass on this device; HDR output stays off");
        return g_Runtime.ready;
    }

    void Dx11HdrOutputAttach(IDXGISwapChain* chain, HWND__* window)
    {
        std::lock_guard<std::mutex> lock(g_Mutex);
        if (!g_Runtime.ready || !chain)
            return;
        if (!g_Runtime.attached)
        {
            g_Runtime.attached = true;
            ProbeDisplayLocked(window);
            ApplyColorSpaceLocked(chain, "10-bit flip swap chain created");
            return;
        }
        // A resize (dragging a window edge makes one per step): put the color
        // space back on the new buffers from what is already known, quietly,
        // and let the next present do the cheap "did the display change"
        // check. A resize often follows a move to another monitor.
        g_Runtime.ReleaseSized();
        ApplyColorSpaceLocked(chain, nullptr);
        g_Runtime.presentsSinceCheck = HdrOutput::kProbeIntervalPresents;
    }

    bool Dx11HdrOutputPresent(ID3D11DeviceContext* context, IDXGISwapChain* chain,
                              ID3D11Texture2D* backBuffer, ID3D11Texture2D* proxy, HWND__* window)
    {
        if (!context || !backBuffer || !proxy)
            return false;
        std::lock_guard<std::mutex> lock(g_Mutex);
        // One map per frame, whatever happens below: a frame the pipeline did
        // not draw (menus, the shell, HDR & Bloom switched off) gets no boost
        // from a stale one.
        const bool mapSubmitted = g_Runtime.mapSubmitted;
        g_Runtime.mapSubmitted = false;
        if (!g_Runtime.ready || !g_Runtime.attached || !SameDevice(context))
            return false;

        if (HdrOutput::ShouldCheckDisplay(++g_Runtime.presentsSinceCheck))
        {
            g_Runtime.presentsSinceCheck = 0;
            const bool current = g_Runtime.probeFactory.Get() && g_Runtime.probeFactory->IsCurrent() != FALSE;
            const HMONITOR monitor = window ? MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST) : nullptr;
            if (HdrOutput::ShouldReprobe(current, monitor != g_Runtime.monitor))
            {
                // Only a real change touches the swap chain or the log: a
                // machine where the probe keeps failing must not do either
                // every half second.
                const bool hdrBefore = g_Runtime.displayHdr;
                const float peakBefore = g_Runtime.displayPeak;
                const HMONITOR monitorBefore = g_Runtime.monitor;
                ProbeDisplayLocked(window);
                if (g_Runtime.displayHdr != hdrBefore || g_Runtime.displayPeak != peakBefore ||
                    g_Runtime.monitor != monitorBefore)
                    ApplyColorSpaceLocked(chain, "display changed");
            }
        }

        D3D11_TEXTURE2D_DESC proxyDesc{};
        proxy->GetDesc(&proxyDesc);
        D3D11_TEXTURE2D_DESC backDesc{};
        backBuffer->GetDesc(&backDesc);
        if (proxyDesc.Width != backDesc.Width || proxyDesc.Height != backDesc.Height ||
            !HdrOutput::IsConvertibleSdrFormat(static_cast<unsigned>(proxyDesc.Format)))
            return false;

        // The frame as a single-sample shader input.
        ComPtr<ID3D11ShaderResourceView> frameSrv;
        const bool sampleable =
            proxyDesc.SampleDesc.Count == 1 && (proxyDesc.BindFlags & D3D11_BIND_SHADER_RESOURCE) != 0;
        if (sampleable)
        {
            if (FAILED(g_Runtime.device->CreateShaderResourceView(proxy, nullptr, frameSrv.GetAddressOf())))
                return false;
        }
        else
        {
            if (!EnsureSdrCopyLocked(proxyDesc.Width, proxyDesc.Height, proxyDesc.Format))
                return false;
            if (proxyDesc.SampleDesc.Count > 1)
                context->ResolveSubresource(g_Runtime.sdrCopy.Get(), 0, proxy, 0, proxyDesc.Format);
            else
                context->CopyResource(g_Runtime.sdrCopy.Get(), proxy);
            frameSrv = g_Runtime.sdrCopySrv;
        }

        // Made and dropped inside this call: a view kept on a swap-chain
        // buffer makes the next ResizeBuffers fail.
        ComPtr<ID3D11RenderTargetView> backRtv;
        if (FAILED(g_Runtime.device->CreateRenderTargetView(backBuffer, nullptr, backRtv.GetAddressOf())))
            return false;

        const bool hdr10 = g_Runtime.mode == HdrOutput::Mode::Hdr10;
        const float paperWhite = g_PaperWhite.load(std::memory_order_relaxed);
        const float peak = HdrOutput::ResolvePeakNits(
            g_ConfiguredPeak.load(std::memory_order_relaxed), g_Runtime.displayPeak, paperWhite);
        const bool mapUsable = hdr10 && HdrOutput::HighlightMapUsable(
            mapSubmitted && g_Runtime.mapSrv.Get(),
            g_Runtime.mapTarget != nullptr && g_Runtime.mapTarget == Identity(proxy),
            g_Runtime.mapWidth, g_Runtime.mapHeight, proxyDesc.Width, proxyDesc.Height);

        Constants constants{};
        constants.p0[0] = paperWhite;
        constants.p0[1] = HdrOutput::Headroom(paperWhite, peak);
        constants.p0[2] = g_SdrGamma.load(std::memory_order_relaxed);
        constants.p0[3] = mapUsable ? 1.0f : 0.0f;
        {
            StateGuard guard(context);
            DrawFullscreenLocked(context, hdr10 ? g_Runtime.psHdr10.Get() : g_Runtime.psPassthrough.Get(),
                                 backRtv.Get(), backDesc.Width, backDesc.Height, frameSrv.Get(),
                                 mapUsable ? g_Runtime.mapSrv.Get() : nullptr, constants);
        }
        return true;
    }

    void Dx11HdrOutputFallBackToSdr(IDXGISwapChain* chain)
    {
        std::lock_guard<std::mutex> lock(g_Mutex);
        g_Hdr10Live.store(false, std::memory_order_release);
        ComPtr<IDXGISwapChain3> chain3;
        if (chain && SUCCEEDED(chain->QueryInterface(__uuidof(IDXGISwapChain3),
                                                     reinterpret_cast<void**>(chain3.GetAddressOf()))) &&
            chain3.Get())
            chain3->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        g_Runtime.ReleaseSized();
        g_Runtime.ReleaseDisplay();
        LogShimA(LogLevel::Warn, kComponent,
                 "[HDR Output] off until the next swap chain; this one's color space is set back to sRGB");
    }

    void Dx11HdrOutputDetach()
    {
        std::lock_guard<std::mutex> lock(g_Mutex);
        g_Hdr10Live.store(false, std::memory_order_release);
        g_Runtime.ReleaseSized();
        g_Runtime.ReleaseDisplay();
    }

    void Dx11HdrOutputSubmitScene(ID3D11DeviceContext* context, ID3D11RenderTargetView* tonemapTarget,
                                  ID3D11ShaderResourceView* sceneHdr, ID3D11ShaderResourceView* bloom,
                                  unsigned width, unsigned height, float bloomStrength, float exposure)
    {
        if (!g_Hdr10Live.load(std::memory_order_acquire))
            return;
        if (!context || !tonemapTarget || !sceneHdr || !bloom || width == 0 || height == 0)
            return;
        std::lock_guard<std::mutex> lock(g_Mutex);
        if (!g_Runtime.ready || !g_Runtime.attached || g_Runtime.mode != HdrOutput::Mode::Hdr10 ||
            g_Shutdown.load(std::memory_order_acquire) || !SameDevice(context))
            return;
        if (!EnsureMapLocked(width, height))
            return;

        ComPtr<ID3D11Resource> target;
        tonemapTarget->GetResource(target.GetAddressOf());

        Constants constants{};
        constants.p1[0] = bloomStrength;
        constants.p1[1] = exposure;
        {
            StateGuard guard(context);
            DrawFullscreenLocked(context, g_Runtime.psHighlightMap.Get(), g_Runtime.mapRtv.Get(), width, height,
                                 sceneHdr, bloom, constants);
        }
        g_Runtime.mapSubmitted = true;
        g_Runtime.mapTarget = Identity(target.Get());
    }

    ID3D11RenderTargetView* Dx11HdrOutputAcquireMapTarget(ID3D11DeviceContext* context,
                                                          ID3D11RenderTargetView* tonemapTarget,
                                                          unsigned width, unsigned height)
    {
        if (!g_Hdr10Live.load(std::memory_order_acquire))
            return nullptr;
        if (!context || !tonemapTarget || width == 0 || height == 0)
            return nullptr;
        std::lock_guard<std::mutex> lock(g_Mutex);
        if (!g_Runtime.ready || !g_Runtime.attached || g_Runtime.mode != HdrOutput::Mode::Hdr10 ||
            g_Shutdown.load(std::memory_order_acquire) || !SameDevice(context))
            return nullptr;
        if (!EnsureMapLocked(width, height) || !g_Runtime.mapRtv)
            return nullptr;
        // A second render target must match the first: same size, one sample.
        ComPtr<ID3D11Resource> resource;
        tonemapTarget->GetResource(resource.GetAddressOf());
        ComPtr<ID3D11Texture2D> texture;
        if (!resource || FAILED(resource.As(&texture)))
            return nullptr;
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        if (desc.Width != width || desc.Height != height || desc.SampleDesc.Count != 1)
            return nullptr;
        ID3D11RenderTargetView* rtv = g_Runtime.mapRtv.Get();
        rtv->AddRef();
        return rtv;
    }

    void Dx11HdrOutputCommitMap(ID3D11RenderTargetView* tonemapTarget, ID3D11RenderTargetView* mapTarget)
    {
        if (!tonemapTarget || !mapTarget)
            return;
        std::lock_guard<std::mutex> lock(g_Mutex);
        if (g_Runtime.mapRtv.Get() != mapTarget)
            return;
        ComPtr<ID3D11Resource> target;
        tonemapTarget->GetResource(target.GetAddressOf());
        g_Runtime.mapSubmitted = true;
        g_Runtime.mapTarget = Identity(target.Get());
    }

    void ShutdownDx11HdrOutput()
    {
        g_Shutdown.store(true, std::memory_order_release);
        g_Hdr10Live.store(false, std::memory_order_release);
    }
}
