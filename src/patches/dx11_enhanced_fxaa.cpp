#include "dx11_enhanced_fxaa.h"
#include "dx11_enhanced_refraction.h"
#include "dx11_cinematic_look.h"
#include "dx11_brightness.h"
#include "dx11_hdr_pipeline.h"
#include "iat_patch.h"
#include "com_vtable_patch.h"
#include "diagnostic_switch.h"
#include "anti_aliasing_policy.h"
#include "bzr_options_ui.h"
#include "dx11_enhanced_fxaa_resources.h"
#include "engine_globals.h"
#include "shim_log.h"
#include "frame_bridge_producer.h"
#include "frame_bridge_camera_observer.h"
#include "frame_bridge_layer_policy.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <process.h>

#include <array>
#include <atomic>
#include <cctype>
#include <cfloat>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <stdexcept>

namespace BZROpenShim
{
    namespace
    {
        constexpr char kComponent[] = "dx11-enhanced-fxaa";
        constexpr char kEnvironmentSwitch[] = "OPENSHIM_DX11_ENHANCED_FXAA";
        constexpr char kIniSection[] = "DX11Enhanced";
        constexpr char kIniKey[] = "FXAA";
        constexpr unsigned kDiscoveryAttempts = 1200; // 30 seconds at 25 ms.
        constexpr DWORD kDiscoverySleepMs = 25;
        constexpr UINT kMaxShaderClassInstances = 256;

        std::atomic<bool> g_ShutdownRequested{ false };
        std::atomic<bool> g_FxaaEnabled{ false };
        std::atomic<bool> g_FrameBridgeEnabled{ false };
        std::atomic<bool> g_FrameBridgeDepthEnabled{ false };
        std::atomic<bool> g_FrameBridgeSceneColorEnabled{ false };
        std::atomic<bool> g_WorldEffectsReferenceEnabled{ false },g_ReferenceObserverReady{ false };
        std::atomic<unsigned> g_WorldEffectsReferenceSkipped{ 0 };
        Microsoft::WRL::ComPtr<IDXGISwapChain> g_FrameBridgeSceneSwapChain;
        thread_local bool g_BridgeIdentityOverlayParameters = false;
        using FnBridgeDrawIndexed = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, INT);
        FnBridgeDrawIndexed g_RealBridgeDrawIndexed = nullptr;
        std::atomic<bool> g_PermanentFault{ false };
        std::atomic<bool> g_UnsupportedFormatLogged{ false };
        uintptr_t g_DiscoveryThread = 0;
        int g_ModuleAnchor = 0;

        std::mutex g_HookMutex;
        std::mutex g_RuntimeMutex;
        std::mutex g_FrameBridgeMutex;
        FrameBridge::Producer g_FrameBridge;
        IDXGISwapChain* g_FrameBridgeOwner = nullptr; // identity only; scene probe owns a separate chain reference, never a buffer

        using FnD3D11CreateDevice = HRESULT(WINAPI*)(
            IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT,
            const D3D_FEATURE_LEVEL*, UINT, UINT,
            ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);

        using FnD3D11CreateDeviceAndSwapChain = HRESULT(WINAPI*)(
            IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT,
            const D3D_FEATURE_LEVEL*, UINT, UINT,
            const DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**,
            ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);

        using FnFactoryCreateSwapChain = HRESULT(STDMETHODCALLTYPE*)(
            IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);

        using FnSwapChainPresent = HRESULT(STDMETHODCALLTYPE*)(
            IDXGISwapChain*, UINT, UINT);
        using FnClearDepth = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11DepthStencilView*, UINT, FLOAT, UINT8);
        FnClearDepth g_RealBridgeClearDepth = nullptr;
        std::atomic<unsigned> g_BridgeClearCalls{ 0 };

        using FnD3DCompile = HRESULT(WINAPI*)(
            LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*,
            LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);

        FnD3D11CreateDevice g_RealD3D11CreateDevice = nullptr;
        FnD3D11CreateDeviceAndSwapChain g_RealD3D11CreateDeviceAndSwapChain = nullptr;
        FnFactoryCreateSwapChain g_RealFactoryCreateSwapChain = nullptr;
        FnSwapChainPresent g_RealPresent = nullptr;

        HMODULE g_D3DCompilerModule = nullptr;
        FnD3DCompile g_D3DCompile = nullptr;

        template <typename T>
        void SafeRelease(T*& object)
        {
            if (object)
            {
                object->Release();
                object = nullptr;
            }
        }

        bool FxaaRequested()
        {
            // [Graphics] AntiAliasing, when set, decides FXAA; Auto keeps the key.
            std::string aaMode;
            const BZROpenShim::AntiAliasing::Mode aa =
                BZROpenShim::TryGetUserConfigString("Graphics", "AntiAliasing", aaMode)
                    ? BZROpenShim::AntiAliasing::ParseMode(aaMode) : BZROpenShim::AntiAliasing::Mode::Auto;
            return BZROpenShim::AntiAliasing::FxaaEnabled(aa,
                BZROpenShim::DiagnosticSwitch::Requested(kEnvironmentSwitch, kIniSection, kIniKey));
        }

        HMODULE GetThisModule()
        {
            HMODULE module = nullptr;
            if (!GetModuleHandleExA(
                    GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    reinterpret_cast<LPCSTR>(&g_ModuleAnchor),
                    &module))
            {
                return nullptr;
            }
            return module;
        }

        bool LoadEmbeddedResource(int resourceId, const void*& data, UINT& size)
        {
            data = nullptr;
            size = 0;

            HMODULE module = GetThisModule();
            if (!module)
                return false;

            HRSRC resource = FindResourceA(
                module,
                MAKEINTRESOURCEA(resourceId),
                RT_RCDATA);
            if (!resource)
                return false;

            HGLOBAL loaded = LoadResource(module, resource);
            if (!loaded)
                return false;

            const DWORD resourceSize = SizeofResource(module, resource);
            const void* resourceData = LockResource(loaded);
            if (!resourceData || resourceSize == 0)
                return false;

            data = resourceData;
            size = resourceSize;
            return true;
        }

        const char* DxgiFormatName(DXGI_FORMAT format)
        {
            switch (format)
            {
            case DXGI_FORMAT_R8G8B8A8_UNORM: return "DXGI_FORMAT_R8G8B8A8_UNORM";
            case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return "DXGI_FORMAT_R8G8B8A8_UNORM_SRGB";
            case DXGI_FORMAT_B8G8R8A8_UNORM: return "DXGI_FORMAT_B8G8R8A8_UNORM";
            case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return "DXGI_FORMAT_B8G8R8A8_UNORM_SRGB";
            case DXGI_FORMAT_B8G8R8X8_UNORM: return "DXGI_FORMAT_B8G8R8X8_UNORM";
            case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: return "DXGI_FORMAT_B8G8R8X8_UNORM_SRGB";
            case DXGI_FORMAT_R10G10B10A2_UNORM: return "DXGI_FORMAT_R10G10B10A2_UNORM";
            case DXGI_FORMAT_R16G16B16A16_FLOAT: return "DXGI_FORMAT_R16G16B16A16_FLOAT";
            default: return "DXGI_FORMAT_OTHER";
            }
        }

        bool IsSupportedEncodedLdrFormat(DXGI_FORMAT format)
        {
            // FXAA_GREEN_AS_LUMA requires encoded/non-linear RGB. Sampling an
            // _SRGB SRV would decode into linear light, which NVIDIA explicitly
            // warns against for this algorithm. Keep this first experiment to
            // the ordinary 8-bit UNORM presentation formats used by the beta's
            // PF_A8R8G8B8 compositor target. HDR/float/10-bit/typeless paths
            // fail closed rather than guessing their transfer function.
            return format == DXGI_FORMAT_R8G8B8A8_UNORM ||
                   format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                   format == DXGI_FORMAT_B8G8R8X8_UNORM;
        }

        template <typename T>
        bool PatchComVtableEntry(void* object, size_t index, T hook, T& original, const char* label)
        {
            // Preserve the first predecessor and overwrite whatever wraps the
            // entry now, so this instrument stays attached alongside the other
            // D3D observers regardless of which reached the vtable first.
            std::lock_guard<std::mutex> lock(g_HookMutex);
            const ComVtablePatch::Result result = ComVtablePatch::PatchEntry(
                object, index, hook, original, ComVtablePatch::OnForeignWrapper::Overwrite);
            if (result == ComVtablePatch::Result::NotWritable)
            {
                LogShimA(LogLevel::Warn, kComponent,
                    "[DX11 Enhanced FXAA] failed to make %s vtable entry writable (err=%lu)",
                    label, GetLastError());
            }
            return ComVtablePatch::Succeeded(result);
        }

        IatPatch::Result PatchIatFunction(
            HMODULE module,
            const char* importedDll,
            const char* functionName,
            void* replacement,
            void** original)
        {
            if (!original)
                return IatPatch::Result::Faulted;
            return IatPatch::PatchImport(module, importedDll, functionName, replacement, original);
        }

        class EmbeddedFxaaInclude final : public ID3DInclude
        {
        public:
            EmbeddedFxaaInclude()
            {
                LoadEmbeddedResource(
                    IDR_NVIDIA_FXAA3_11_HEADER,
                    m_HeaderData,
                    m_HeaderSize);
            }

            HRESULT STDMETHODCALLTYPE Open(
                D3D_INCLUDE_TYPE,
                LPCSTR fileName,
                LPCVOID,
                LPCVOID* data,
                UINT* bytes) override
            {
                if (!fileName || !data || !bytes || !m_HeaderData || m_HeaderSize == 0)
                    return E_FAIL;

                const char* baseName = std::strrchr(fileName, '\\');
                baseName = baseName ? baseName + 1 : fileName;
                const char* slash = std::strrchr(baseName, '/');
                baseName = slash ? slash + 1 : baseName;

                if (_stricmp(baseName, "Fxaa3_11.h") != 0)
                    return E_FAIL;

                *data = m_HeaderData;
                *bytes = m_HeaderSize;
                return S_OK;
            }

            HRESULT STDMETHODCALLTYPE Close(LPCVOID) override
            {
                // RCDATA remains valid for the lifetime of the loaded module.
                return S_OK;
            }

        private:
            const void* m_HeaderData = nullptr;
            UINT m_HeaderSize = 0;
        };

        bool LoadD3DCompiler()
        {
            if (g_D3DCompile)
                return true;

            constexpr const wchar_t* kCompilerCandidates[] = {
                L"d3dcompiler_47.dll",
                L"d3dcompiler_46.dll",
                L"d3dcompiler_43.dll",
            };

            for (const wchar_t* candidate : kCompilerCandidates)
            {
                HMODULE module = LoadLibraryW(candidate);
                if (!module)
                    continue;

                auto compile = reinterpret_cast<FnD3DCompile>(
                    GetProcAddress(module, "D3DCompile"));
                if (compile)
                {
                    g_D3DCompilerModule = module;
                    g_D3DCompile = compile;
                    LogShimA(
                        LogLevel::Info,
                        kComponent,
                        "[DX11 Enhanced FXAA] runtime shader compiler loaded");
                    return true;
                }

                FreeLibrary(module);
            }

            LogShimA(
                LogLevel::Error,
                kComponent,
                "[DX11 Enhanced FXAA] no compatible d3dcompiler DLL was available; FXAA disabled for this process");
            return false;
        }

        HRESULT CompileEmbeddedShader(
            const char* entryPoint,
            const char* target,
            ID3DBlob** bytecode)
        {
            if (!entryPoint || !target || !bytecode)
                return E_INVALIDARG;
            *bytecode = nullptr;

            if (!LoadD3DCompiler())
                return E_NOINTERFACE;

            const void* source = nullptr;
            UINT sourceSize = 0;
            if (!LoadEmbeddedResource(IDR_DX11_ENHANCED_FXAA_HLSL, source, sourceSize))
                return HRESULT_FROM_WIN32(ERROR_RESOURCE_DATA_NOT_FOUND);

            EmbeddedFxaaInclude include;
            ID3DBlob* errors = nullptr;
            const UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
            const HRESULT hr = g_D3DCompile(
                source,
                sourceSize,
                "dx11_enhanced_fxaa.hlsl",
                nullptr,
                &include,
                entryPoint,
                target,
                flags,
                0,
                bytecode,
                &errors);

            if (FAILED(hr))
            {
                if (errors && errors->GetBufferPointer() && errors->GetBufferSize())
                {
                    const int logLength = static_cast<int>((std::min)(
                        static_cast<SIZE_T>(4096),
                        errors->GetBufferSize()));
                    LogShimA(
                        LogLevel::Error,
                        kComponent,
                        "[DX11 Enhanced FXAA] %s/%s compile failed hr=0x%08X: %.*s",
                        entryPoint,
                        target,
                        static_cast<unsigned>(hr),
                        logLength,
                        static_cast<const char*>(errors->GetBufferPointer()));
                }
                else
                {
                    LogShimA(
                        LogLevel::Error,
                        kComponent,
                        "[DX11 Enhanced FXAA] %s/%s compile failed hr=0x%08X",
                        entryPoint,
                        target,
                        static_cast<unsigned>(hr));
                }
            }

            SafeRelease(errors);
            return hr;
        }

        struct FxaaFrameConstants
        {
            float rcpFrame[2] = {};
            float padding[2] = {};
        };

        struct FxaaRuntime
        {
            ID3D11Device* device = nullptr;
            ID3D11DeviceContext* context = nullptr;
            ID3D11VertexShader* vertexShader = nullptr;
            ID3D11PixelShader* pixelShader = nullptr;
            ID3D11SamplerState* sampler = nullptr;
            ID3D11Buffer* frameConstants = nullptr;
            ID3D11RasterizerState* rasterizerState = nullptr;
            ID3D11DepthStencilState* depthStencilState = nullptr;
            ID3D11Texture2D* inputTexture = nullptr;
            ID3D11ShaderResourceView* inputSrv = nullptr;
            UINT sourceWidth = 0;
            UINT sourceHeight = 0;
            DXGI_FORMAT sourceFormat = DXGI_FORMAT_UNKNOWN;
            bool readyLogged = false;

            void ReleaseSizeResources()
            {
                SafeRelease(inputSrv);
                SafeRelease(inputTexture);
                sourceWidth = 0;
                sourceHeight = 0;
                sourceFormat = DXGI_FORMAT_UNKNOWN;
            }

            void Reset()
            {
                ReleaseSizeResources();
                SafeRelease(depthStencilState);
                SafeRelease(rasterizerState);
                SafeRelease(frameConstants);
                SafeRelease(sampler);
                SafeRelease(pixelShader);
                SafeRelease(vertexShader);
                SafeRelease(context);
                SafeRelease(device);
                readyLogged = false;
            }
        };

        FxaaRuntime g_Runtime;

        struct SavedContextState
        {
            explicit SavedContextState(ID3D11DeviceContext* ctx)
                : context(ctx)
            {
                context->OMGetRenderTargets(
                    static_cast<UINT>(renderTargets.size()),
                    renderTargets.data(),
                    &depthStencilView);
                context->OMGetBlendState(&blendState, blendFactor, &sampleMask);
                context->OMGetDepthStencilState(&depthStencilState, &stencilRef);
                context->RSGetState(&rasterizerState);

                viewportCount = static_cast<UINT>(viewports.size());
                context->RSGetViewports(&viewportCount, viewports.data());

                context->IAGetInputLayout(&inputLayout);
                context->IAGetPrimitiveTopology(&topology);

                vsClassCount = static_cast<UINT>(vsClasses.size());
                context->VSGetShader(&vertexShader, vsClasses.data(), &vsClassCount);
                psClassCount = static_cast<UINT>(psClasses.size());
                context->PSGetShader(&pixelShader, psClasses.data(), &psClassCount);
                gsClassCount = static_cast<UINT>(gsClasses.size());
                context->GSGetShader(&geometryShader, gsClasses.data(), &gsClassCount);
                hsClassCount = static_cast<UINT>(hsClasses.size());
                context->HSGetShader(&hullShader, hsClasses.data(), &hsClassCount);
                dsClassCount = static_cast<UINT>(dsClasses.size());
                context->DSGetShader(&domainShader, dsClasses.data(), &dsClassCount);

                context->PSGetShaderResources(0, 1, &psSrv0);
                context->PSGetSamplers(0, 1, &psSampler0);
                context->PSGetConstantBuffers(0, 1, &psConstantBuffer0);
                context->GetPredication(&predicate, &predicateValue);
            }

            ~SavedContextState()
            {
                Restore();
            }

            void Restore()
            {
                if (!context || restored)
                    return;
                restored = true;

                context->SetPredication(predicate, predicateValue);
                context->IASetInputLayout(inputLayout);
                context->IASetPrimitiveTopology(topology);
                context->VSSetShader(vertexShader, vsClasses.data(), vsClassCount);
                context->PSSetShader(pixelShader, psClasses.data(), psClassCount);
                context->GSSetShader(geometryShader, gsClasses.data(), gsClassCount);
                context->HSSetShader(hullShader, hsClasses.data(), hsClassCount);
                context->DSSetShader(domainShader, dsClasses.data(), dsClassCount);
                context->PSSetShaderResources(0, 1, &psSrv0);
                context->PSSetSamplers(0, 1, &psSampler0);
                context->PSSetConstantBuffers(0, 1, &psConstantBuffer0);
                context->RSSetState(rasterizerState);
                if (viewportCount > 0)
                    context->RSSetViewports(viewportCount, viewports.data());
                context->OMSetBlendState(blendState, blendFactor, sampleMask);
                context->OMSetDepthStencilState(depthStencilState, stencilRef);
                context->OMSetRenderTargets(
                    static_cast<UINT>(renderTargets.size()),
                    renderTargets.data(),
                    depthStencilView);

                ReleaseCapturedRefs();
            }

            void ReleaseCapturedRefs()
            {
                for (auto*& view : renderTargets)
                    SafeRelease(view);
                SafeRelease(depthStencilView);
                SafeRelease(blendState);
                SafeRelease(depthStencilState);
                SafeRelease(rasterizerState);
                SafeRelease(inputLayout);
                SafeRelease(vertexShader);
                SafeRelease(pixelShader);
                SafeRelease(geometryShader);
                SafeRelease(hullShader);
                SafeRelease(domainShader);
                for (UINT i = 0; i < vsClassCount; ++i) SafeRelease(vsClasses[i]);
                for (UINT i = 0; i < psClassCount; ++i) SafeRelease(psClasses[i]);
                for (UINT i = 0; i < gsClassCount; ++i) SafeRelease(gsClasses[i]);
                for (UINT i = 0; i < hsClassCount; ++i) SafeRelease(hsClasses[i]);
                for (UINT i = 0; i < dsClassCount; ++i) SafeRelease(dsClasses[i]);
                SafeRelease(psSrv0);
                SafeRelease(psSampler0);
                SafeRelease(psConstantBuffer0);
                SafeRelease(predicate);
            }

            ID3D11DeviceContext* context = nullptr;
            std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> renderTargets = {};
            ID3D11DepthStencilView* depthStencilView = nullptr;
            ID3D11BlendState* blendState = nullptr;
            FLOAT blendFactor[4] = {};
            UINT sampleMask = 0xFFFFFFFFu;
            ID3D11DepthStencilState* depthStencilState = nullptr;
            UINT stencilRef = 0;
            ID3D11RasterizerState* rasterizerState = nullptr;
            std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> viewports = {};
            UINT viewportCount = 0;
            ID3D11InputLayout* inputLayout = nullptr;
            D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;

            ID3D11VertexShader* vertexShader = nullptr;
            ID3D11PixelShader* pixelShader = nullptr;
            ID3D11GeometryShader* geometryShader = nullptr;
            ID3D11HullShader* hullShader = nullptr;
            ID3D11DomainShader* domainShader = nullptr;
            std::array<ID3D11ClassInstance*, kMaxShaderClassInstances> vsClasses = {};
            std::array<ID3D11ClassInstance*, kMaxShaderClassInstances> psClasses = {};
            std::array<ID3D11ClassInstance*, kMaxShaderClassInstances> gsClasses = {};
            std::array<ID3D11ClassInstance*, kMaxShaderClassInstances> hsClasses = {};
            std::array<ID3D11ClassInstance*, kMaxShaderClassInstances> dsClasses = {};
            UINT vsClassCount = 0;
            UINT psClassCount = 0;
            UINT gsClassCount = 0;
            UINT hsClassCount = 0;
            UINT dsClassCount = 0;

            ID3D11ShaderResourceView* psSrv0 = nullptr;
            ID3D11SamplerState* psSampler0 = nullptr;
            ID3D11Buffer* psConstantBuffer0 = nullptr;
            ID3D11Predicate* predicate = nullptr;
            BOOL predicateValue = FALSE;
            bool restored = false;
        };

        bool CreateDeviceResources(ID3D11Device* device)
        {
            if (!device)
                return false;

            if (device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0)
            {
                LogShimA(
                    LogLevel::Warn,
                    kComponent,
                    "[DX11 Enhanced FXAA] D3D feature level 11_0 is required for the HLSL5/Gather path; featureLevel=0x%X",
                    static_cast<unsigned>(device->GetFeatureLevel()));
                return false;
            }

            ID3DBlob* vsBlob = nullptr;
            ID3DBlob* psBlob = nullptr;
            HRESULT hr = CompileEmbeddedShader("VSMain", "vs_5_0", &vsBlob);
            if (FAILED(hr))
            {
                g_PermanentFault.store(true, std::memory_order_release);
                return false;
            }

            hr = CompileEmbeddedShader("PSMain", "ps_5_0", &psBlob);
            if (FAILED(hr))
            {
                SafeRelease(vsBlob);
                g_PermanentFault.store(true, std::memory_order_release);
                return false;
            }

            hr = device->CreateVertexShader(
                vsBlob->GetBufferPointer(),
                vsBlob->GetBufferSize(),
                nullptr,
                &g_Runtime.vertexShader);
            if (SUCCEEDED(hr))
            {
                hr = device->CreatePixelShader(
                    psBlob->GetBufferPointer(),
                    psBlob->GetBufferSize(),
                    nullptr,
                    &g_Runtime.pixelShader);
            }
            SafeRelease(vsBlob);
            SafeRelease(psBlob);

            if (FAILED(hr))
            {
                LogShimA(
                    LogLevel::Error,
                    kComponent,
                    "[DX11 Enhanced FXAA] failed to create SM5 shaders hr=0x%08X",
                    static_cast<unsigned>(hr));
                return false;
            }

            D3D11_SAMPLER_DESC samplerDesc = {};
            samplerDesc.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
            samplerDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
            samplerDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
            samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            samplerDesc.MaxAnisotropy = 1;
            samplerDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
            samplerDesc.MinLOD = 0.0f;
            samplerDesc.MaxLOD = FLT_MAX;
            hr = device->CreateSamplerState(&samplerDesc, &g_Runtime.sampler);

            if (SUCCEEDED(hr))
            {
                D3D11_BUFFER_DESC cbDesc = {};
                cbDesc.ByteWidth = sizeof(FxaaFrameConstants);
                cbDesc.Usage = D3D11_USAGE_DEFAULT;
                cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
                hr = device->CreateBuffer(&cbDesc, nullptr, &g_Runtime.frameConstants);
            }

            if (SUCCEEDED(hr))
            {
                D3D11_RASTERIZER_DESC rasterDesc = {};
                rasterDesc.FillMode = D3D11_FILL_SOLID;
                rasterDesc.CullMode = D3D11_CULL_NONE;
                rasterDesc.DepthClipEnable = TRUE;
                hr = device->CreateRasterizerState(&rasterDesc, &g_Runtime.rasterizerState);
            }

            if (SUCCEEDED(hr))
            {
                D3D11_DEPTH_STENCIL_DESC depthDesc = {};
                depthDesc.DepthEnable = FALSE;
                depthDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
                depthDesc.DepthFunc = D3D11_COMPARISON_ALWAYS;
                depthDesc.StencilEnable = FALSE;
                hr = device->CreateDepthStencilState(&depthDesc, &g_Runtime.depthStencilState);
            }

            if (FAILED(hr))
            {
                LogShimA(
                    LogLevel::Error,
                    kComponent,
                    "[DX11 Enhanced FXAA] failed to create fixed presentation state hr=0x%08X",
                    static_cast<unsigned>(hr));
                return false;
            }

            return true;
        }

        bool EnsureDeviceResources(ID3D11Device* device)
        {
            if (!device)
                return false;

            if (g_Runtime.device == device &&
                g_Runtime.context &&
                g_Runtime.vertexShader &&
                g_Runtime.pixelShader)
            {
                return true;
            }

            // A failed attempt that was not a permanent fault (a shader or a
            // state object the device refused) used to be retried on the very
            // next Present, recompiling both shaders each time. Back off for a
            // second between attempts.
            static ULONGLONG s_nextAttemptTick = 0;
            const ULONGLONG now = GetTickCount64();
            if (now < s_nextAttemptTick)
                return false;

            g_Runtime.Reset();
            device->AddRef();
            g_Runtime.device = device;
            device->GetImmediateContext(&g_Runtime.context);
            if (!g_Runtime.context || !CreateDeviceResources(device))
            {
                g_Runtime.Reset();
                s_nextAttemptTick = now + 1000;
                return false;
            }

            s_nextAttemptTick = 0;
            return true;
        }

        bool EnsureSourceResources(const D3D11_TEXTURE2D_DESC& backbufferDesc)
        {
            if (g_Runtime.inputTexture &&
                g_Runtime.inputSrv &&
                g_Runtime.sourceWidth == backbufferDesc.Width &&
                g_Runtime.sourceHeight == backbufferDesc.Height &&
                g_Runtime.sourceFormat == backbufferDesc.Format)
            {
                return true;
            }

            g_Runtime.ReleaseSizeResources();

            D3D11_TEXTURE2D_DESC inputDesc = {};
            inputDesc.Width = backbufferDesc.Width;
            inputDesc.Height = backbufferDesc.Height;
            inputDesc.MipLevels = 1;
            inputDesc.ArraySize = 1;
            inputDesc.Format = backbufferDesc.Format;
            inputDesc.SampleDesc.Count = 1;
            inputDesc.SampleDesc.Quality = 0;
            inputDesc.Usage = D3D11_USAGE_DEFAULT;
            inputDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

            HRESULT hr = g_Runtime.device->CreateTexture2D(
                &inputDesc,
                nullptr,
                &g_Runtime.inputTexture);
            if (SUCCEEDED(hr))
            {
                D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
                srvDesc.Format = backbufferDesc.Format;
                srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                srvDesc.Texture2D.MostDetailedMip = 0;
                srvDesc.Texture2D.MipLevels = 1;
                hr = g_Runtime.device->CreateShaderResourceView(
                    g_Runtime.inputTexture,
                    &srvDesc,
                    &g_Runtime.inputSrv);
            }

            if (FAILED(hr))
            {
                LogShimA(
                    LogLevel::Error,
                    kComponent,
                    "[DX11 Enhanced FXAA] failed to create %ux%u %s input copy/SRV hr=0x%08X",
                    backbufferDesc.Width,
                    backbufferDesc.Height,
                    DxgiFormatName(backbufferDesc.Format),
                    static_cast<unsigned>(hr));
                g_Runtime.ReleaseSizeResources();
                return false;
            }

            g_Runtime.sourceWidth = backbufferDesc.Width;
            g_Runtime.sourceHeight = backbufferDesc.Height;
            g_Runtime.sourceFormat = backbufferDesc.Format;

            FxaaFrameConstants constants = {};
            constants.rcpFrame[0] = 1.0f / static_cast<float>(backbufferDesc.Width);
            constants.rcpFrame[1] = 1.0f / static_cast<float>(backbufferDesc.Height);
            g_Runtime.context->UpdateSubresource(
                g_Runtime.frameConstants,
                0,
                nullptr,
                &constants,
                0,
                0);

            LogShimA(
                LogLevel::Info,
                kComponent,
                "[DX11 Enhanced FXAA] presentation resources ready size=%ux%u format=%s preset=39 GREEN_AS_LUMA=1",
                backbufferDesc.Width,
                backbufferDesc.Height,
                DxgiFormatName(backbufferDesc.Format));
            return true;
        }

        bool AcceptTargetFormat(DXGI_FORMAT format, UINT width, UINT height, const char* where)
        {
            if (width != 0 && height != 0 && IsSupportedEncodedLdrFormat(format))
            {
                g_UnsupportedFormatLogged.store(false, std::memory_order_release);
                return true;
            }
            if (!g_UnsupportedFormatLogged.exchange(true, std::memory_order_acq_rel))
            {
                LogShimA(
                    LogLevel::Warn,
                    kComponent,
                    "[DX11 Enhanced FXAA] skipped unsupported %s format=%s(%u) size=%ux%u; only ordinary 8-bit UNORM LDR targets are accepted because FXAA runs on encoded/non-linear RGB",
                    where,
                    DxgiFormatName(format),
                    static_cast<unsigned>(format),
                    width,
                    height);
            }
            return false;
        }

        // Copies or resolves `source` into the input texture and draws FXAA
        // into `targetRtv` (a view of `source`). The caller holds
        // g_RuntimeMutex and has made the device resources ready. Every
        // context state the pass touches is restored before returning.
        bool RunFxaaPass(
            ID3D11Texture2D* source,
            const D3D11_TEXTURE2D_DESC& sourceDesc,
            DXGI_FORMAT viewFormat,
            ID3D11RenderTargetView* targetRtv)
        {
            D3D11_TEXTURE2D_DESC inputDesc = sourceDesc;
            inputDesc.Format = viewFormat;
            if (!EnsureSourceResources(inputDesc))
                return false;

            // Capture before unbinding the game's targets. The RAII object
            // restores every state we mutate, including shader class
            // instances and predication, before control returns to Ogre.
            SavedContextState saved(g_Runtime.context);

            g_Runtime.context->SetPredication(nullptr, FALSE);
            g_Runtime.context->OMSetRenderTargets(0, nullptr, nullptr);

            if (sourceDesc.SampleDesc.Count > 1)
                g_Runtime.context->ResolveSubresource(g_Runtime.inputTexture, 0, source, 0, viewFormat);
            else
                g_Runtime.context->CopySubresourceRegion(g_Runtime.inputTexture, 0, 0, 0, 0, source, 0, nullptr);

            g_Runtime.context->OMSetRenderTargets(1, &targetRtv, nullptr);

            const FLOAT blendFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            g_Runtime.context->OMSetBlendState(nullptr, blendFactor, 0xFFFFFFFFu);
            g_Runtime.context->OMSetDepthStencilState(g_Runtime.depthStencilState, 0);
            g_Runtime.context->RSSetState(g_Runtime.rasterizerState);

            D3D11_VIEWPORT viewport = {};
            viewport.Width = static_cast<float>(sourceDesc.Width);
            viewport.Height = static_cast<float>(sourceDesc.Height);
            viewport.MaxDepth = 1.0f;
            g_Runtime.context->RSSetViewports(1, &viewport);

            g_Runtime.context->IASetInputLayout(nullptr);
            g_Runtime.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            g_Runtime.context->VSSetShader(g_Runtime.vertexShader, nullptr, 0);
            g_Runtime.context->GSSetShader(nullptr, nullptr, 0);
            g_Runtime.context->HSSetShader(nullptr, nullptr, 0);
            g_Runtime.context->DSSetShader(nullptr, nullptr, 0);
            g_Runtime.context->PSSetShader(g_Runtime.pixelShader, nullptr, 0);
            g_Runtime.context->PSSetShaderResources(0, 1, &g_Runtime.inputSrv);
            g_Runtime.context->PSSetSamplers(0, 1, &g_Runtime.sampler);
            g_Runtime.context->PSSetConstantBuffers(0, 1, &g_Runtime.frameConstants);

            g_Runtime.context->Draw(3, 0);

            // Explicitly unbind our SRV before the saved game state is put
            // back. This also guarantees the input texture is no longer a
            // read dependency when the next frame copies into it.
            ID3D11ShaderResourceView* nullSrv = nullptr;
            g_Runtime.context->PSSetShaderResources(0, 1, &nullSrv);
            return true;
        }

        bool PassAllowed()
        {
            return g_FxaaEnabled.load(std::memory_order_acquire) &&
                !g_ShutdownRequested.load(std::memory_order_acquire) &&
                !g_PermanentFault.load(std::memory_order_acquire);
        }

        bool EnsureRuntimeFromSwapChain(IDXGISwapChain* swapChain)
        {
            ID3D11Device* device = nullptr;
            HRESULT hr = swapChain->GetDevice(
                __uuidof(ID3D11Device),
                reinterpret_cast<void**>(&device));
            if (FAILED(hr) || !device)
                return false;
            const bool ready = EnsureDeviceResources(device);
            SafeRelease(device);
            return ready;
        }

        // Scene pass: FXAA on whatever colour target the main viewport is
        // rendering into (the backbuffer, or Glow's rt_output) at the
        // world/HUD seam, so screen-space UI, text and the HUD drawn after it
        // stay sharp.
        UINT g_ScenePassLogs = 0;

        bool ApplyFxaaToBoundTarget(unsigned queueGroup)
        {
            if (!PassAllowed())
                return false;

            std::lock_guard<std::mutex> lock(g_RuntimeMutex);
            if (!g_Runtime.context || !g_Runtime.vertexShader || !g_Runtime.pixelShader)
                return false;

            ID3D11RenderTargetView* rtv = nullptr;
            ID3D11DepthStencilView* dsv = nullptr;
            g_Runtime.context->OMGetRenderTargets(1, &rtv, &dsv);
            SafeRelease(dsv);
            if (!rtv)
                return false;

            D3D11_RENDER_TARGET_VIEW_DESC rtvDesc = {};
            rtv->GetDesc(&rtvDesc);
            ID3D11Resource* resource = nullptr;
            rtv->GetResource(&resource);
            ID3D11Texture2D* texture = nullptr;
            if (resource)
                resource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&texture));
            SafeRelease(resource);

            bool ran = false;
            if (texture)
            {
                D3D11_TEXTURE2D_DESC desc = {};
                texture->GetDesc(&desc);
                const bool wholeSurface = desc.ArraySize == 1 &&
                    ((rtvDesc.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D && rtvDesc.Texture2D.MipSlice == 0) ||
                     rtvDesc.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2DMS);
                if (wholeSurface && AcceptTargetFormat(rtvDesc.Format, desc.Width, desc.Height, "scene target"))
                    ran = RunFxaaPass(texture, desc, rtvDesc.Format, rtv);

                if (g_ScenePassLogs < 3)
                {
                    ++g_ScenePassLogs;
                    LogShimA(
                        LogLevel::Info,
                        kComponent,
                        "[DX11 Enhanced FXAA] scene pass at render queue group %u ran=%u target=0x%p %ux%u %s samples=%u view=%u",
                        queueGroup,
                        ran ? 1u : 0u,
                        texture,
                        desc.Width,
                        desc.Height,
                        DxgiFormatName(rtvDesc.Format),
                        desc.SampleDesc.Count,
                        static_cast<unsigned>(rtvDesc.ViewDimension));
                }
            }

            SafeRelease(texture);
            SafeRelease(rtv);
            return ran;
        }

        // Ogre::RenderQueueListener as OgreMain 1.x lays it out (five virtual
        // slots: deleting dtor, preRenderQueues, postRenderQueues,
        // renderQueueStarted, renderQueueEnded; checked against the stock
        // listeners at 0x0087B894 and 0x00892260). The String& is never read.
        class SceneBoundaryListener
        {
        public:
            virtual ~SceneBoundaryListener() = default;
            virtual void preRenderQueues() {}
            virtual void postRenderQueues() {}
            virtual void renderQueueStarted(unsigned char queueGroup, const void* invocation, bool& skip);
            virtual void renderQueueEnded(unsigned char, const void*, bool&) {}
        };

        // Groups 60 and up are screen-space (cUI widgets and text at
        // 60 + nesting depth, the HUD at 100); everything below is world.
        // Redux's own Glow listener treats 100 as the seam; starting at 60
        // also keeps screen-space text out of the pass, at the cost of
        // leaving the rare group-95 fading meshes unfiltered when such text
        // is present.
        constexpr unsigned kFirstScreenSpaceGroup = 60;

        using FnRootSingleton = void*(__cdecl*)();
        using FnRootRenderSystem = void*(__thiscall*)(void*);
        using FnRenderSystemViewport = void*(__thiscall*)(void*);
        using FnAddRenderQueueListener = void(__thiscall*)(void*, void*);

        SceneBoundaryListener g_SceneListener;
        FnRenderSystemViewport g_OgreCurrentViewport = nullptr;
        void* g_OgreRenderSystem = nullptr;
        uintptr_t g_RenderGlobalsSlot = 0;
        void* g_RegisteredSceneManager = nullptr;
        bool g_SceneListenerFailed = false;
        bool g_ScenePassDoneThisFrame = false;

        bool IsMainViewportRendering()
        {
            __try
            {
                const uintptr_t record = *reinterpret_cast<const uintptr_t*>(g_RenderGlobalsSlot);
                if (!record)
                    return false;
                void* mainViewport = *reinterpret_cast<void* const*>(record + 0x1C);
                return mainViewport && g_OgreCurrentViewport(g_OgreRenderSystem) == mainViewport;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void SceneBoundaryListener::renderQueueStarted(unsigned char queueGroup, const void*, bool&)
        {
            if (queueGroup < kFirstScreenSpaceGroup || g_ScenePassDoneThisFrame ||
                !g_RegisteredSceneManager || !IsMainViewportRendering())
            {
                return;
            }
            g_ScenePassDoneThisFrame = true;
            // Special refraction draws into the scene first so FXAA covers
            // it; a no-op when that pass is off or already ran this frame.
            RunDx11EnhancedRefractionAtSceneBoundary(queueGroup);
            // If FP16 HDR is active for this frame, resolve bloom + ACES
            // tonemap into the original 8-bit LDR target first so FXAA runs on
            // encoded LDR rather than linear FP16; a no-op when HDR is off or
            // already resolved this frame.
            ResolveDx11HdrPipelineAtSceneBoundary();
            ApplyFxaaToBoundTarget(queueGroup);
            // The cinematic grade goes after FXAA (FXAA expects the game's
            // own encoded colour); a no-op when that pass is off.
            RunDx11CinematicLookAtSceneBoundary(queueGroup);
            // [Graphics] Brightness goes last, on the finished world
            // image; a no-op at 1.0.
            RunDx11BrightnessAtSceneBoundary(queueGroup);
        }

        bool ResolveSceneListenerApis()
        {
            HMODULE ogre = GetModuleHandleW(L"OgreMain.dll");
            g_RenderGlobalsSlot = EngineGlobals::RenderGlobals();
            if (!ogre || !g_RenderGlobalsSlot)
                return false;
            auto root = reinterpret_cast<FnRootSingleton>(
                GetProcAddress(ogre, "?getSingletonPtr@Root@Ogre@@SAPAV12@XZ"));
            auto renderSystem = reinterpret_cast<FnRootRenderSystem>(
                GetProcAddress(ogre, "?getRenderSystem@Root@Ogre@@QAEPAVRenderSystem@2@XZ"));
            g_OgreCurrentViewport = reinterpret_cast<FnRenderSystemViewport>(
                GetProcAddress(ogre, "?_getViewport@RenderSystem@Ogre@@UAEPAVViewport@2@XZ"));
            if (!root || !renderSystem || !g_OgreCurrentViewport)
                return false;
            __try
            {
                void* rootObject = root();
                g_OgreRenderSystem = rootObject ? renderSystem(rootObject) : nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                g_OgreRenderSystem = nullptr;
            }
            return g_OgreRenderSystem != nullptr;
        }

        bool AddListenerGuarded(FnAddRenderQueueListener add, void* sceneManager)
        {
            __try
            {
                add(sceneManager, &g_SceneListener);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void* ReadSceneManagerGuarded()
        {
            __try
            {
                const uintptr_t record = *reinterpret_cast<const uintptr_t*>(g_RenderGlobalsSlot);
                return record ? *reinterpret_cast<void* const*>(record + 0x08) : nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        // Called from Present on the render thread. Registers the listener
        // once the SceneManager exists, and again if it is ever replaced.
        // False means the scene pass is unavailable for this process and
        // Present keeps the whole-frame pass.
        bool EnsureSceneListener()
        {
            if (g_SceneListenerFailed)
                return false;

            static FnAddRenderQueueListener s_add = nullptr;
            if (!s_add)
            {
                HMODULE ogre = GetModuleHandleW(L"OgreMain.dll");
                s_add = ogre ? reinterpret_cast<FnAddRenderQueueListener>(GetProcAddress(
                    ogre, "?addRenderQueueListener@SceneManager@Ogre@@UAEXPAVRenderQueueListener@2@@Z")) : nullptr;
                if (!s_add || !ResolveSceneListenerApis())
                {
                    g_SceneListenerFailed = true;
                    LogShimA(
                        LogLevel::Warn,
                        kComponent,
                        "[DX11 Enhanced FXAA] Ogre render queue APIs or RenderGlobals unavailable; FXAA stays at Present and also covers HUD/text");
                    return false;
                }
            }

            void* sceneManager = ReadSceneManagerGuarded();
            if (!sceneManager)
                return g_RegisteredSceneManager != nullptr;
            if (sceneManager == g_RegisteredSceneManager)
                return true;

            if (!AddListenerGuarded(s_add, sceneManager))
            {
                g_SceneListenerFailed = true;
                g_RegisteredSceneManager = nullptr;
                LogShimA(
                    LogLevel::Warn,
                    kComponent,
                    "[DX11 Enhanced FXAA] addRenderQueueListener faulted on SceneManager=0x%p; FXAA stays at Present",
                    sceneManager);
                return false;
            }
            g_RegisteredSceneManager = sceneManager;
            LogShimA(
                LogLevel::Info,
                kComponent,
                "[DX11 Enhanced FXAA] scene pass armed on SceneManager=0x%p: FXAA runs before render queue group %u on the main viewport, so UI, text and HUD are not filtered",
                sceneManager,
                kFirstScreenSpaceGroup);
            return true;
        }

        bool ApplyFxaa(IDXGISwapChain* swapChain)
        {
            if (!swapChain || !PassAllowed())
                return false;

            std::lock_guard<std::mutex> lock(g_RuntimeMutex);
            if (!EnsureRuntimeFromSwapChain(swapChain))
                return false;

            ID3D11Texture2D* backbuffer = nullptr;
            HRESULT hr = swapChain->GetBuffer(
                0,
                __uuidof(ID3D11Texture2D),
                reinterpret_cast<void**>(&backbuffer));
            if (FAILED(hr) || !backbuffer)
                return false;

            D3D11_TEXTURE2D_DESC backbufferDesc = {};
            backbuffer->GetDesc(&backbufferDesc);

            if (!AcceptTargetFormat(backbufferDesc.Format, backbufferDesc.Width, backbufferDesc.Height, "presentation"))
            {
                SafeRelease(backbuffer);
                return false;
            }

            D3D11_RENDER_TARGET_VIEW_DESC rtvDesc = {};
            rtvDesc.Format = backbufferDesc.Format;
            if (backbufferDesc.SampleDesc.Count > 1)
            {
                rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMS;
            }
            else
            {
                rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
                rtvDesc.Texture2D.MipSlice = 0;
            }

            ID3D11RenderTargetView* backbufferRtv = nullptr;
            hr = g_Runtime.device->CreateRenderTargetView(
                backbuffer,
                &rtvDesc,
                &backbufferRtv);
            if (FAILED(hr) || !backbufferRtv)
            {
                LogShimA(
                    LogLevel::Warn,
                    kComponent,
                    "[DX11 Enhanced FXAA] backbuffer RTV creation failed hr=0x%08X",
                    static_cast<unsigned>(hr));
                SafeRelease(backbuffer);
                return false;
            }

            RunFxaaPass(backbuffer, backbufferDesc, backbufferDesc.Format, backbufferRtv);

            // Never hold a swapchain-backbuffer reference across Present. DXGI
            // requires all such references to be released before ResizeBuffers;
            // retaining an RTV here would break fullscreen/resize transitions.
            SafeRelease(backbufferRtv);
            SafeRelease(backbuffer);
            return true;
        }

        void ObserveBridgeOverlayParameters(bool identity) { g_BridgeIdentityOverlayParameters = identity; }
        void ObserveBridgeOverlay(ID3D11DeviceContext* context)
        {
            if (!g_FrameBridgeEnabled.load() || g_ShutdownRequested.load()) return;
            try
            {
                std::lock_guard<std::mutex> lock(g_FrameBridgeMutex);
                if (!g_FrameBridge.AwaitingOverlay() || !g_FrameBridgeSceneSwapChain) return;
                FrameBridge::CameraSnapshot camera{};
                if (!FrameBridge::ObserveViewportCamera(camera)) return;
                Microsoft::WRL::ComPtr<ID3D11Texture2D> backbuffer;
                if (FAILED(g_FrameBridgeSceneSwapChain->GetBuffer(0, IID_PPV_ARGS(&backbuffer)))) return;
                g_FrameBridge.BeforeOverlay(context, backbuffer.Get(), camera);
            }
            catch (...) { LogShimA(LogLevel::Warn, kComponent, "[FrameBridge] overlay observation failed; frame remains unqualified"); }
        }

        bool SuppressReferenceEffect(ID3D11DeviceContext* context)
        {
            if(!g_WorldEffectsReferenceEnabled.load()||!g_ReferenceObserverReady.load()||g_BridgeIdentityOverlayParameters||!g_FrameBridgeEnabled.load()||g_ShutdownRequested.load()) return false;
            try
            {
                std::lock_guard<std::mutex> lock(g_FrameBridgeMutex);
                if(!g_FrameBridgeSceneSwapChain||!g_FrameBridge.Active()) return false;
                void* expectedShader=nullptr; std::uint32_t width=0,height=0;
                if(!FrameBridge::ObserveBoundEffectProgram(expectedShader,width,height)) return false;
                DXGI_SWAP_CHAIN_DESC swap{}; if(FAILED(g_FrameBridgeSceneSwapChain->GetDesc(&swap))) return false;
                Microsoft::WRL::ComPtr<ID3D11PixelShader> shader;
                context->PSGetShader(&shader,nullptr,nullptr);
                Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depthState;
                Microsoft::WRL::ComPtr<ID3D11BlendState> blendState;
                UINT stencil=0,sampleMask=0; FLOAT factors[4]{};
                context->OMGetDepthStencilState(&depthState,&stencil); context->OMGetBlendState(&blendState,factors,&sampleMask);
                if(!depthState||!blendState||sampleMask!=0xFFFFFFFFu) return false;
                D3D11_DEPTH_STENCIL_DESC depth{}; D3D11_BLEND_DESC blend{};
                depthState->GetDesc(&depth); blendState->GetDesc(&blend);
                UINT views=1; D3D11_VIEWPORT viewport{}; context->RSGetViewports(&views,&viewport);
                Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
                Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depthView;
                Microsoft::WRL::ComPtr<ID3D11Resource> resource;
                Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
                context->OMGetRenderTargets(1,&target,&depthView);
                if(!target||!depthView) return false; target->GetResource(&resource);
                if(FAILED(resource.As(&texture))) return false;
                D3D11_TEXTURE2D_DESC description{}; texture->GetDesc(&description);
                Microsoft::WRL::ComPtr<ID3D11Resource> depthResource;
                Microsoft::WRL::ComPtr<ID3D11Texture2D> depthTexture;
                depthView->GetResource(&depthResource); if(FAILED(depthResource.As(&depthTexture))) return false;
                D3D11_TEXTURE2D_DESC depthDescription{}; depthTexture->GetDesc(&depthDescription);
                if(depthDescription.Width!=description.Width||depthDescription.Height!=description.Height||depthDescription.SampleDesc.Count!=description.SampleDesc.Count) return false;
                FrameBridge::WorldEffectFacts facts{};
                facts.requested=true; facts.qualifiedApis=true; facts.effectProgram=true;
                facts.boundShaderMatches=shader.Get()==expectedShader; facts.identityOverlay=g_BridgeIdentityOverlayParameters;
                facts.immediate=context->GetType()==D3D11_DEVICE_CONTEXT_IMMEDIATE;
                facts.depthEnabled=depth.DepthEnable!=FALSE; facts.depthWrites=depth.DepthWriteMask!=D3D11_DEPTH_WRITE_MASK_ZERO;
                const auto& rt=blend.RenderTarget[0]; facts.blendEnabled=rt.BlendEnable!=FALSE; facts.alphaToCoverage=blend.AlphaToCoverageEnable!=FALSE;
                facts.sourceBlend=rt.SrcBlend; facts.destinationBlend=rt.DestBlend; facts.blendOperation=rt.BlendOp; facts.colorWriteMask=rt.RenderTargetWriteMask;
                facts.viewportMatches=views==1&&viewport.TopLeftX==0&&viewport.TopLeftY==0&&viewport.Width==static_cast<float>(width)&&viewport.Height==static_cast<float>(height);
                facts.targetMatches=width==swap.BufferDesc.Width&&height==swap.BufferDesc.Height&&description.Width==width&&description.Height==height&&description.Format==swap.BufferDesc.Format;
                if(!FrameBridge::SuppressWorldEffectReference(facts))
                {
                    static unsigned declined=0;
                    if(declined++<8) LogShimA(LogLevel::Info,kComponent,"[FrameBridge] reference effect declined shaderMatch=%u identity=%u depth=%u writes=%u blend=%u src=%u dst=%u op=%u mask=%u viewportMatch=%u targetMatch=%u dims=%ux%u swap=%ux%u target=%ux%u formats=%u/%u",facts.boundShaderMatches?1u:0u,facts.identityOverlay?1u:0u,facts.depthEnabled?1u:0u,facts.depthWrites?1u:0u,facts.blendEnabled?1u:0u,facts.sourceBlend,facts.destinationBlend,facts.blendOperation,facts.colorWriteMask,facts.viewportMatches?1u:0u,facts.targetMatches?1u:0u,width,height,swap.BufferDesc.Width,swap.BufferDesc.Height,description.Width,description.Height,static_cast<unsigned>(swap.BufferDesc.Format),static_cast<unsigned>(description.Format));
                    return false;
                }
                const auto calls=g_WorldEffectsReferenceSkipped.fetch_add(1)+1;
                if(calls<=3||calls%300==0) LogShimA(LogLevel::Info,kComponent,"[FrameBridge] world-effect reference skipped=%u program=Effect_fragment size=%ux%u; terrain/sky/identity HUD retained",calls,width,height);
                return true;
            }
            catch(...) { return false; }
        }

        void STDMETHODCALLTYPE HookBridgeDrawIndexed(ID3D11DeviceContext* context, UINT count, UINT start, INT base)
        {
            if (g_BridgeIdentityOverlayParameters && g_FrameBridgeSceneColorEnabled.load()) ObserveBridgeOverlay(context);
            if(SuppressReferenceEffect(context)) return;
            if (g_RealBridgeDrawIndexed) g_RealBridgeDrawIndexed(context, count, start, base);
        }

        void STDMETHODCALLTYPE HookBridgeClearDepth(ID3D11DeviceContext* context, ID3D11DepthStencilView* view,
            UINT flags, FLOAT depth, UINT8 stencil)
        {
            const unsigned call = g_BridgeClearCalls.fetch_add(1) + 1;
            if (call <= 8)
            {
                Microsoft::WRL::ComPtr<ID3D11Resource> resource;
                Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
                D3D11_TEXTURE2D_DESC desc{};
                if (view) { view->GetResource(&resource); resource.As(&texture); }
                if (texture) texture->GetDesc(&desc);
                LogShimA(LogLevel::Info, kComponent,
                    "[FrameBridge] clear observed call=%u context=%p type=%u flags=%u depth=%g size=%ux%u format=%u samples=%u",
                    call, context, static_cast<unsigned>(context->GetType()), flags, depth, desc.Width, desc.Height,
                    static_cast<unsigned>(desc.Format), desc.SampleDesc.Count);
            }
            if (g_FrameBridgeEnabled.load() && g_FrameBridgeDepthEnabled.load() && !g_ShutdownRequested.load())
            {
                try
                {
                    std::lock_guard<std::mutex> lock(g_FrameBridgeMutex);
                    Microsoft::WRL::ComPtr<ID3D11Texture2D> backbuffer;
                    if (g_FrameBridgeSceneSwapChain && FAILED(g_FrameBridgeSceneSwapChain->GetBuffer(0, IID_PPV_ARGS(&backbuffer))))
                        throw std::runtime_error("scene backbuffer unavailable");
                    g_FrameBridge.BeforeDepthClear(context, view, flags, &FrameBridge::ObserveViewportCamera, backbuffer.Get());
                }
                catch (...)
                {
                    g_FrameBridgeEnabled.store(false);
                    std::lock_guard<std::mutex> bridgeLock(g_FrameBridgeMutex);
                    g_FrameBridge.Stop();
                    g_FrameBridgeSceneSwapChain.Reset();
                    LogShimA(LogLevel::Warn, kComponent, "[FrameBridge] pre-clear observation failed; capture disabled");
                }
            }
            if (g_RealBridgeClearDepth) g_RealBridgeClearDepth(context, view, flags, depth, stencil);
        }

        void CaptureFrameBridge(IDXGISwapChain* swapChain)
        {
            if (!g_FrameBridgeEnabled.load(std::memory_order_acquire)) return;
            std::lock_guard<std::mutex> lock(g_FrameBridgeMutex);
            if (!g_FrameBridgeEnabled.load(std::memory_order_acquire) ||
                g_ShutdownRequested.load(std::memory_order_acquire) ||
                (g_FrameBridgeOwner && g_FrameBridgeOwner != swapChain)) return;
            Microsoft::WRL::ComPtr<ID3D11Device> device;
            Microsoft::WRL::ComPtr<ID3D11Texture2D> color;
            HRESULT hr = swapChain->GetDevice(IID_PPV_ARGS(&device));
            if (SUCCEEDED(hr)) hr = swapChain->GetBuffer(0, IID_PPV_ARGS(&color));
            if (SUCCEEDED(hr) && !g_FrameBridge.Active())
            {
                D3D11_TEXTURE2D_DESC desc{};
                color->GetDesc(&desc);
                hr = g_FrameBridge.Start(device.Get(), desc, g_FrameBridgeDepthEnabled.load(), g_FrameBridgeSceneColorEnabled.load());
                if (SUCCEEDED(hr))
                {
                    g_FrameBridgeOwner = swapChain;
                    if (g_FrameBridgeSceneColorEnabled.load()) g_FrameBridgeSceneSwapChain = swapChain;
                    if (g_FrameBridgeSceneColorEnabled.load())
                    {
                        g_ReferenceObserverReady.store(FrameBridge::InstallIdentityOverlayObserver(&ObserveBridgeOverlayParameters));
                        if(!g_ReferenceObserverReady.load()) LogShimA(LogLevel::Warn, kComponent, "[FrameBridge] identity overlay observer unavailable; before-overlay captures fail closed");
                    }
                    LogShimA(LogLevel::Info, kComponent,
                        "[FrameBridge] transport ready pid=%lu size=%ux%u depthCandidate=%u; original Present retained; DLSS and ray tracing not integrated",
                        GetCurrentProcessId(), desc.Width, desc.Height, g_FrameBridgeDepthEnabled.load() ? 1u : 0u);
                }
            }
            Microsoft::WRL::ComPtr<ID3D11Texture2D> depth;
            FrameBridge::CameraSnapshot camera{};
            if (SUCCEEDED(hr) && g_FrameBridgeDepthEnabled.load())
            {
                Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
                Microsoft::WRL::ComPtr<ID3D11DepthStencilView> dsv;
                Microsoft::WRL::ComPtr<ID3D11Resource> resource;
                device->GetImmediateContext(&context);
                // The game can replace its context vtable; reassert the
                // documented ClearDepthStencilView slot at each Present.
                PatchComVtableEntry(context.Get(), 53, &HookBridgeClearDepth, g_RealBridgeClearDepth,
                    "ID3D11DeviceContext::ClearDepthStencilView (frame bridge)");
                if (g_FrameBridgeSceneColorEnabled.load()) PatchComVtableEntry(context.Get(), 12, &HookBridgeDrawIndexed,
                    g_RealBridgeDrawIndexed, "ID3D11DeviceContext::DrawIndexed (scene color)");
                context->OMGetRenderTargets(0, nullptr, &dsv);
                if (dsv) { dsv->GetResource(&resource); resource.As(&depth); }
                FrameBridge::ObserveViewportCamera(camera);
                // Present-bound depth is an observed candidate, not proof of a
                // main-world pass. Size/format checks and per-frame validity
                // are enforced by the producer; game resources stay untouched.
            }
            if (SUCCEEDED(hr)) hr = g_FrameBridge.Publish(color.Get(), depth.Get(), FrameBridge::DepthReduction::Minimum, &camera);
            g_BridgeIdentityOverlayParameters = false;
            if (FAILED(hr))
            {
                g_FrameBridgeEnabled.store(false, std::memory_order_release);
                g_FrameBridge.Stop();
                g_FrameBridgeSceneSwapChain.Reset();
                LogShimA(LogLevel::Warn, kComponent,
                    "[FrameBridge] capture disabled hr=0x%08lX (unsupported resource, resize or device loss); game presentation continues",
                    static_cast<unsigned long>(hr));
            }
            // color/device references die before the real Present/ResizeBuffers.
        }

        HRESULT STDMETHODCALLTYPE HookPresent(
            IDXGISwapChain* self,
            UINT syncInterval,
            UINT flags)
        {
            if (!g_RealPresent)
                return E_FAIL;

            if ((flags & DXGI_PRESENT_TEST) != 0 ||
                g_ShutdownRequested.load(std::memory_order_acquire))
            {
                return g_RealPresent(self, syncInterval, flags);
            }

            static thread_local bool s_InPresent = false;
            if (!s_InPresent)
            {
                s_InPresent = true;
                // The scene pass draws inside the frame from the render queue
                // listener; Present only readies the device resources for it
                // and opens the next frame. Without the listener, the
                // whole-frame pass runs here as before. The frame bridge can
                // keep this hook installed with FXAA off.
                if (g_FxaaEnabled.load(std::memory_order_acquire))
                {
                    if (EnsureSceneListener())
                    {
                        g_ScenePassDoneThisFrame = false;
                        if (PassAllowed())
                        {
                            std::lock_guard<std::mutex> lock(g_RuntimeMutex);
                            EnsureRuntimeFromSwapChain(self);
                        }
                    }
                    else
                    {
                        ApplyFxaa(self);
                    }
                }
                try { CaptureFrameBridge(self); }
                catch (...)
                {
                    g_FrameBridgeEnabled.store(false, std::memory_order_release);
                    std::lock_guard<std::mutex> bridgeLock(g_FrameBridgeMutex);
                    g_FrameBridge.Stop();
                    g_FrameBridgeSceneSwapChain.Reset();
                    LogShimA(LogLevel::Warn, kComponent,
                        "[FrameBridge] unexpected capture exception; capture disabled and original presentation retained");
                }
                s_InPresent = false;
            }

            return g_RealPresent(self, syncInterval, flags);
        }

        void AttachSwapChain(IDXGISwapChain* swapChain)
        {
            if (!swapChain)
                return;

            if (PatchComVtableEntry(
                    swapChain,
                    8,
                    &HookPresent,
                    g_RealPresent,
                    "IDXGISwapChain::Present"))
            {
                DXGI_SWAP_CHAIN_DESC desc = {};
                if (SUCCEEDED(swapChain->GetDesc(&desc)))
                {
                    LogShimA(
                        LogLevel::Info,
                        kComponent,
                        "[DX11 presentation] attached to swapchain=0x%p format=%s(%u) size=%ux%u buffers=%u FXAA=%u FrameBridge=%u; FXAA scene pass runs at the world/UI seam, whole-frame pass at Present only as fallback",
                        swapChain,
                        DxgiFormatName(desc.BufferDesc.Format),
                        static_cast<unsigned>(desc.BufferDesc.Format),
                        desc.BufferDesc.Width,
                        desc.BufferDesc.Height,
                        desc.BufferCount,
                        g_FxaaEnabled.load() ? 1u : 0u,
                        g_FrameBridgeEnabled.load() ? 1u : 0u);
                }
            }
        }

        void InstallFactoryHooks(IDXGIFactory* factory)
        {
            if (!factory)
                return;

            PatchComVtableEntry(
                factory,
                10,
                &HookFactoryCreateSwapChain,
                g_RealFactoryCreateSwapChain,
                "IDXGIFactory::CreateSwapChain");
        }

        void InstallFactoryFromDevice(ID3D11Device* device)
        {
            if (!device)
                return;

            IDXGIDevice* dxgiDevice = nullptr;
            if (FAILED(device->QueryInterface(
                    __uuidof(IDXGIDevice),
                    reinterpret_cast<void**>(&dxgiDevice))) ||
                !dxgiDevice)
            {
                return;
            }

            IDXGIAdapter* adapter = nullptr;
            if (SUCCEEDED(dxgiDevice->GetAdapter(&adapter)) && adapter)
            {
                IDXGIFactory* factory = nullptr;
                if (SUCCEEDED(adapter->GetParent(
                        __uuidof(IDXGIFactory),
                        reinterpret_cast<void**>(&factory))) &&
                    factory)
                {
                    InstallFactoryHooks(factory);
                    factory->Release();
                }
                adapter->Release();
            }
            dxgiDevice->Release();
        }

        void InstallDeviceHooks(ID3D11Device* device)
        {
            InstallFactoryFromDevice(device);
        }

        HRESULT STDMETHODCALLTYPE HookFactoryCreateSwapChain(
            IDXGIFactory* self,
            IUnknown* device,
            DXGI_SWAP_CHAIN_DESC* desc,
            IDXGISwapChain** swapChain)
        {
            if (!g_RealFactoryCreateSwapChain)
                return E_FAIL;

            const HRESULT hr = g_RealFactoryCreateSwapChain(self, device, desc, swapChain);
            if (SUCCEEDED(hr) && swapChain && *swapChain)
                AttachSwapChain(*swapChain);

            // Another OpenShim DXGI observer can legitimately re-write this
            // shared factory vtable while it is inside our predecessor chain.
            // Reassert our top-level wrapper before returning so later
            // swapchains remain covered; the saved predecessor is unchanged.
            InstallFactoryHooks(self);
            return hr;
        }

        HRESULT WINAPI HookD3D11CreateDevice(
            IDXGIAdapter* adapter,
            D3D_DRIVER_TYPE driverType,
            HMODULE software,
            UINT flags,
            const D3D_FEATURE_LEVEL* featureLevels,
            UINT featureLevelCount,
            UINT sdkVersion,
            ID3D11Device** device,
            D3D_FEATURE_LEVEL* featureLevel,
            ID3D11DeviceContext** immediateContext)
        {
            if (!g_RealD3D11CreateDevice)
                return E_FAIL;

            const HRESULT hr = g_RealD3D11CreateDevice(
                adapter,
                driverType,
                software,
                flags,
                featureLevels,
                featureLevelCount,
                sdkVersion,
                device,
                featureLevel,
                immediateContext);

            if (SUCCEEDED(hr) && device && *device)
                InstallDeviceHooks(*device);
            return hr;
        }

        HRESULT WINAPI HookD3D11CreateDeviceAndSwapChain(
            IDXGIAdapter* adapter,
            D3D_DRIVER_TYPE driverType,
            HMODULE software,
            UINT flags,
            const D3D_FEATURE_LEVEL* featureLevels,
            UINT featureLevelCount,
            UINT sdkVersion,
            const DXGI_SWAP_CHAIN_DESC* swapChainDesc,
            IDXGISwapChain** swapChain,
            ID3D11Device** device,
            D3D_FEATURE_LEVEL* featureLevel,
            ID3D11DeviceContext** immediateContext)
        {
            if (!g_RealD3D11CreateDeviceAndSwapChain)
                return E_FAIL;

            const HRESULT hr = g_RealD3D11CreateDeviceAndSwapChain(
                adapter,
                driverType,
                software,
                flags,
                featureLevels,
                featureLevelCount,
                sdkVersion,
                swapChainDesc,
                swapChain,
                device,
                featureLevel,
                immediateContext);

            if (SUCCEEDED(hr))
            {
                if (device && *device)
                    InstallDeviceHooks(*device);
                if (swapChain && *swapChain)
                    AttachSwapChain(*swapChain);
            }
            return hr;
        }

        bool PatchRendererImports(HMODULE renderer)
        {
            // Retrying the other import must not overwrite a later observer's
            // hook that already chains through our successfully installed one.
            static bool deviceInstalled = false;
            static bool deviceAndChainInstalled = false;
            unsigned installed = 0;
            unsigned faulted = 0;
            const auto install = [&](bool& complete, const char* name, void* hook, void** original) {
                const auto result = complete ? IatPatch::Result::Patched :
                    PatchIatFunction(renderer, "d3d11.dll", name, hook, original);
                complete = result == IatPatch::Result::Patched;
                installed += result == IatPatch::Result::Patched ? 1u : 0u;
                faulted += result == IatPatch::Result::Faulted ? 1u : 0u;
            };
            install(deviceInstalled,
                "D3D11CreateDevice",
                reinterpret_cast<void*>(&HookD3D11CreateDevice),
                reinterpret_cast<void**>(&g_RealD3D11CreateDevice));
            install(deviceAndChainInstalled,
                "D3D11CreateDeviceAndSwapChain",
                reinterpret_cast<void*>(&HookD3D11CreateDeviceAndSwapChain),
                reinterpret_cast<void**>(&g_RealD3D11CreateDeviceAndSwapChain));

            // The released renderer need not import both entry points. A fault
            // or no creation import at all is not a completed installation.
            if (faulted || !installed)
                return false;

            LogShimA(
                LogLevel::Info,
                kComponent,
                "[DX11 Enhanced FXAA] D3D11 creation hooks installed=%u; DX9 and default-off stock paths remain untouched",
                installed);
            return true;
        }

        unsigned __stdcall DiscoveryThreadProc(void*)
        {
            LogShimA(
                LogLevel::Info,
                kComponent,
                "[DX11 presentation] requested FXAA=%u FrameBridge=%u; waiting for RenderSystem_Direct3D11.dll (DX9 is never hooked)",
                g_FxaaEnabled.load() ? 1u : 0u, g_FrameBridgeEnabled.load() ? 1u : 0u);

            HMODULE readyRenderer = nullptr;
            DWORD loaderError = 0;
            for (unsigned attempt = 0;
                 attempt < kDiscoveryAttempts &&
                 !g_ShutdownRequested.load(std::memory_order_acquire);
                 ++attempt)
            {
                HMODULE renderer = GetModuleHandleW(L"RenderSystem_Direct3D11.dll");
                if (renderer)
                {
                    // Visibility in the module list is earlier than import
                    // snapping. Fail closed if the load cannot be completed;
                    // the successful wait also pins our patched module.
                    if (renderer != readyRenderer &&
                        IatPatch::WaitForModuleLoadToFinish(renderer, &loaderError))
                    {
                        readyRenderer = renderer;
                        LogShimA(LogLevel::Info, kComponent,
                            "[DX11 presentation] renderer load complete module=0x%p; installing requested presentation experiments",
                            renderer);
                    }
                    if (g_ShutdownRequested.load(std::memory_order_acquire))
                        break;
                    if (renderer == readyRenderer && PatchRendererImports(renderer))
                        return 0;
                }
                Sleep(kDiscoverySleepMs);
            }

            if (!g_ShutdownRequested.load(std::memory_order_acquire))
            {
                LogShimA(
                    readyRenderer ? LogLevel::Warn : LogLevel::Info,
                    kComponent,
                    "[DX11 presentation] creation hook discovery incomplete (readyRenderer=0x%p loaderError=%lu); renderer absent or imports not ready",
                    readyRenderer, loaderError);
            }
            return 0;
        }
    }

    bool Dx11EnhancedFxaaScenePassArmed()
    {
        // Registered on the SceneManager that is rendering now: after a world
        // change the old one can linger until the next Present re-arms.
        return PassAllowed() && g_RegisteredSceneManager && !g_SceneListenerFailed &&
               ReadSceneManagerGuarded() == g_RegisteredSceneManager;
    }

    void ReassertFrameBridgeDepthHook(ID3D11DeviceContext* context)
    {
        if (context && g_FrameBridgeEnabled.load() && g_FrameBridgeDepthEnabled.load() && !g_ShutdownRequested.load())
        {
            PatchComVtableEntry(context, 53, &HookBridgeClearDepth, g_RealBridgeClearDepth,
                "ID3D11DeviceContext::ClearDepthStencilView (frame bridge after OM bind)");
            if (g_FrameBridgeSceneColorEnabled.load()) PatchComVtableEntry(context, 12, &HookBridgeDrawIndexed,
                g_RealBridgeDrawIndexed, "ID3D11DeviceContext::DrawIndexed (scene color after OM bind)");
        }
    }

    void InitializeDx11EnhancedFxaa()
    {
        const bool fxaa = FxaaRequested();
        char bridgeValue[8]{};
        const DWORD bridgeLength = GetEnvironmentVariableA("OPENSHIM_FRAME_BRIDGE", bridgeValue, sizeof(bridgeValue));
        const bool bridge = bridgeLength == 1 && bridgeValue[0] == '1';
        char depthValue[8]{};
        const DWORD depthLength = GetEnvironmentVariableA("OPENSHIM_FRAME_BRIDGE_DEPTH", depthValue, sizeof(depthValue));
        g_FrameBridgeDepthEnabled.store(bridge && depthLength == 1 && depthValue[0] == '1');
        char sceneValue[8]{};
        const DWORD sceneLength = GetEnvironmentVariableA("OPENSHIM_FRAME_BRIDGE_SCENE_COLOR", sceneValue, sizeof(sceneValue));
        g_FrameBridgeSceneColorEnabled.store(g_FrameBridgeDepthEnabled.load() && sceneLength == 1 && sceneValue[0] == '1');
        char referenceValue[8]{};
        const DWORD referenceLength=GetEnvironmentVariableA("OPENSHIM_FRAME_BRIDGE_WORLD_EFFECTS_REFERENCE",referenceValue,sizeof(referenceValue));
        g_WorldEffectsReferenceEnabled.store(g_FrameBridgeSceneColorEnabled.load()&&referenceLength==1&&referenceValue[0]=='1');
        g_WorldEffectsReferenceSkipped.store(0);
        if(g_WorldEffectsReferenceEnabled.load()) LogShimA(LogLevel::Warn,kComponent,"[FrameBridge] world-effects reference requested: verified non-depth-writing Effect_fragment draws may be omitted; diagnostic only, opacity mask unavailable");
        if ((!fxaa && !bridge) || g_DiscoveryThread)
            return;

        g_FxaaEnabled.store(fxaa, std::memory_order_release);
        g_FrameBridgeEnabled.store(bridge, std::memory_order_release);
        g_PermanentFault.store(false, std::memory_order_release);
        g_ShutdownRequested.store(false, std::memory_order_release);
        g_DiscoveryThread = _beginthreadex(
            nullptr,
            0,
            DiscoveryThreadProc,
            nullptr,
            0,
            nullptr);

        if (!g_DiscoveryThread)
        {
            g_FxaaEnabled.store(false, std::memory_order_release);
            g_FrameBridgeEnabled.store(false, std::memory_order_release);
            LogShimA(
                LogLevel::Warn,
                kComponent,
                "[DX11 Enhanced FXAA] failed to start renderer discovery thread (err=%lu); feature disabled",
                GetLastError());
        }
    }

    void ShutdownDx11EnhancedFxaa()
    {
        g_FxaaEnabled.store(false, std::memory_order_release);
        g_FrameBridgeEnabled.store(false, std::memory_order_release);
        g_ShutdownRequested.store(true, std::memory_order_release);

        {
            std::lock_guard<std::mutex> bridgeLock(g_FrameBridgeMutex);
            g_FrameBridge.Stop();
            g_FrameBridgeSceneSwapChain.Reset();
            g_FrameBridgeOwner = nullptr;
        }

        if (g_DiscoveryThread)
        {
            WaitForSingleObject(reinterpret_cast<HANDLE>(g_DiscoveryThread), 1000);
            CloseHandle(reinterpret_cast<HANDLE>(g_DiscoveryThread));
            g_DiscoveryThread = 0;
        }

        std::lock_guard<std::mutex> lock(g_RuntimeMutex);
        g_Runtime.Reset();

        if (g_D3DCompilerModule)
        {
            FreeLibrary(g_D3DCompilerModule);
            g_D3DCompilerModule = nullptr;
            g_D3DCompile = nullptr;
        }
    }
}
