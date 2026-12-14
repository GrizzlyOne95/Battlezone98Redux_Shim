#include "dx11_colorspace_diagnostic.h"
#include "json_escape.h"
#include "com_vtable_patch.h"
#include "diagnostic_switch.h"
#include "game_log_path.h"
#include "iat_patch.h"
#include "shim_log.h"
#include "terrain_proxy.h"
#include "terrain_height_texture.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <process.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <limits>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

namespace BZROpenShim
{
    namespace
    {
        constexpr char kComponent[] = "dx11-colorspace";
        constexpr char kEnvironmentSwitch[] = "OPENSHIM_TRACE_DX11_COLORSPACE";
        constexpr char kIniSection[] = "Diagnostics";
        constexpr char kIniKey[] = "TraceDX11ColorSpace";
        constexpr char kTerrainEnvironmentSwitch[] = "OPENSHIM_TERRAIN_RENDER_PROBE";
        constexpr char kTerrainIniKey[] = "TerrainRenderProbe";
        constexpr char kTerrainMaxClustersIniKey[] = "TerrainRenderProbeMaxClusters";
        constexpr char kTerrainSelectedClusterIniKey[] = "TerrainRenderProbeCluster";
        constexpr char kTerrainDumpJsonIniKey[] = "TerrainRenderProbeDumpJson";
        constexpr unsigned kDiscoveryAttempts = 1200; // 30 seconds at 25 ms.
        constexpr DWORD kDiscoverySleepMs = 25;
        // Retries exist for the case where the loader wait could not be taken
        // and a patch still lands mid-load. Bounded, because giving up costs
        // only the optional diagnostics.
        constexpr unsigned kPatchRetryAttempts = 8;
        constexpr DWORD kPatchRetrySleepMs = 50;

        // The released renderer builds one 16x16-cell cluster from 289 tile
        // samples. Interior tiles contribute 6x6 vertices, while the outside
        // samples contribute clipped outside edges. This produces 9,409
        // vertices and 38,400 16-bit triangle-list indices. Requiring the
        // complete input-assembler signature keeps this observer away from
        // unrelated 16/4/4-stride geometry without relying on an executable
        // address.
        constexpr UINT kTerrainExpectedVertexCount = 9409;
        constexpr UINT kTerrainExpectedIndexCount = 38400;
        constexpr UINT kTerrainMaxSampleClusters = 16;
        constexpr UINT kTerrainMaxObservedClusters = 4096;
        constexpr UINT kTerrainShaderResourceSlots = 8;
        constexpr size_t kTerrainMaxBufferBytes = 4u * 1024u * 1024u;

        constexpr size_t kMaxTextureCreateLogs = 384;
        constexpr size_t kMaxSrvCreateLogs = 512;
        constexpr size_t kMaxSrvBindingLogs = 768;
        constexpr size_t kMaxRenderTargetLogs = 256;
        constexpr size_t kMaxViewportLogs = 32;

        // WKPDID_D3DDebugObjectName, kept local to avoid a dxguid.lib dependency.
        constexpr GUID kD3DDebugObjectName =
            { 0x429b8c22, 0x9188, 0x4b0c, { 0x87, 0x42, 0xac, 0xb0, 0xbf, 0x85, 0xc2, 0x00 } };

        std::atomic<bool> g_ShutdownRequested{ false };
        std::atomic<uintptr_t> g_BackbufferIdentity{ 0 };
        std::atomic<bool> g_ColorSpaceDiagnosticEnabled{ false };
        std::atomic<bool> g_TerrainProbeEnabled{ false };
        std::atomic<bool> g_HeightBindingRequested{ false };
        std::atomic<unsigned> g_TerrainCaptureCount{ 0 };
        uintptr_t g_DiscoveryThread = 0;

        std::mutex g_HookMutex;
        std::mutex g_LogSetMutex;
        std::mutex g_TerrainProbeMutex;

        struct TerrainProbeConfig
        {
            unsigned maxClusters = 1;
            int selectedCluster = -1;
            bool dumpJson = true;
        };

        TerrainProbeConfig g_TerrainProbeConfig;
        std::unordered_set<uintptr_t> g_TerrainObservedBuffers;
        unsigned g_TerrainNextOrdinal = 0;

        std::unordered_set<uint64_t> g_TextureCreateKeys;
        std::unordered_set<uint64_t> g_SrvCreateKeys;
        std::unordered_set<uint64_t> g_SrvBindingKeys;
        std::unordered_set<uint64_t> g_RenderTargetKeys;
        std::unordered_set<uint64_t> g_ViewportKeys;

        bool g_TextureCreateLimitLogged = false;
        bool g_SrvCreateLimitLogged = false;
        bool g_SrvBindingLimitLogged = false;
        bool g_RenderTargetLimitLogged = false;
        bool g_ViewportLimitLogged = false;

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

        using FnSwapChainResizeBuffers = HRESULT(STDMETHODCALLTYPE*)(
            IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);

        using FnSwapChainSetColorSpace1 = HRESULT(STDMETHODCALLTYPE*)(
            IDXGISwapChain3*, DXGI_COLOR_SPACE_TYPE);

        using FnDeviceCreateTexture2D = HRESULT(STDMETHODCALLTYPE*)(
            ID3D11Device*, const D3D11_TEXTURE2D_DESC*,
            const D3D11_SUBRESOURCE_DATA*, ID3D11Texture2D**);

        using FnDeviceCreateSRV = HRESULT(STDMETHODCALLTYPE*)(
            ID3D11Device*, ID3D11Resource*, const D3D11_SHADER_RESOURCE_VIEW_DESC*,
            ID3D11ShaderResourceView**);

        using FnDeviceCreateRTV = HRESULT(STDMETHODCALLTYPE*)(
            ID3D11Device*, ID3D11Resource*, const D3D11_RENDER_TARGET_VIEW_DESC*,
            ID3D11RenderTargetView**);

        using FnDeviceCreateDSV = HRESULT(STDMETHODCALLTYPE*)(
            ID3D11Device*, ID3D11Resource*, const D3D11_DEPTH_STENCIL_VIEW_DESC*,
            ID3D11DepthStencilView**);

        using FnDeviceCreateDeferredContext = HRESULT(STDMETHODCALLTYPE*)(
            ID3D11Device*, UINT, ID3D11DeviceContext**);

        using FnContextPSSetShaderResources = void(STDMETHODCALLTYPE*)(
            ID3D11DeviceContext*, UINT, UINT, ID3D11ShaderResourceView* const*);

        using FnContextOMSetRenderTargets = void(STDMETHODCALLTYPE*)(
            ID3D11DeviceContext*, UINT, ID3D11RenderTargetView* const*, ID3D11DepthStencilView*);

        using FnContextDrawIndexed = void(STDMETHODCALLTYPE*)(
            ID3D11DeviceContext*, UINT, UINT, INT);

        using FnContextIASetPrimitiveTopology = void(STDMETHODCALLTYPE*)(
            ID3D11DeviceContext*, D3D11_PRIMITIVE_TOPOLOGY);

        FnD3D11CreateDevice g_RealD3D11CreateDevice = nullptr;
        FnD3D11CreateDeviceAndSwapChain g_RealD3D11CreateDeviceAndSwapChain = nullptr;
        FnFactoryCreateSwapChain g_RealFactoryCreateSwapChain = nullptr;
        FnSwapChainResizeBuffers g_RealResizeBuffers = nullptr;
        FnSwapChainSetColorSpace1 g_RealSetColorSpace1 = nullptr;
        FnDeviceCreateTexture2D g_RealCreateTexture2D = nullptr;
        FnDeviceCreateSRV g_RealCreateSRV = nullptr;
        FnDeviceCreateRTV g_RealCreateRTV = nullptr;
        FnDeviceCreateDSV g_RealCreateDSV = nullptr;
        FnDeviceCreateDeferredContext g_RealCreateDeferredContext = nullptr;
        FnContextPSSetShaderResources g_RealPSSetShaderResources = nullptr;
        FnContextOMSetRenderTargets g_RealOMSetRenderTargets = nullptr;
        FnContextDrawIndexed g_RealDrawIndexed = nullptr;
        FnContextIASetPrimitiveTopology g_RealIASetPrimitiveTopology = nullptr;

        uint64_t MixKey(uint64_t seed, uint64_t value)
        {
            seed ^= value + 0x9e3779b97f4a7c15ull + (seed << 6) + (seed >> 2);
            return seed;
        }

        uint64_t PointerKey(const void* p)
        {
            return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(p));
        }

        uintptr_t ComIdentity(IUnknown* object)
        {
            if (!object)
                return 0;

            IUnknown* identity = nullptr;
            if (FAILED(object->QueryInterface(__uuidof(IUnknown), reinterpret_cast<void**>(&identity))) || !identity)
                return 0;

            const uintptr_t value = reinterpret_cast<uintptr_t>(identity);
            identity->Release();
            return value;
        }

        bool InsertBounded(
            std::unordered_set<uint64_t>& set,
            uint64_t key,
            size_t limit,
            bool& limitLogged,
            const char* label)
        {
            std::lock_guard<std::mutex> lock(g_LogSetMutex);
            if (set.find(key) != set.end())
                return false;

            if (set.size() >= limit)
            {
                if (!limitLogged)
                {
                    limitLogged = true;
                    LogShimA(
                        LogLevel::Warn,
                        kComponent,
                        "[DX11 ColorSpace] %s log limit reached (%u unique records); further records suppressed",
                        label,
                        static_cast<unsigned>(limit));
                }
                return false;
            }

            set.insert(key);
            return true;
        }

        bool DiagnosticRequested()
        {
            return BZROpenShim::DiagnosticSwitch::Requested(kEnvironmentSwitch, kIniSection, kIniKey);
        }

        bool TerrainProbeRequested()
        {
            return BZROpenShim::DiagnosticSwitch::Requested(kTerrainEnvironmentSwitch, kIniSection, kTerrainIniKey);
        }

        TerrainProbeConfig ReadTerrainProbeConfig()
        {
            TerrainProbeConfig config;
            const std::string iniPath = BZROpenShim::DiagnosticSwitch::OpenShimIniPath();

            const int requestedMax = GetPrivateProfileIntA(
                kIniSection,
                kTerrainMaxClustersIniKey,
                1,
                iniPath.c_str());
            config.maxClusters = static_cast<unsigned>(std::clamp(
                requestedMax,
                1,
                static_cast<int>(kTerrainMaxSampleClusters)));

            config.selectedCluster = GetPrivateProfileIntA(
                kIniSection,
                kTerrainSelectedClusterIniKey,
                -1,
                iniPath.c_str());
            if (config.selectedCluster < -1)
                config.selectedCluster = -1;

            config.dumpJson = GetPrivateProfileIntA(
                                  kIniSection,
                                  kTerrainDumpJsonIniKey,
                                  1,
                                  iniPath.c_str()) != 0;
            return config;
        }

        // Probe output goes to logs\ with the other diagnostics (it used to
        // land in the game root, beside openshim.ini).
        std::string GetProbeOutputDirectory()
        {
            const std::string probe = BZROpenShim::GetGameLogPath("terrain_probe.json");
            const size_t slash = probe.find_last_of("\\/");
            if (slash == std::string::npos)
                return {};
            return probe.substr(0, slash + 1);
        }

        const char* DxgiFormatName(DXGI_FORMAT format)
        {
            switch (format)
            {
            case DXGI_FORMAT_UNKNOWN: return "DXGI_FORMAT_UNKNOWN";
            case DXGI_FORMAT_R32G32B32A32_TYPELESS: return "DXGI_FORMAT_R32G32B32A32_TYPELESS";
            case DXGI_FORMAT_R32G32B32A32_FLOAT: return "DXGI_FORMAT_R32G32B32A32_FLOAT";
            case DXGI_FORMAT_R16G16B16A16_TYPELESS: return "DXGI_FORMAT_R16G16B16A16_TYPELESS";
            case DXGI_FORMAT_R16G16B16A16_FLOAT: return "DXGI_FORMAT_R16G16B16A16_FLOAT";
            case DXGI_FORMAT_R16G16B16A16_UNORM: return "DXGI_FORMAT_R16G16B16A16_UNORM";
            case DXGI_FORMAT_R32G32_TYPELESS: return "DXGI_FORMAT_R32G32_TYPELESS";
            case DXGI_FORMAT_R32G32_FLOAT: return "DXGI_FORMAT_R32G32_FLOAT";
            case DXGI_FORMAT_R10G10B10A2_TYPELESS: return "DXGI_FORMAT_R10G10B10A2_TYPELESS";
            case DXGI_FORMAT_R10G10B10A2_UNORM: return "DXGI_FORMAT_R10G10B10A2_UNORM";
            case DXGI_FORMAT_R11G11B10_FLOAT: return "DXGI_FORMAT_R11G11B10_FLOAT";
            case DXGI_FORMAT_R8G8B8A8_TYPELESS: return "DXGI_FORMAT_R8G8B8A8_TYPELESS";
            case DXGI_FORMAT_R8G8B8A8_UNORM: return "DXGI_FORMAT_R8G8B8A8_UNORM";
            case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return "DXGI_FORMAT_R8G8B8A8_UNORM_SRGB";
            case DXGI_FORMAT_R16G16_TYPELESS: return "DXGI_FORMAT_R16G16_TYPELESS";
            case DXGI_FORMAT_R16G16_FLOAT: return "DXGI_FORMAT_R16G16_FLOAT";
            case DXGI_FORMAT_R16G16_UNORM: return "DXGI_FORMAT_R16G16_UNORM";
            case DXGI_FORMAT_R32_TYPELESS: return "DXGI_FORMAT_R32_TYPELESS";
            case DXGI_FORMAT_D32_FLOAT: return "DXGI_FORMAT_D32_FLOAT";
            case DXGI_FORMAT_R32_FLOAT: return "DXGI_FORMAT_R32_FLOAT";
            case DXGI_FORMAT_R24G8_TYPELESS: return "DXGI_FORMAT_R24G8_TYPELESS";
            case DXGI_FORMAT_D24_UNORM_S8_UINT: return "DXGI_FORMAT_D24_UNORM_S8_UINT";
            case DXGI_FORMAT_R24_UNORM_X8_TYPELESS: return "DXGI_FORMAT_R24_UNORM_X8_TYPELESS";
            case DXGI_FORMAT_R8G8_TYPELESS: return "DXGI_FORMAT_R8G8_TYPELESS";
            case DXGI_FORMAT_R8G8_UNORM: return "DXGI_FORMAT_R8G8_UNORM";
            case DXGI_FORMAT_R16_TYPELESS: return "DXGI_FORMAT_R16_TYPELESS";
            case DXGI_FORMAT_R16_FLOAT: return "DXGI_FORMAT_R16_FLOAT";
            case DXGI_FORMAT_D16_UNORM: return "DXGI_FORMAT_D16_UNORM";
            case DXGI_FORMAT_R16_UNORM: return "DXGI_FORMAT_R16_UNORM";
            case DXGI_FORMAT_R8_TYPELESS: return "DXGI_FORMAT_R8_TYPELESS";
            case DXGI_FORMAT_R8_UNORM: return "DXGI_FORMAT_R8_UNORM";
            case DXGI_FORMAT_BC1_TYPELESS: return "DXGI_FORMAT_BC1_TYPELESS";
            case DXGI_FORMAT_BC1_UNORM: return "DXGI_FORMAT_BC1_UNORM";
            case DXGI_FORMAT_BC1_UNORM_SRGB: return "DXGI_FORMAT_BC1_UNORM_SRGB";
            case DXGI_FORMAT_BC2_TYPELESS: return "DXGI_FORMAT_BC2_TYPELESS";
            case DXGI_FORMAT_BC2_UNORM: return "DXGI_FORMAT_BC2_UNORM";
            case DXGI_FORMAT_BC2_UNORM_SRGB: return "DXGI_FORMAT_BC2_UNORM_SRGB";
            case DXGI_FORMAT_BC3_TYPELESS: return "DXGI_FORMAT_BC3_TYPELESS";
            case DXGI_FORMAT_BC3_UNORM: return "DXGI_FORMAT_BC3_UNORM";
            case DXGI_FORMAT_BC3_UNORM_SRGB: return "DXGI_FORMAT_BC3_UNORM_SRGB";
            case DXGI_FORMAT_BC4_TYPELESS: return "DXGI_FORMAT_BC4_TYPELESS";
            case DXGI_FORMAT_BC4_UNORM: return "DXGI_FORMAT_BC4_UNORM";
            case DXGI_FORMAT_BC5_TYPELESS: return "DXGI_FORMAT_BC5_TYPELESS";
            case DXGI_FORMAT_BC5_UNORM: return "DXGI_FORMAT_BC5_UNORM";
            case DXGI_FORMAT_B8G8R8A8_UNORM: return "DXGI_FORMAT_B8G8R8A8_UNORM";
            case DXGI_FORMAT_B8G8R8X8_UNORM: return "DXGI_FORMAT_B8G8R8X8_UNORM";
            case DXGI_FORMAT_B8G8R8A8_TYPELESS: return "DXGI_FORMAT_B8G8R8A8_TYPELESS";
            case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return "DXGI_FORMAT_B8G8R8A8_UNORM_SRGB";
            case DXGI_FORMAT_B8G8R8X8_TYPELESS: return "DXGI_FORMAT_B8G8R8X8_TYPELESS";
            case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: return "DXGI_FORMAT_B8G8R8X8_UNORM_SRGB";
            case DXGI_FORMAT_BC6H_TYPELESS: return "DXGI_FORMAT_BC6H_TYPELESS";
            case DXGI_FORMAT_BC6H_UF16: return "DXGI_FORMAT_BC6H_UF16";
            case DXGI_FORMAT_BC7_TYPELESS: return "DXGI_FORMAT_BC7_TYPELESS";
            case DXGI_FORMAT_BC7_UNORM: return "DXGI_FORMAT_BC7_UNORM";
            case DXGI_FORMAT_BC7_UNORM_SRGB: return "DXGI_FORMAT_BC7_UNORM_SRGB";
            default: return "DXGI_FORMAT_(other)";
            }
        }

        bool IsSrgbFormat(DXGI_FORMAT format)
        {
            switch (format)
            {
            case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            case DXGI_FORMAT_BC1_UNORM_SRGB:
            case DXGI_FORMAT_BC2_UNORM_SRGB:
            case DXGI_FORMAT_BC3_UNORM_SRGB:
            case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
            case DXGI_FORMAT_BC7_UNORM_SRGB:
                return true;
            default:
                return false;
            }
        }

        bool IsTypelessFormat(DXGI_FORMAT format)
        {
            switch (format)
            {
            case DXGI_FORMAT_R32G32B32A32_TYPELESS:
            case DXGI_FORMAT_R16G16B16A16_TYPELESS:
            case DXGI_FORMAT_R32G32_TYPELESS:
            case DXGI_FORMAT_R10G10B10A2_TYPELESS:
            case DXGI_FORMAT_R8G8B8A8_TYPELESS:
            case DXGI_FORMAT_R16G16_TYPELESS:
            case DXGI_FORMAT_R32_TYPELESS:
            case DXGI_FORMAT_R24G8_TYPELESS:
            case DXGI_FORMAT_R8G8_TYPELESS:
            case DXGI_FORMAT_R16_TYPELESS:
            case DXGI_FORMAT_R8_TYPELESS:
            case DXGI_FORMAT_BC1_TYPELESS:
            case DXGI_FORMAT_BC2_TYPELESS:
            case DXGI_FORMAT_BC3_TYPELESS:
            case DXGI_FORMAT_BC4_TYPELESS:
            case DXGI_FORMAT_BC5_TYPELESS:
            case DXGI_FORMAT_B8G8R8A8_TYPELESS:
            case DXGI_FORMAT_B8G8R8X8_TYPELESS:
            case DXGI_FORMAT_BC6H_TYPELESS:
            case DXGI_FORMAT_BC7_TYPELESS:
                return true;
            default:
                return false;
            }
        }

        bool IsFloatFormat(DXGI_FORMAT format)
        {
            switch (format)
            {
            case DXGI_FORMAT_R32G32B32A32_FLOAT:
            case DXGI_FORMAT_R16G16B16A16_FLOAT:
            case DXGI_FORMAT_R32G32_FLOAT:
            case DXGI_FORMAT_R11G11B10_FLOAT:
            case DXGI_FORMAT_R16G16_FLOAT:
            case DXGI_FORMAT_R32_FLOAT:
            case DXGI_FORMAT_R16_FLOAT:
            case DXGI_FORMAT_BC6H_UF16:
                return true;
            default:
                return false;
            }
        }

        const char* ColorSpaceName(DXGI_COLOR_SPACE_TYPE colorSpace)
        {
            switch (colorSpace)
            {
            case DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709:
                return "DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709";
            case DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709:
                return "DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709";
            case DXGI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P709:
                return "DXGI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P709";
            case DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020:
                return "DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020";
            default:
                return "DXGI_COLOR_SPACE_(other)";
            }
        }

        std::string GetDebugName(ID3D11DeviceChild* child)
        {
            if (!child)
                return {};

            UINT length = 0;
            if (FAILED(child->GetPrivateData(kD3DDebugObjectName, &length, nullptr)) ||
                length == 0 || length > 1024)
            {
                return {};
            }

            std::vector<char> buffer(length + 1, '\0');
            if (FAILED(child->GetPrivateData(kD3DDebugObjectName, &length, buffer.data())))
                return {};

            buffer.back() = '\0';
            return std::string(buffer.data());
        }

        struct TerrainTextureRecord
        {
            UINT slot = 0;
            std::string viewName;
            std::string resourceName;
            DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
            UINT width = 0;
            UINT height = 0;
        };

        bool ReadBufferSnapshot(
            ID3D11DeviceContext* context,
            ID3D11Buffer* source,
            std::vector<unsigned char>& bytes,
            D3D11_BUFFER_DESC& sourceDesc)
        {
            if (!context || !source)
                return false;

            source->GetDesc(&sourceDesc);
            if (sourceDesc.ByteWidth == 0 || sourceDesc.ByteWidth > kTerrainMaxBufferBytes)
                return false;

            ID3D11Device* device = nullptr;
            context->GetDevice(&device);
            if (!device)
                return false;

            D3D11_BUFFER_DESC stagingDesc = sourceDesc;
            stagingDesc.Usage = D3D11_USAGE_STAGING;
            stagingDesc.BindFlags = 0;
            stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            stagingDesc.MiscFlags = 0;
            stagingDesc.StructureByteStride = 0;

            ID3D11Buffer* staging = nullptr;
            const HRESULT createHr = device->CreateBuffer(&stagingDesc, nullptr, &staging);
            device->Release();
            if (FAILED(createHr) || !staging)
                return false;

            context->CopyResource(staging, source);

            D3D11_MAPPED_SUBRESOURCE mapped = {};
            const HRESULT mapHr = context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
            if (SUCCEEDED(mapHr) && mapped.pData)
            {
                const auto* begin = static_cast<const unsigned char*>(mapped.pData);
                bytes.assign(begin, begin + sourceDesc.ByteWidth);
                context->Unmap(staging, 0);
            }

            staging->Release();
            return SUCCEEDED(mapHr) && !bytes.empty();
        }

        template <typename T>
        bool ReadSnapshotValue(
            const std::vector<unsigned char>& bytes,
            size_t offset,
            T& value)
        {
            if (offset > bytes.size() || sizeof(T) > bytes.size() - offset)
                return false;
            std::memcpy(&value, bytes.data() + offset, sizeof(T));
            return true;
        }

        std::vector<TerrainTextureRecord> CaptureTerrainShaderResources(
            ID3D11DeviceContext* context)
        {
            std::vector<TerrainTextureRecord> records;
            std::array<ID3D11ShaderResourceView*, kTerrainShaderResourceSlots> views = {};
            context->PSGetShaderResources(
                0,
                static_cast<UINT>(views.size()),
                views.data());

            for (UINT slot = 0; slot < views.size(); ++slot)
            {
                ID3D11ShaderResourceView* view = views[slot];
                if (!view)
                    continue;

                TerrainTextureRecord record;
                record.slot = slot;
                record.viewName = GetDebugName(view);

                ID3D11Resource* resource = nullptr;
                view->GetResource(&resource);
                if (resource)
                {
                    record.resourceName = GetDebugName(resource);

                    ID3D11Texture2D* texture = nullptr;
                    if (SUCCEEDED(resource->QueryInterface(
                            __uuidof(ID3D11Texture2D),
                            reinterpret_cast<void**>(&texture))) &&
                        texture)
                    {
                        D3D11_TEXTURE2D_DESC desc = {};
                        texture->GetDesc(&desc);
                        record.format = desc.Format;
                        record.width = desc.Width;
                        record.height = desc.Height;
                        texture->Release();
                    }

                    resource->Release();
                }

                records.push_back(std::move(record));
                view->Release();
            }
            return records;
        }

        std::string TerrainProbeJsonPath(unsigned captureIndex)
        {
            std::ostringstream name;
            if (g_TerrainProbeConfig.selectedCluster >= 0 ||
                g_TerrainProbeConfig.maxClusters == 1)
            {
                name << "terrain_probe.json";
            }
            else
            {
                name << "terrain_probe_" << std::setw(3) << std::setfill('0')
                     << captureIndex << ".json";
            }
            return GetProbeOutputDirectory() + name.str();
        }

        bool WriteTerrainProbeJson(
            const std::string& path,
            unsigned clusterOrdinal,
            uintptr_t clusterIdentity,
            const std::array<std::vector<unsigned char>, 3>& vertexBytes,
            const std::vector<unsigned char>& indexBytes,
            const std::array<UINT, 3>& strides,
            const std::array<UINT, 3>& offsets,
            DXGI_FORMAT indexFormat,
            UINT indexBufferOffset,
            UINT indexCount,
            UINT startIndexLocation,
            INT baseVertexLocation,
            const std::vector<TerrainTextureRecord>& resources)
        {
            std::ofstream output(path, std::ios::binary | std::ios::trunc);
            if (!output)
                return false;

            output << std::setprecision(9);
            output << "{\n";
            output << "  \"schema\": \"bzr-openshim-terrain-probe-v1\",\n";
            output << "  \"captureBasis\": \"completed D3D11 input-assembler state; no engine address hook\",\n";
            output << "  \"clusterOrdinal\": " << clusterOrdinal << ",\n";
            output << "  \"clusterIdentity\": \"0x" << std::hex << clusterIdentity
                   << std::dec << "\",\n";
            output << "  \"worldPosition\": null,\n";
            output << "  \"materialName\": null,\n";
            output << "  \"logicalTileIds\": null,\n";
            output << "  \"orientationFlags\": null,\n";
            output << "  \"unavailableReason\": \"These CPU/OGRE identities are already compiled into buffers at the D3D11 observation boundary.\",\n";
            output << "  \"topology\": \"D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST\",\n";
            output << "  \"vertexCount\": " << kTerrainExpectedVertexCount << ",\n";
            output << "  \"indexCount\": " << indexCount << ",\n";
            output << "  \"expectedSubmission\": {\"startIndexLocation\": " << startIndexLocation
                   << ", \"baseVertexLocation\": " << baseVertexLocation << "},\n";
            output << "  \"layout\": [\n";
            output << "    {\"slot\":0,\"stride\":" << strides[0]
                   << ",\"offset\":" << offsets[0]
                   << ",\"fields\":[\"POSITION:R32G32B32_FLOAT@0\",\"COLOR0:R8G8B8A8_UNORM@12\"]},\n";
            output << "    {\"slot\":1,\"stride\":" << strides[1]
                   << ",\"offset\":" << offsets[1]
                   << ",\"fields\":[\"BLENDINDICES:R8G8B8A8_UINT@0 (atlasU,atlasV,normalX,normalZ)\"]},\n";
            output << "    {\"slot\":2,\"stride\":" << strides[2]
                   << ",\"offset\":" << offsets[2]
                   << ",\"fields\":[\"TEXCOORD1:R32_FLOAT@0 (height)\"]}\n";
            output << "  ],\n";
            output << "  \"atlasDecode\": \"finalUV=(blendIndices.xy+0.5)/160; exact tile/local UV requires the CPU AtlasRect and mix/orientation record\",\n";
            output << "  \"shaderResources\": [\n";
            for (size_t i = 0; i < resources.size(); ++i)
            {
                const TerrainTextureRecord& record = resources[i];
                output << "    {\"slot\":" << record.slot
                       << ",\"viewName\":\"" << EscapeJsonString(record.viewName)
                       << "\",\"resourceName\":\"" << EscapeJsonString(record.resourceName)
                       << "\",\"format\":\"" << DxgiFormatName(record.format)
                       << "\",\"width\":" << record.width
                       << ",\"height\":" << record.height << "}";
                output << (i + 1 == resources.size() ? "\n" : ",\n");
            }
            output << "  ],\n";
            output << "  \"vertices\": [\n";

            for (UINT vertex = 0; vertex < kTerrainExpectedVertexCount; ++vertex)
            {
                const size_t stream0 = static_cast<size_t>(offsets[0]) +
                    static_cast<size_t>(vertex) * strides[0];
                const size_t stream1 = static_cast<size_t>(offsets[1]) +
                    static_cast<size_t>(vertex) * strides[1];
                const size_t stream2 = static_cast<size_t>(offsets[2]) +
                    static_cast<size_t>(vertex) * strides[2];

                float x = 0.0f;
                float sourceY = 0.0f;
                float z = 0.0f;
                float height = 0.0f;
                ReadSnapshotValue(vertexBytes[0], stream0 + 0, x);
                ReadSnapshotValue(vertexBytes[0], stream0 + 4, sourceY);
                ReadSnapshotValue(vertexBytes[0], stream0 + 8, z);
                ReadSnapshotValue(vertexBytes[2], stream2, height);

                std::array<unsigned char, 4> color = {};
                std::array<unsigned char, 4> packed = {};
                if (stream0 + 16 <= vertexBytes[0].size())
                    std::memcpy(color.data(), vertexBytes[0].data() + stream0 + 12, 4);
                if (stream1 + 4 <= vertexBytes[1].size())
                    std::memcpy(packed.data(), vertexBytes[1].data() + stream1, 4);

                const float atlasU = (static_cast<float>(packed[0]) + 0.5f) / 160.0f;
                const float atlasV = (static_cast<float>(packed[1]) + 0.5f) / 160.0f;
                const float normalX = (static_cast<float>(packed[2]) - 127.0f) / 127.0f;
                const float normalZ = (static_cast<float>(packed[3]) - 127.0f) / 127.0f;
                const float normalY = std::sqrt((std::max)(
                    0.0f,
                    1.0f - normalX * normalX - normalZ * normalZ));

                output << "    {\"position\":[" << x << ',' << height << ',' << z
                       << "],\"sourcePositionY\":" << sourceY
                       << ",\"normal\":[" << normalX << ',' << normalY << ',' << normalZ
                       << "],\"finalAtlasUV\":[" << atlasU << ',' << atlasV
                       << "],\"color0Bytes\":["
                       << static_cast<unsigned>(color[0]) << ','
                       << static_cast<unsigned>(color[1]) << ','
                       << static_cast<unsigned>(color[2]) << ','
                       << static_cast<unsigned>(color[3])
                       << "],\"packedTerrainBytes\":["
                       << static_cast<unsigned>(packed[0]) << ','
                       << static_cast<unsigned>(packed[1]) << ','
                       << static_cast<unsigned>(packed[2]) << ','
                       << static_cast<unsigned>(packed[3]) << "]}";
                output << (vertex + 1 == kTerrainExpectedVertexCount ? "\n" : ",\n");
            }

            output << "  ],\n";
            output << "  \"indices\": [";
            const size_t indexSize = indexFormat == DXGI_FORMAT_R16_UINT ? 2u : 4u;
            const size_t firstIndexByte = static_cast<size_t>(indexBufferOffset) +
                static_cast<size_t>(startIndexLocation) * indexSize;
            for (UINT i = 0; i < indexCount; ++i)
            {
                uint32_t index = 0;
                const size_t byteOffset = firstIndexByte + static_cast<size_t>(i) * indexSize;
                if (indexSize == 2)
                {
                    uint16_t value = 0;
                    ReadSnapshotValue(indexBytes, byteOffset, value);
                    index = value;
                }
                else
                {
                    ReadSnapshotValue(indexBytes, byteOffset, index);
                }

                if ((i % 24) == 0)
                    output << "\n    ";
                output << index;
                if (i + 1 != indexCount)
                    output << ',';
            }
            output << "\n  ]\n";
            output << "}\n";
            return output.good();
        }

        std::string LowerCopy(std::string value)
        {
            std::transform(
                value.begin(), value.end(), value.begin(),
                [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return value;
        }

        const char* KnownResourceSemantic(const std::string& debugName)
        {
            const std::string lower = LowerCopy(debugName);

            // Matched on the unprefixed stem so both the shim-owned
            // openshim_ibl_* payload and any legacy cr_ibl_* copy classify the
            // same. CR binds these by their path inside the Enhanced payload,
            // so the debug name carries a directory prefix as well.
            if (lower.find("_ibl_neutral_irradiance") != std::string::npos)
                return "static irradiance cubemap (generated linear numeric data)";
            if (lower.find("_ibl_neutral_prefilter") != std::string::npos)
                return "static prefiltered environment cubemap (generated linear numeric data)";
            if (lower.find("_ibl_brdf_lut") != std::string::npos)
                return "BRDF LUT (linear data)";
            if (lower.find("flat_n") != std::string::npos)
                return "normal-map fallback (linear data)";

            return nullptr;
        }

        const char* CrPixelSlotHint(UINT slot, bool cube)
        {
            if (cube)
                return "CR Enhanced IBL cube candidate; exact irradiance/prefilter role is variant-dependent";

            switch (slot)
            {
            case 0: return "CR base + terrain diffuse/albedo slot (COLOR candidate)";
            case 1: return "CR base normal OR terrain detail slot (variant-dependent)";
            case 2: return "CR base specular OR terrain normal slot (variant-dependent)";
            case 3: return "CR base emissive OR terrain specular slot (variant-dependent)";
            case 4: return "CR terrain emissive OR base shadow/IBL slot (variant-dependent)";
            case 5: return "CR shadow/IBL slot (variant-dependent)";
            case 6: return "CR shadow/IBL slot (variant-dependent)";
            case 7: return "CR shadow/IBL slot (variant-dependent)";
            case 8: return "CR IBL slot in PSSM/terrain variants";
            case 9: return "CR IBL slot in PSSM variants";
            case 10: return "CR terrain PSSM BRDF-LUT slot";
            default: return "non-CR-core or auxiliary pixel-shader slot";
            }
        }

        bool GetTexture2DDesc(ID3D11Resource* resource, D3D11_TEXTURE2D_DESC& outDesc)
        {
            if (!resource)
                return false;

            ID3D11Texture2D* texture = nullptr;
            if (FAILED(resource->QueryInterface(
                    __uuidof(ID3D11Texture2D),
                    reinterpret_cast<void**>(&texture))) ||
                !texture)
            {
                return false;
            }

            texture->GetDesc(&outDesc);
            texture->Release();
            return true;
        }

        void LogTextureCreated(ID3D11Texture2D* texture, const D3D11_TEXTURE2D_DESC& desc)
        {
            const std::string debugName = GetDebugName(texture);
            const char* semantic = KnownResourceSemantic(debugName);
            const std::string semanticSuffix = semantic
                ? std::string(" semantic=\"") + semantic + "\""
                : std::string();

            LogShimA(
                LogLevel::Info,
                kComponent,
                "[DX11 ColorSpace] Texture2D create resource=0x%p name=%s size=%ux%u array=%u mips=%u format=%s(%u) srgb=%s typeless=%s bind=0x%08X misc=0x%08X%s",
                texture,
                debugName.empty() ? "<not-set>" : debugName.c_str(),
                desc.Width,
                desc.Height,
                desc.ArraySize,
                desc.MipLevels,
                DxgiFormatName(desc.Format),
                static_cast<unsigned>(desc.Format),
                IsSrgbFormat(desc.Format) ? "yes" : "no",
                IsTypelessFormat(desc.Format) ? "yes" : "no",
                desc.BindFlags,
                desc.MiscFlags,
                semanticSuffix.c_str());
        }

        void LogCurrentViewports(ID3D11DeviceContext* context, const char* trigger)
        {
            if (!context)
                return;

            UINT count = 0;
            context->RSGetViewports(&count, nullptr);
            if (count == 0 || count > D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE)
                return;

            std::vector<D3D11_VIEWPORT> viewports(count);
            UINT requested = count;
            context->RSGetViewports(&requested, viewports.data());

            for (UINT i = 0; i < requested; ++i)
            {
                const D3D11_VIEWPORT& vp = viewports[i];
                uint64_t key = 0x565057ull;
                const uint32_t* words = reinterpret_cast<const uint32_t*>(&vp);
                for (size_t word = 0; word < sizeof(D3D11_VIEWPORT) / sizeof(uint32_t); ++word)
                    key = MixKey(key, words[word]);

                if (!InsertBounded(
                        g_ViewportKeys,
                        key,
                        kMaxViewportLogs,
                        g_ViewportLimitLogged,
                        "viewport"))
                {
                    continue;
                }

                LogShimA(
                    LogLevel::Info,
                    kComponent,
                    "[DX11 ColorSpace] Active D3D11 viewport[%u] trigger=%s x=%.1f y=%.1f width=%.1f height=%.1f minDepth=%.3f maxDepth=%.3f",
                    i,
                    trigger,
                    vp.TopLeftX,
                    vp.TopLeftY,
                    vp.Width,
                    vp.Height,
                    vp.MinDepth,
                    vp.MaxDepth);
            }
        }

        void LogSrvRecord(UINT slot, ID3D11ShaderResourceView* srv, bool binding)
        {
            if (!srv)
                return;

            D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
            srv->GetDesc(&srvDesc);

            ID3D11Resource* resource = nullptr;
            srv->GetResource(&resource);
            if (!resource)
                return;

            D3D11_TEXTURE2D_DESC texDesc = {};
            const bool isTexture2D = GetTexture2DDesc(resource, texDesc);
            const bool cube =
                srvDesc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURECUBE ||
                srvDesc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURECUBEARRAY;

            uint64_t key = MixKey(PointerKey(srv), PointerKey(resource));
            key = MixKey(key, static_cast<uint64_t>(srvDesc.Format));
            if (binding)
                key = MixKey(key, 0xB1000000ull | slot);

            const bool shouldLog = binding
                ? InsertBounded(
                    g_SrvBindingKeys,
                    key,
                    kMaxSrvBindingLogs,
                    g_SrvBindingLimitLogged,
                    "SRV binding")
                : InsertBounded(
                    g_SrvCreateKeys,
                    key,
                    kMaxSrvCreateLogs,
                    g_SrvCreateLimitLogged,
                    "SRV creation");

            if (!shouldLog)
            {
                resource->Release();
                return;
            }

            const std::string srvName = GetDebugName(srv);
            const std::string resourceName = GetDebugName(resource);
            const char* knownSemantic = KnownResourceSemantic(
                !resourceName.empty() ? resourceName : srvName);

            const char* hint = knownSemantic
                ? knownSemantic
                : (binding
                    ? CrPixelSlotHint(slot, cube)
                    : "role unresolved until SRV is bound to a shader slot");

            if (isTexture2D)
            {
                LogShimA(
                    LogLevel::Info,
                    kComponent,
                    "[DX11 ColorSpace] %s%s srv=0x%p srvName=%s resource=0x%p resourceName=%s resourceFormat=%s(%u) srvFormat=%s(%u) resourceSRGB=%s srvSRGB=%s resourceTypeless=%s size=%ux%u array=%u mips=%u cube=%s hint=\"%s\"",
                    binding ? "PS bind " : "SRV create ",
                    binding ? (std::string("t") + std::to_string(slot)).c_str() : "",
                    srv,
                    srvName.empty() ? "<not-set>" : srvName.c_str(),
                    resource,
                    resourceName.empty() ? "<not-set>" : resourceName.c_str(),
                    DxgiFormatName(texDesc.Format),
                    static_cast<unsigned>(texDesc.Format),
                    DxgiFormatName(srvDesc.Format),
                    static_cast<unsigned>(srvDesc.Format),
                    IsSrgbFormat(texDesc.Format) ? "yes" : "no",
                    IsSrgbFormat(srvDesc.Format) ? "yes" : "no",
                    IsTypelessFormat(texDesc.Format) ? "yes" : "no",
                    texDesc.Width,
                    texDesc.Height,
                    texDesc.ArraySize,
                    texDesc.MipLevels,
                    cube ? "yes" : "no",
                    hint);
            }
            else
            {
                LogShimA(
                    LogLevel::Info,
                    kComponent,
                    "[DX11 ColorSpace] %s srv=0x%p resource=0x%p non-Texture2D srvFormat=%s(%u)",
                    binding ? "PS bind" : "SRV create",
                    srv,
                    resource,
                    DxgiFormatName(srvDesc.Format),
                    static_cast<unsigned>(srvDesc.Format));
            }

            resource->Release();
        }

        void LogRenderTargetView(ID3D11RenderTargetView* rtv, UINT slot, const char* trigger)
        {
            if (!rtv)
                return;

            D3D11_RENDER_TARGET_VIEW_DESC viewDesc = {};
            rtv->GetDesc(&viewDesc);

            ID3D11Resource* resource = nullptr;
            rtv->GetResource(&resource);
            if (!resource)
                return;

            D3D11_TEXTURE2D_DESC texDesc = {};
            if (!GetTexture2DDesc(resource, texDesc))
            {
                resource->Release();
                return;
            }

            uint64_t key = MixKey(PointerKey(resource), PointerKey(rtv));
            key = MixKey(key, static_cast<uint64_t>(viewDesc.Format));
            key = MixKey(key, slot);

            if (!InsertBounded(
                    g_RenderTargetKeys,
                    key,
                    kMaxRenderTargetLogs,
                    g_RenderTargetLimitLogged,
                    "render-target"))
            {
                resource->Release();
                return;
            }

            const bool backbuffer =
                ComIdentity(resource) == g_BackbufferIdentity.load(std::memory_order_acquire);

            const std::string rtvName = GetDebugName(rtv);
            const std::string resourceName = GetDebugName(resource);

            LogShimA(
                LogLevel::Info,
                kComponent,
                "[DX11 ColorSpace] RTV %s slot=%u rtv=0x%p rtvName=%s resource=0x%p resourceName=%s backbuffer=%s resourceFormat=%s(%u) rtvFormat=%s(%u) resourceSRGB=%s rtvSRGB=%s typeless=%s floatTarget=%s size=%ux%u samples=%u",
                trigger,
                slot,
                rtv,
                rtvName.empty() ? "<not-set>" : rtvName.c_str(),
                resource,
                resourceName.empty() ? "<not-set>" : resourceName.c_str(),
                backbuffer ? "yes" : "no",
                DxgiFormatName(texDesc.Format),
                static_cast<unsigned>(texDesc.Format),
                DxgiFormatName(viewDesc.Format),
                static_cast<unsigned>(viewDesc.Format),
                IsSrgbFormat(texDesc.Format) ? "yes" : "no",
                IsSrgbFormat(viewDesc.Format) ? "yes" : "no",
                IsTypelessFormat(texDesc.Format) ? "yes" : "no",
                (IsFloatFormat(texDesc.Format) || IsFloatFormat(viewDesc.Format)) ? "yes" : "no",
                texDesc.Width,
                texDesc.Height,
                texDesc.SampleDesc.Count);

            if (backbuffer)
            {
                LogShimA(
                    LogLevel::Info,
                    kComponent,
                    "[DX11 ColorSpace] Effective backbuffer write conversion: rtvSRGB=%s (Ogre RenderWindow mHwGamma is not read through guessed object offsets)",
                    IsSrgbFormat(viewDesc.Format) ? "yes" : "no");
            }

            resource->Release();
        }

        void LogDepthStencilView(ID3D11DepthStencilView* dsv, const char* trigger)
        {
            if (!dsv)
                return;

            D3D11_DEPTH_STENCIL_VIEW_DESC viewDesc = {};
            dsv->GetDesc(&viewDesc);

            ID3D11Resource* resource = nullptr;
            dsv->GetResource(&resource);
            if (!resource)
                return;

            D3D11_TEXTURE2D_DESC texDesc = {};
            if (GetTexture2DDesc(resource, texDesc))
            {
                uint64_t key = MixKey(PointerKey(resource), PointerKey(dsv));
                key = MixKey(key, 0xD5000000ull | static_cast<uint64_t>(viewDesc.Format));

                if (InsertBounded(
                        g_RenderTargetKeys,
                        key,
                        kMaxRenderTargetLogs,
                        g_RenderTargetLimitLogged,
                        "render-target"))
                {
                    LogShimA(
                        LogLevel::Info,
                        kComponent,
                        "[DX11 ColorSpace] DSV %s dsv=0x%p resource=0x%p resourceFormat=%s(%u) dsvFormat=%s(%u) typelessResource=%s size=%ux%u samples=%u DATA=yes",
                        trigger,
                        dsv,
                        resource,
                        DxgiFormatName(texDesc.Format),
                        static_cast<unsigned>(texDesc.Format),
                        DxgiFormatName(viewDesc.Format),
                        static_cast<unsigned>(viewDesc.Format),
                        IsTypelessFormat(texDesc.Format) ? "yes" : "no",
                        texDesc.Width,
                        texDesc.Height,
                        texDesc.SampleDesc.Count);
                }
            }

            resource->Release();
        }

        template <typename T>
        bool PatchComVtableEntry(void* object, size_t index, T hook, T& original, const char* label)
        {
            std::lock_guard<std::mutex> lock(g_HookMutex);
            const ComVtablePatch::Result result = ComVtablePatch::PatchEntry(
                object, index, hook, original, ComVtablePatch::OnForeignWrapper::Refuse);
            if (result == ComVtablePatch::Result::ForeignWrapper)
            {
                LogShimA(
                    LogLevel::Warn,
                    kComponent,
                    "[DX11 ColorSpace] %s vtable differs from already-hooked implementation; leaving it untouched",
                    label);
            }
            else if (result == ComVtablePatch::Result::Patched)
            {
                LogShimA(
                    LogLevel::Info,
                    kComponent,
                    "[DX11 ColorSpace] installed %s observer (vtable[%u])",
                    label,
                    static_cast<unsigned>(index));
            }
            return ComVtablePatch::Succeeded(result);
        }

        unsigned InstallContextHooks(ID3D11DeviceContext* context);
        void InstallDeviceHooks(ID3D11Device* device);
        void InstallFactoryHooks(IDXGIFactory* factory);
        void CaptureSwapChain(IDXGISwapChain* swapChain, const char* source);

        void ObserveTerrainState(
            ID3D11DeviceContext* context,
            UINT indexCount,
            UINT startIndexLocation,
            INT baseVertexLocation)
        {
            if (!g_TerrainProbeEnabled.load(std::memory_order_acquire))
                return;

            // The snapshot below copies to a staging buffer and maps it for
            // read. On a deferred context the copy would be recorded into the
            // game's command list and the read map would fail, so the probe
            // stays read-only by observing immediate contexts only.
            if (!context || context->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED)
                return;

            const unsigned captureLimit = g_TerrainProbeConfig.selectedCluster >= 0
                ? 1u
                : g_TerrainProbeConfig.maxClusters;
            if (g_TerrainCaptureCount.load(std::memory_order_acquire) >= captureLimit)
                return;
            if (indexCount != kTerrainExpectedIndexCount ||
                startIndexLocation != 0 ||
                baseVertexLocation != 0)
            {
                return;
            }

            D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
            context->IAGetPrimitiveTopology(&topology);
            if (topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST)
                return;

            std::array<ID3D11Buffer*, 3> vertexBuffers = {};
            std::array<UINT, 3> strides = {};
            std::array<UINT, 3> offsets = {};
            context->IAGetVertexBuffers(
                0,
                static_cast<UINT>(vertexBuffers.size()),
                vertexBuffers.data(),
                strides.data(),
                offsets.data());

            ID3D11Buffer* indexBuffer = nullptr;
            DXGI_FORMAT indexFormat = DXGI_FORMAT_UNKNOWN;
            UINT indexBufferOffset = 0;
            context->IAGetIndexBuffer(&indexBuffer, &indexFormat, &indexBufferOffset);

            const auto releaseBuffers = [&]()
            {
                for (ID3D11Buffer* buffer : vertexBuffers)
                {
                    if (buffer)
                        buffer->Release();
                }
                if (indexBuffer)
                    indexBuffer->Release();
            };

            if (!vertexBuffers[0] || !vertexBuffers[1] || !vertexBuffers[2] ||
                !indexBuffer ||
                strides[0] != 16 || strides[1] != 4 || strides[2] != 4 ||
                offsets[0] != 0 || offsets[1] != 0 || offsets[2] != 0 ||
                (indexFormat != DXGI_FORMAT_R16_UINT &&
                 indexFormat != DXGI_FORMAT_R32_UINT))
            {
                releaseBuffers();
                return;
            }

            std::array<D3D11_BUFFER_DESC, 3> vertexDescs = {};
            for (size_t slot = 0; slot < vertexBuffers.size(); ++slot)
            {
                vertexBuffers[slot]->GetDesc(&vertexDescs[slot]);
                const size_t needed = static_cast<size_t>(offsets[slot]) +
                    static_cast<size_t>(kTerrainExpectedVertexCount) * strides[slot];
                if (needed > vertexDescs[slot].ByteWidth)
                {
                    releaseBuffers();
                    return;
                }
            }

            D3D11_BUFFER_DESC indexDesc = {};
            indexBuffer->GetDesc(&indexDesc);
            const size_t indexSize = indexFormat == DXGI_FORMAT_R16_UINT ? 2u : 4u;
            const size_t neededIndexBytes = static_cast<size_t>(indexBufferOffset) +
                static_cast<size_t>(indexCount) * indexSize;
            if (neededIndexBytes > indexDesc.ByteWidth)
            {
                releaseBuffers();
                return;
            }

            const uintptr_t clusterIdentity = ComIdentity(vertexBuffers[1]);
            unsigned clusterOrdinal = 0;
            unsigned captureIndex = 0;
            {
                std::lock_guard<std::mutex> lock(g_TerrainProbeMutex);
                if (g_TerrainObservedBuffers.find(clusterIdentity) !=
                    g_TerrainObservedBuffers.end())
                {
                    releaseBuffers();
                    return;
                }
                if (g_TerrainObservedBuffers.size() >= kTerrainMaxObservedClusters)
                {
                    g_TerrainProbeEnabled.store(false, std::memory_order_release);
                    LogShimA(
                        LogLevel::Warn,
                        kComponent,
                        "[TERRAIN-PROBE] distinct-cluster safety limit reached; observer disabled");
                    releaseBuffers();
                    return;
                }

                g_TerrainObservedBuffers.insert(clusterIdentity);
                clusterOrdinal = g_TerrainNextOrdinal++;
                if (g_TerrainProbeConfig.selectedCluster >= 0 &&
                    clusterOrdinal != static_cast<unsigned>(g_TerrainProbeConfig.selectedCluster))
                {
                    releaseBuffers();
                    return;
                }

                captureIndex = g_TerrainCaptureCount.load(std::memory_order_relaxed);
                if (captureIndex >= captureLimit)
                {
                    releaseBuffers();
                    return;
                }
                g_TerrainCaptureCount.store(captureIndex + 1, std::memory_order_release);
            }

            std::array<std::vector<unsigned char>, 3> vertexBytes;
            std::vector<unsigned char> indexBytes;
            bool snapshotsOk = true;
            for (size_t slot = 0; slot < vertexBuffers.size(); ++slot)
            {
                D3D11_BUFFER_DESC capturedDesc = {};
                snapshotsOk = ReadBufferSnapshot(
                                  context,
                                  vertexBuffers[slot],
                                  vertexBytes[slot],
                                  capturedDesc) && snapshotsOk;
            }
            D3D11_BUFFER_DESC capturedIndexDesc = {};
            snapshotsOk = ReadBufferSnapshot(
                              context,
                              indexBuffer,
                              indexBytes,
                              capturedIndexDesc) && snapshotsOk;

            const std::vector<TerrainTextureRecord> resources =
                CaptureTerrainShaderResources(context);

            releaseBuffers();

            if (!snapshotsOk)
            {
                LogShimA(
                    LogLevel::Warn,
                    kComponent,
                    "[TERRAIN-PROBE] clusterOrdinal=%u identity=0x%p matched terrain draw but a read-only staging snapshot failed",
                    clusterOrdinal,
                    reinterpret_cast<void*>(clusterIdentity));
                return;
            }

            float minHeight = (std::numeric_limits<float>::max)();
            float maxHeight = -(std::numeric_limits<float>::max)();
            float minU = (std::numeric_limits<float>::max)();
            float minV = (std::numeric_limits<float>::max)();
            float maxU = -(std::numeric_limits<float>::max)();
            float maxV = -(std::numeric_limits<float>::max)();
            unsigned minAlpha = 255;
            unsigned maxAlpha = 0;
            for (UINT vertex = 0; vertex < kTerrainExpectedVertexCount; ++vertex)
            {
                float height = 0.0f;
                ReadSnapshotValue(
                    vertexBytes[2],
                    static_cast<size_t>(vertex) * strides[2],
                    height);
                minHeight = (std::min)(minHeight, height);
                maxHeight = (std::max)(maxHeight, height);

                const size_t packedOffset = static_cast<size_t>(vertex) * strides[1];
                const float u = (static_cast<float>(vertexBytes[1][packedOffset]) + 0.5f) / 160.0f;
                const float v = (static_cast<float>(vertexBytes[1][packedOffset + 1]) + 0.5f) / 160.0f;
                minU = (std::min)(minU, u);
                minV = (std::min)(minV, v);
                maxU = (std::max)(maxU, u);
                maxV = (std::max)(maxV, v);

                const unsigned alpha = vertexBytes[0][
                    static_cast<size_t>(vertex) * strides[0] + 15];
                minAlpha = (std::min)(minAlpha, alpha);
                maxAlpha = (std::max)(maxAlpha, alpha);
            }

            LogShimA(
                LogLevel::Info,
                kComponent,
                "[TERRAIN-PROBE] clusterOrdinal=%u identity=0x%p vertexCount=%u indexCount=%u topology=triangle-list strides=16/4/4 worldPosition=<unavailable-at-D3D-boundary> material=<unavailable-at-D3D-boundary>",
                clusterOrdinal,
                reinterpret_cast<void*>(clusterIdentity),
                kTerrainExpectedVertexCount,
                indexCount);
            LogShimA(
                LogLevel::Info,
                kComponent,
                "[TERRAIN-PROBE] clusterOrdinal=%u height=[%.3f,%.3f] finalAtlasUV=[%.6f,%.6f]-[%.6f,%.6f] COLOR0.rgb=static-white COLOR0.alpha=[%u,%u]",
                clusterOrdinal,
                minHeight,
                maxHeight,
                minU,
                minV,
                maxU,
                maxV,
                minAlpha,
                maxAlpha);

            for (const TerrainTextureRecord& resource : resources)
            {
                LogShimA(
                    LogLevel::Info,
                    kComponent,
                    "[TERRAIN-PROBE] clusterOrdinal=%u psResourceSlot=%u viewName=\"%s\" resourceName=\"%s\" format=%s size=%ux%u",
                    clusterOrdinal,
                    resource.slot,
                    resource.viewName.c_str(),
                    resource.resourceName.c_str(),
                    DxgiFormatName(resource.format),
                    resource.width,
                    resource.height);
            }

            if (g_TerrainProbeConfig.dumpJson)
            {
                const std::string path = TerrainProbeJsonPath(captureIndex);
                const bool wrote = WriteTerrainProbeJson(
                    path,
                    clusterOrdinal,
                    clusterIdentity,
                    vertexBytes,
                    indexBytes,
                    strides,
                    offsets,
                    indexFormat,
                    indexBufferOffset,
                    indexCount,
                    startIndexLocation,
                    baseVertexLocation,
                    resources);
                LogShimA(
                    wrote ? LogLevel::Info : LogLevel::Warn,
                    kComponent,
                    "[TERRAIN-PROBE] clusterOrdinal=%u json=%s path=\"%s\"",
                    clusterOrdinal,
                    wrote ? "written" : "write-failed",
                    path.c_str());
            }
        }

        // The vtable hooks run inside the game's own D3D and DXGI calls. The
        // observations they add allocate (bounded key sets, log formatting,
        // context hook tables); an allocation failure there must not leave a
        // COM method as a C++ exception, so every observation runs behind
        // this barrier and the real call's result is returned as it came.
        void NoteObservationThrew(const char* which)
        {
            static std::atomic<uint32_t> s_count{0};
            if (s_count.fetch_add(1, std::memory_order_relaxed) == 0)
            {
                LogShimA(LogLevel::Warn,
                         kComponent,
                         "[DX11 ColorSpace] %s observation threw a C++ exception; dropped, later "
                         "occurrences are counted silently",
                         which);
            }
        }

        HRESULT STDMETHODCALLTYPE HookCreateTexture2D(
            ID3D11Device* self,
            const D3D11_TEXTURE2D_DESC* desc,
            const D3D11_SUBRESOURCE_DATA* initialData,
            ID3D11Texture2D** texture)
        {
            const HRESULT hr = g_RealCreateTexture2D(self, desc, initialData, texture);

            try
            {
                if (SUCCEEDED(hr) && texture && *texture && desc)
                {
                    uint64_t key = MixKey(
                        PointerKey(*texture),
                        static_cast<uint64_t>(desc->Format));

                    if (InsertBounded(
                            g_TextureCreateKeys,
                            key,
                            kMaxTextureCreateLogs,
                            g_TextureCreateLimitLogged,
                            "Texture2D creation"))
                    {
                        LogTextureCreated(*texture, *desc);
                    }
                }
            }
            catch (...)
            {
                NoteObservationThrew("CreateTexture2D");
            }

            return hr;
        }

        HRESULT STDMETHODCALLTYPE HookCreateSRV(
            ID3D11Device* self,
            ID3D11Resource* resource,
            const D3D11_SHADER_RESOURCE_VIEW_DESC* desc,
            ID3D11ShaderResourceView** srv)
        {
            const HRESULT hr = g_RealCreateSRV(self, resource, desc, srv);
            try
            {
                if (SUCCEEDED(hr) && srv && *srv)
                    LogSrvRecord(0, *srv, false);
            }
            catch (...)
            {
                NoteObservationThrew("CreateShaderResourceView");
            }
            return hr;
        }

        HRESULT STDMETHODCALLTYPE HookCreateRTV(
            ID3D11Device* self,
            ID3D11Resource* resource,
            const D3D11_RENDER_TARGET_VIEW_DESC* desc,
            ID3D11RenderTargetView** rtv)
        {
            const HRESULT hr = g_RealCreateRTV(self, resource, desc, rtv);
            try
            {
                if (SUCCEEDED(hr) && rtv && *rtv)
                    LogRenderTargetView(*rtv, 0, "create");
            }
            catch (...)
            {
                NoteObservationThrew("CreateRenderTargetView");
            }
            return hr;
        }

        HRESULT STDMETHODCALLTYPE HookCreateDSV(
            ID3D11Device* self,
            ID3D11Resource* resource,
            const D3D11_DEPTH_STENCIL_VIEW_DESC* desc,
            ID3D11DepthStencilView** dsv)
        {
            const HRESULT hr = g_RealCreateDSV(self, resource, desc, dsv);
            try
            {
                if (SUCCEEDED(hr) && dsv && *dsv)
                    LogDepthStencilView(*dsv, "create");
            }
            catch (...)
            {
                NoteObservationThrew("CreateDepthStencilView");
            }
            return hr;
        }

        HRESULT STDMETHODCALLTYPE HookCreateDeferredContext(
            ID3D11Device* self,
            UINT contextFlags,
            ID3D11DeviceContext** deferredContext)
        {
            const HRESULT hr = g_RealCreateDeferredContext(
                self,
                contextFlags,
                deferredContext);
            try
            {
                if (SUCCEEDED(hr) && deferredContext && *deferredContext)
                {
                    // A deferred context is usually a different class with its
                    // own vtable, so the observers normally refuse it; say so
                    // rather than claiming they attached.
                    const unsigned attached = InstallContextHooks(*deferredContext);
                    LogShimA(
                        LogLevel::Info,
                        kComponent,
                        "[TERRAIN-PROBE] deferred context=0x%p flags=0x%X observers attached=%u",
                        *deferredContext,
                        contextFlags,
                        attached);
                }
            }
            catch (...)
            {
                NoteObservationThrew("CreateDeferredContext");
            }
            return hr;
        }

        void STDMETHODCALLTYPE HookPSSetShaderResources(
            ID3D11DeviceContext* self,
            UINT startSlot,
            UINT numViews,
            ID3D11ShaderResourceView* const* views)
        {
            g_RealPSSetShaderResources(self, startSlot, numViews, views);

            if (!views)
                return;

            try
            {
                for (UINT i = 0; i < numViews; ++i)
                    LogSrvRecord(startSlot + i, views[i], true);
            }
            catch (...)
            {
                NoteObservationThrew("PSSetShaderResources");
            }
        }

        // Owned terrain height binding seam: Ogre's own D3D11RenderSystem
        // program binds. Not the context's DSSetShader slot: d3d11.dll
        // rewrites the immediate context's in-object dispatch table after the
        // first frames, which silently dropped that vtable hook (no binds in a
        // whole mission). Ogre's vtable points at incremental-link jump thunks,
        // so swapping the thunk catches every call and nothing rewrites it.
        using FnOgreBindGpuProgram = void(__thiscall*)(void* renderSystem, void* program);
        using FnOgreUnbindGpuProgram = void(__thiscall*)(void* renderSystem, int type);
        using FnOgreRsGetDevice = void*(__thiscall*)(void* renderSystem);
        using FnOgreDeviceGetContext = ID3D11DeviceContext*(__thiscall*)(void* device);
        using FnOgreGetDomainShader = ID3D11DomainShader*(__thiscall*)(void* program);
        FnOgreBindGpuProgram g_RealOgreBindGpuProgram = nullptr;
        FnOgreUnbindGpuProgram g_RealOgreUnbindGpuProgram = nullptr;
        bool g_OgreBindHooksInstalled = false;
        FnOgreRsGetDevice g_OgreRsGetDevice = nullptr;
        FnOgreDeviceGetContext g_OgreDeviceGetContext = nullptr;
        FnOgreGetDomainShader g_OgreGetDomainShader = nullptr;
        std::mutex g_OgreBindHookMutex;
        constexpr int kOgreDomainProgramType = 3; // Ogre 1.10 GPT_DOMAIN_PROGRAM

        ID3D11DeviceContext* OgreImmediateContext(void* renderSystem)
        {
            void* device = renderSystem ? g_OgreRsGetDevice(renderSystem) : nullptr;
            return device ? g_OgreDeviceGetContext(device) : nullptr;
        }

        void __fastcall HookOgreBindGpuProgram(void* self, void*, void* program)
        {
            g_RealOgreBindGpuProgram(self, program);
            try
            {
                // D3D11RenderSystem binds only D3D11HLSLProgram; the domain
                // shader is null for every other program type.
                ID3D11DomainShader* shader = program ? g_OgreGetDomainShader(program) : nullptr;
                if (shader) TerrainHeightDomainChanged(OgreImmediateContext(self), shader);
            }
            catch (...) { NoteObservationThrew("Ogre bindGpuProgram height binding"); }
        }

        void __fastcall HookOgreUnbindGpuProgram(void* self, void*, int type)
        {
            g_RealOgreUnbindGpuProgram(self, type);
            if (type != kOgreDomainProgramType) return;
            try { TerrainHeightDomainChanged(OgreImmediateContext(self), nullptr); }
            catch (...) { NoteObservationThrew("Ogre unbindGpuProgram height binding"); }
        }

        struct OgreThunk { const char* exportName; const uint8_t* prologue; void* hook; void** real; uint8_t* thunk; uint8_t bytes[5]; };

        // One locked 8-byte exchange, as in the D3D11 buffer restore: no
        // thread needs suspending, and a mismatch leaves the thunk alone.
        bool SwapOgreThunk(uint8_t* address, const uint8_t* from, const uint8_t* to)
        {
            if ((reinterpret_cast<uintptr_t>(address) & 63u) > 56u) return false;
            DWORD oldProtect = 0;
            if (!VirtualProtect(address, 8, PAGE_EXECUTE_READWRITE, &oldProtect)) return false;
            LONG64 current = 0;
            std::memcpy(&current, address, sizeof(current));
            bool swapped = false;
            if (std::memcmp(&current, from, 5) == 0)
            {
                LONG64 replacement = current;
                std::memcpy(&replacement, to, 5);
                swapped = InterlockedCompareExchange64(reinterpret_cast<volatile LONG64*>(address), replacement, current) == current;
            }
            DWORD ignored = 0;
            VirtualProtect(address, 8, oldProtect, &ignored);
            FlushInstructionCache(GetCurrentProcess(), address, 8);
            return swapped;
        }

        bool InstallOgreProgramBindHooks()
        {
            std::lock_guard<std::mutex> lock(g_OgreBindHookMutex);
            if (g_OgreBindHooksInstalled) return true;
            const HMODULE renderer = GetModuleHandleW(L"RenderSystem_Direct3D11.dll");
            if (!renderer) return false;
            g_OgreRsGetDevice = reinterpret_cast<FnOgreRsGetDevice>(GetProcAddress(renderer, "?_getDevice@D3D11RenderSystem@Ogre@@QAEAAVD3D11Device@2@XZ"));
            g_OgreDeviceGetContext = reinterpret_cast<FnOgreDeviceGetContext>(GetProcAddress(renderer, "?GetImmediateContext@D3D11Device@Ogre@@QAEPAUID3D11DeviceContext@@XZ"));
            g_OgreGetDomainShader = reinterpret_cast<FnOgreGetDomainShader>(GetProcAddress(renderer, "?getDomainShader@D3D11HLSLProgram@Ogre@@QBEPAUID3D11DomainShader@@XZ"));
            // Retail GOG/Steam RenderSystem_Direct3D11.dll (SHA-256 78A1D8E1...0AAE0):
            // bind: push ebp; mov ebp,esp; push -1. unbind: push ebp; mov ebp,esp; push esi; push edi.
            static const uint8_t kBindPrologue[5] = {0x55, 0x8B, 0xEC, 0x6A, 0xFF};
            static const uint8_t kUnbindPrologue[5] = {0x55, 0x8B, 0xEC, 0x56, 0x57};
            void* realBind = nullptr;
            void* realUnbind = nullptr;
            OgreThunk sites[] = {
                {"?bindGpuProgram@D3D11RenderSystem@Ogre@@UAEXPAVGpuProgram@2@@Z", kBindPrologue,
                 reinterpret_cast<void*>(&HookOgreBindGpuProgram), &realBind, nullptr, {}},
                {"?unbindGpuProgram@D3D11RenderSystem@Ogre@@UAEXW4GpuProgramType@2@@Z", kUnbindPrologue,
                 reinterpret_cast<void*>(&HookOgreUnbindGpuProgram), &realUnbind, nullptr, {}},
            };
            if (!g_OgreRsGetDevice || !g_OgreDeviceGetContext || !g_OgreGetDomainShader) return false;
            for (OgreThunk& site : sites)
            {
                site.thunk = reinterpret_cast<uint8_t*>(GetProcAddress(renderer, site.exportName));
                if (!site.thunk || site.thunk[0] != 0xE9) return false;
                std::memcpy(site.bytes, site.thunk, 5);
                int32_t rel = 0; std::memcpy(&rel, site.thunk + 1, sizeof(rel));
                auto* body = site.thunk + 5 + rel;
                if (std::memcmp(body, site.prologue, 5) != 0) return false;
                *site.real = body;
            }
            g_RealOgreBindGpuProgram = reinterpret_cast<FnOgreBindGpuProgram>(realBind);
            g_RealOgreUnbindGpuProgram = reinterpret_cast<FnOgreUnbindGpuProgram>(realUnbind);
            size_t written = 0;
            uint8_t jumps[2][5]{};
            for (; written < 2; ++written)
            {
                OgreThunk& site = sites[written];
                const int32_t rel = static_cast<int32_t>(reinterpret_cast<intptr_t>(site.hook) - reinterpret_cast<intptr_t>(site.thunk + 5));
                jumps[written][0] = 0xE9; std::memcpy(jumps[written] + 1, &rel, sizeof(rel));
                if (!SwapOgreThunk(site.thunk, site.bytes, jumps[written])) break;
            }
            if (written != 2)
            {
                for (size_t i = 0; i < written; ++i) SwapOgreThunk(sites[i].thunk, jumps[i], sites[i].bytes);
                // The real pointers stay set: a render thread may already be
                // inside a hook, and a failed rollback still jumps there.
                return false;
            }
            g_OgreBindHooksInstalled = true;
            return true;
        }

        void STDMETHODCALLTYPE HookOMSetRenderTargets(
            ID3D11DeviceContext* self,
            UINT numViews,
            ID3D11RenderTargetView* const* views,
            ID3D11DepthStencilView* dsv)
        {
            g_RealOMSetRenderTargets(self, numViews, views, dsv);

            try
            {
                if (views)
                {
                    for (UINT i = 0; i < numViews; ++i)
                        LogRenderTargetView(views[i], i, "bind");
                }

                LogDepthStencilView(dsv, "bind");
                LogCurrentViewports(self, "OMSetRenderTargets");
            }
            catch (...)
            {
                NoteObservationThrew("OMSetRenderTargets");
            }
        }

        #include "terrain_tessellation_statistics.inl"

        void STDMETHODCALLTYPE HookDrawIndexed(
            ID3D11DeviceContext* self,
            UINT indexCount,
            UINT startIndexLocation,
            INT baseVertexLocation)
        {
            try
            {
                ObserveTerrainState(
                    self,
                    indexCount,
                    startIndexLocation,
                    baseVertexLocation);
            }
            catch (...)
            {
                NoteObservationThrew("DrawIndexed");
            }
            g_RealDrawIndexed(
                self,
                indexCount,
                startIndexLocation,
                baseVertexLocation);
        }

        void STDMETHODCALLTYPE HookIASetPrimitiveTopology(
            ID3D11DeviceContext* self,
            D3D11_PRIMITIVE_TOPOLOGY topology)
        {
            g_RealIASetPrimitiveTopology(self, topology);
            if (g_TessStatisticsEnabled)
            {
                try { ObserveTerrainTessTopology(self); }
                catch (...) { NoteObservationThrew("TerrainTessellationStatistics"); }
            }
            if (topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST)
            {
                // Ogre has already bound the render operation's vertex and
                // index buffers before selecting topology. Inspecting that
                // completed IA state avoids depending on which draw entry the
                // renderer ultimately uses.
                try
                {
                    ObserveTerrainState(
                        self,
                        kTerrainExpectedIndexCount,
                        0,
                        0);
                }
                catch (...)
                {
                    NoteObservationThrew("IASetPrimitiveTopology");
                }
            }
        }

        HRESULT STDMETHODCALLTYPE HookFactoryCreateSwapChain(
            IDXGIFactory* self,
            IUnknown* device,
            DXGI_SWAP_CHAIN_DESC* desc,
            IDXGISwapChain** swapChain)
        {
            const HRESULT hr = g_RealFactoryCreateSwapChain(self, device, desc, swapChain);

            try
            {
                if (SUCCEEDED(hr))
                {
                    ID3D11Device* d3dDevice = nullptr;
                    if (device &&
                        SUCCEEDED(device->QueryInterface(
                            __uuidof(ID3D11Device),
                            reinterpret_cast<void**>(&d3dDevice))) &&
                        d3dDevice)
                    {
                        InstallDeviceHooks(d3dDevice);
                        d3dDevice->Release();
                    }

                    if (swapChain && *swapChain)
                        CaptureSwapChain(*swapChain, "IDXGIFactory::CreateSwapChain");
                }
            }
            catch (...)
            {
                NoteObservationThrew("IDXGIFactory::CreateSwapChain");
            }

            return hr;
        }

        HRESULT STDMETHODCALLTYPE HookResizeBuffers(
            IDXGISwapChain* self,
            UINT bufferCount,
            UINT width,
            UINT height,
            DXGI_FORMAT newFormat,
            UINT swapChainFlags)
        {
            const HRESULT hr = g_RealResizeBuffers(
                self,
                bufferCount,
                width,
                height,
                newFormat,
                swapChainFlags);

            try
            {
                LogShimA(
                    SUCCEEDED(hr) ? LogLevel::Info : LogLevel::Warn,
                    kComponent,
                    "[DX11 ColorSpace] ResizeBuffers result=0x%08X requestedFormat=%s(%u) size=%ux%u buffers=%u",
                    static_cast<unsigned>(hr),
                    DxgiFormatName(newFormat),
                    static_cast<unsigned>(newFormat),
                    width,
                    height,
                    bufferCount);

                if (SUCCEEDED(hr))
                    CaptureSwapChain(self, "ResizeBuffers");
            }
            catch (...)
            {
                NoteObservationThrew("ResizeBuffers");
            }

            return hr;
        }

        HRESULT STDMETHODCALLTYPE HookSetColorSpace1(
            IDXGISwapChain3* self,
            DXGI_COLOR_SPACE_TYPE colorSpace)
        {
            const HRESULT hr = g_RealSetColorSpace1(self, colorSpace);

            try
            {
                LogShimA(
                    SUCCEEDED(hr) ? LogLevel::Info : LogLevel::Warn,
                    kComponent,
                    "[DX11 ColorSpace] SwapChain SetColorSpace1 requested=%s(%u) result=0x%08X%s",
                    ColorSpaceName(colorSpace),
                    static_cast<unsigned>(colorSpace),
                    static_cast<unsigned>(hr),
                    SUCCEEDED(hr) ? " state-now-requested-value" : " state-unchanged-or-unknown");
            }
            catch (...)
            {
                NoteObservationThrew("SetColorSpace1");
            }

            return hr;
        }

        // Returns how many observers are attached to this context's vtable.
        unsigned InstallContextHooks(ID3D11DeviceContext* context)
        {
            if (!context)
                return 0;

            unsigned attached = 0;

            // Public ID3D11DeviceContext COM ABI ordinals from d3d11.h.
            if (g_ColorSpaceDiagnosticEnabled.load(std::memory_order_acquire))
            {
                attached += PatchComVtableEntry(
                    context,
                    8,
                    &HookPSSetShaderResources,
                    g_RealPSSetShaderResources,
                    "ID3D11DeviceContext::PSSetShaderResources") ? 1u : 0u;

                attached += PatchComVtableEntry(
                    context,
                    33,
                    &HookOMSetRenderTargets,
                    g_RealOMSetRenderTargets,
                    "ID3D11DeviceContext::OMSetRenderTargets") ? 1u : 0u;

                LogCurrentViewports(context, "device-capture");
            }

            if (g_TerrainProbeEnabled.load(std::memory_order_acquire))
            {
                attached += PatchComVtableEntry(
                    context,
                    12,
                    &HookDrawIndexed,
                    g_RealDrawIndexed,
                    "ID3D11DeviceContext::DrawIndexed (terrain probe)") ? 1u : 0u;

                attached += PatchComVtableEntry(
                    context,
                    24,
                    &HookIASetPrimitiveTopology,
                    g_RealIASetPrimitiveTopology,
                    "ID3D11DeviceContext::IASetPrimitiveTopology (terrain probe)") ? 1u : 0u;
            }
            return attached;
        }

        void InstallFactoryHooks(IDXGIFactory* factory)
        {
            if (!factory)
                return;

            // Public IDXGIFactory COM ABI ordinal.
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
            if (!device)
                return;

            if (g_ColorSpaceDiagnosticEnabled.load(std::memory_order_acquire))
            {
                // Public ID3D11Device COM ABI ordinals from d3d11.h.
                PatchComVtableEntry(
                    device,
                    5,
                    &HookCreateTexture2D,
                    g_RealCreateTexture2D,
                    "ID3D11Device::CreateTexture2D");

                PatchComVtableEntry(
                    device,
                    7,
                    &HookCreateSRV,
                    g_RealCreateSRV,
                    "ID3D11Device::CreateShaderResourceView");

                PatchComVtableEntry(
                    device,
                    9,
                    &HookCreateRTV,
                    g_RealCreateRTV,
                    "ID3D11Device::CreateRenderTargetView");

                PatchComVtableEntry(
                    device,
                    10,
                    &HookCreateDSV,
                    g_RealCreateDSV,
                    "ID3D11Device::CreateDepthStencilView");

                InstallFactoryFromDevice(device);
            }

            if (g_TerrainProbeEnabled.load(std::memory_order_acquire))
            {
                PatchComVtableEntry(
                    device,
                    27,
                    &HookCreateDeferredContext,
                    g_RealCreateDeferredContext,
                    "ID3D11Device::CreateDeferredContext (terrain probe)");
            }

            ID3D11DeviceContext* context = nullptr;
            device->GetImmediateContext(&context);
            if (context)
            {
                InstallContextHooks(context);
                context->Release();
            }
        }

        void CaptureSwapChain(IDXGISwapChain* swapChain, const char* source)
        {
            if (!swapChain)
                return;

            PatchComVtableEntry(
                swapChain,
                13,
                &HookResizeBuffers,
                g_RealResizeBuffers,
                "IDXGISwapChain::ResizeBuffers");

            DXGI_SWAP_CHAIN_DESC desc = {};
            if (SUCCEEDED(swapChain->GetDesc(&desc)))
            {
                LogShimA(
                    LogLevel::Info,
                    kComponent,
                    "[DX11 ColorSpace] SwapChain source=%s ptr=0x%p format=%s(%u) size=%ux%u buffers=%u windowed=%s swapEffect=%u flags=0x%08X",
                    source,
                    swapChain,
                    DxgiFormatName(desc.BufferDesc.Format),
                    static_cast<unsigned>(desc.BufferDesc.Format),
                    desc.BufferDesc.Width,
                    desc.BufferDesc.Height,
                    desc.BufferCount,
                    desc.Windowed ? "yes" : "no",
                    static_cast<unsigned>(desc.SwapEffect),
                    desc.Flags);
            }

            IDXGISwapChain3* swapChain3 = nullptr;
            if (SUCCEEDED(swapChain->QueryInterface(
                    __uuidof(IDXGISwapChain3),
                    reinterpret_cast<void**>(&swapChain3))) &&
                swapChain3)
            {
                // DXGI exposes CheckColorSpaceSupport and SetColorSpace1 here,
                // but no GetColorSpace1 accessor. Observe every SetColorSpace1
                // call rather than inventing current state from supported modes.
                PatchComVtableEntry(
                    swapChain3,
                    38,
                    &HookSetColorSpace1,
                    g_RealSetColorSpace1,
                    "IDXGISwapChain3::SetColorSpace1");

                LogShimA(
                    LogLevel::Info,
                    kComponent,
                    "[DX11 ColorSpace] SwapChain colorSpaceState=<no public getter>; SetColorSpace1 requests will be logged if BZR/Ogre makes one");

                swapChain3->Release();
            }
            else
            {
                LogShimA(
                    LogLevel::Info,
                    kComponent,
                    "[DX11 ColorSpace] SwapChain colorSpaceState=<IDXGISwapChain3 unavailable>");
            }

            ID3D11Texture2D* backbuffer = nullptr;
            if (SUCCEEDED(swapChain->GetBuffer(
                    0,
                    __uuidof(ID3D11Texture2D),
                    reinterpret_cast<void**>(&backbuffer))) &&
                backbuffer)
            {
                D3D11_TEXTURE2D_DESC backbufferDesc = {};
                backbuffer->GetDesc(&backbufferDesc);

                g_BackbufferIdentity.store(
                    ComIdentity(backbuffer),
                    std::memory_order_release);

                LogShimA(
                    LogLevel::Info,
                    kComponent,
                    "[DX11 ColorSpace] Backbuffer resource=0x%p format=%s(%u) srgb=%s typeless=%s float=%s size=%ux%u samples=%u",
                    backbuffer,
                    DxgiFormatName(backbufferDesc.Format),
                    static_cast<unsigned>(backbufferDesc.Format),
                    IsSrgbFormat(backbufferDesc.Format) ? "yes" : "no",
                    IsTypelessFormat(backbufferDesc.Format) ? "yes" : "no",
                    IsFloatFormat(backbufferDesc.Format) ? "yes" : "no",
                    backbufferDesc.Width,
                    backbufferDesc.Height,
                    backbufferDesc.SampleDesc.Count);

                backbuffer->Release();
            }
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

            if (SUCCEEDED(hr))
            {
                LogShimA(
                    LogLevel::Info,
                    kComponent,
                    "[DX11 Observer] RenderSystem = Direct3D11 Rendering Subsystem (RenderSystem_Direct3D11.dll created device); device=0x%p featureLevel=0x%X",
                    device ? *device : nullptr,
                    featureLevel ? static_cast<unsigned>(*featureLevel) : 0u);

                if (device && *device)
                    InstallDeviceHooks(*device);
                if (immediateContext && *immediateContext)
                    InstallContextHooks(*immediateContext);
            }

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
                LogShimA(
                    LogLevel::Info,
                    kComponent,
                    "[DX11 Observer] RenderSystem = Direct3D11 Rendering Subsystem (RenderSystem_Direct3D11.dll created device+swapchain); device=0x%p swapChain=0x%p featureLevel=0x%X",
                    device ? *device : nullptr,
                    swapChain ? *swapChain : nullptr,
                    featureLevel ? static_cast<unsigned>(*featureLevel) : 0u);

                if (device && *device)
                    InstallDeviceHooks(*device);
                if (immediateContext && *immediateContext)
                    InstallContextHooks(*immediateContext);
                if (g_ColorSpaceDiagnosticEnabled.load(std::memory_order_acquire) &&
                    swapChain && *swapChain)
                    CaptureSwapChain(*swapChain, "D3D11CreateDeviceAndSwapChain");
            }

            return hr;
        }

        // The IAT walk for RenderSystem_Direct3D11.dll lives in
        // include/iat_patch.h: the Ogre profiler worker thread patches the same
        // module the same way at the same moment, so the hardening is shared
        // rather than duplicated. That header records the crash it came from.
        using IatPatchResult = IatPatch::Result;


        // Returns false only when a patch attempt faulted and is worth retrying.
        bool PatchRendererImports(HMODULE renderer)
        {
            struct ImportPatch
            {
                const char* functionName;
                void* replacement;
                void** original;
            };
            const ImportPatch patches[] =
            {
                { "D3D11CreateDevice",
                  reinterpret_cast<void*>(&HookD3D11CreateDevice),
                  reinterpret_cast<void**>(&g_RealD3D11CreateDevice) },
                { "D3D11CreateDeviceAndSwapChain",
                  reinterpret_cast<void*>(&HookD3D11CreateDeviceAndSwapChain),
                  reinterpret_cast<void**>(&g_RealD3D11CreateDeviceAndSwapChain) },
            };

            unsigned installed = 0;
            unsigned faulted = 0;
            for (const ImportPatch& patch : patches)
            {
                switch (IatPatch::PatchImport(
                    renderer, "d3d11.dll", patch.functionName,
                    patch.replacement, patch.original))
                {
                case IatPatchResult::Patched:
                    ++installed;
                    break;
                case IatPatchResult::Faulted:
                    ++faulted;
                    break;
                case IatPatchResult::NotFound:
                    // The released renderer imports D3D11CreateDevice but
                    // creates its swap chain through the DXGI factory, so a
                    // NotFound here is the expected answer, not a failure.
                    break;
                }
            }

            if (faulted)
            {
                LogShimA(
                    LogLevel::Warn,
                    kComponent,
                    "[DX11 Observer] %u import patch(es) faulted (module still loading?); installed=%u so far, will retry",
                    faulted,
                    installed);
                return false;
            }

            LogShimA(
                installed ? LogLevel::Info : LogLevel::Warn,
                kComponent,
                "[DX11 Observer] RenderSystem_Direct3D11.dll D3D11 creation observers installed=%u; no rendering state was changed",
                installed);
            return true;
        }

        bool WaitForLoaderToFinish(HMODULE renderer)
        {
            DWORD lastError = 0;
            if (IatPatch::WaitForModuleLoadToFinish(renderer, &lastError))
                return true;

            LogShimA(
                LogLevel::Warn,
                kComponent,
                "[DX11 Observer] could not take a loader reference on the renderer (err=%lu); patching without a loader wait",
                lastError);
            return false;
        }


        unsigned __stdcall DiscoveryThreadProc(void*)
        {
            LogShimA(
                LogLevel::Info,
                kComponent,
                "[DX11 Observer] opt-in diagnostics enabled; waiting for RenderSystem_Direct3D11.dll (DX9 remains untouched)");

            if (g_ColorSpaceDiagnosticEnabled.load(std::memory_order_acquire))
            {
                LogShimA(
                    LogLevel::Info,
                    kComponent,
                    "[DX11 ColorSpace] Ogre RenderWindow mHwGamma is not read through hardcoded object layout; effective backbuffer/RTV state and matching BZOgreLogfile gamma lines are the proof inputs");
            }

            if (g_TerrainProbeEnabled.load(std::memory_order_acquire))
            {
                LogShimA(
                    LogLevel::Info,
                    kComponent,
                    "[TERRAIN-PROBE] enabled maxClusters=%u selectedCluster=%d dumpJson=%s; observation uses completed D3D11 input-assembler state and does not modify rendering state",
                    g_TerrainProbeConfig.maxClusters,
                    g_TerrainProbeConfig.selectedCluster,
                    g_TerrainProbeConfig.dumpJson ? "yes" : "no");
            }

            for (unsigned attempt = 0;
                 attempt < kDiscoveryAttempts &&
                 !g_ShutdownRequested.load(std::memory_order_acquire);
                 ++attempt)
            {
                HMODULE renderer = GetModuleHandleW(L"RenderSystem_Direct3D11.dll");
                if (renderer)
                {
                    LogShimA(
                        LogLevel::Info,
                        kComponent,
                        "[DX11 Observer] found RenderSystem_Direct3D11.dll module=0x%p",
                        renderer);

                    // GetModuleHandleW answers while the loader may still be
                    // finishing this module. Wait for it before touching the
                    // IAT, then retry a bounded number of times if a patch
                    // still faults -- either way this thread must not take the
                    // process down.
                    const bool waited = WaitForLoaderToFinish(renderer);
                    for (unsigned retry = 0; retry < kPatchRetryAttempts; ++retry)
                    {
                        if (g_ShutdownRequested.load(std::memory_order_acquire))
                            return 0;
                        if (PatchRendererImports(renderer))
                            return 0;
                        Sleep(kPatchRetrySleepMs);
                    }

                    LogShimA(
                        LogLevel::Warn,
                        kComponent,
                        "[DX11 Observer] gave up patching renderer imports after %u attempts (loaderWait=%s); no D3D11 hooks installed, rendering is unaffected",
                        kPatchRetryAttempts,
                        waited ? "ok" : "skipped");
                    return 0;
                }

                Sleep(kDiscoverySleepMs);
            }

            if (!g_ShutdownRequested.load(std::memory_order_acquire))
            {
                LogShimA(
                    LogLevel::Info,
                    kComponent,
                    "[DX11 Observer] Direct3D11 renderer was not observed during discovery window; installed no D3D11 hooks (likely DX9 or renderer initialization was not reached)");
            }

            return 0;
        }
    }

    void InitializeDx11ColorSpaceDiagnostic()
    {
        const bool colorSpaceRequested = DiagnosticRequested();
        char tessTest[16] = {};
        const DWORD tessLength = GetEnvironmentVariableA(
            "OPENSHIM_TERRAIN_TESSELLATION_TEST", tessTest, sizeof(tessTest));
        g_TessStatisticsEnabled = tessLength > 0 && tessLength < sizeof(tessTest) &&
            BoolToken::IsTruthy(tessTest, tessLength);
        const bool terrainProbeRequested = TerrainProbeRequested() || g_TessStatisticsEnabled;
        // Keyed on HD terrain alone, not Micro Relief: the preset
        // migration that turns relief on runs later in startup, and the
        // options page can turn it on mid-session. Without the hook the
        // relief test is declined and the painted terrain falls back to
        // native. The hook only observes DSSetShader, which nothing else uses.
        // Default ON, matching terrain_proxy.cpp's TerrainHdEnabled read
        // (absent key = HD on): without this the hooks never install on a
        // default INI (#1433).
        const bool heightBindingRequested =
            DiagnosticSwitch::Requested("OPENSHIM_TERRAIN_HD", "Terrain", "TerrainHdEnabled", true);
        if (g_TessStatisticsEnabled)
            LogShimA(LogLevel::Info, "terrain-tess", "[TERRAIN-TESS] GPU statistics observer requested");
        if (!colorSpaceRequested && !terrainProbeRequested && !heightBindingRequested)
            return;
        if (g_DiscoveryThread)
            return;

        g_ColorSpaceDiagnosticEnabled.store(colorSpaceRequested, std::memory_order_release);
        g_TerrainProbeEnabled.store(terrainProbeRequested, std::memory_order_release);
        g_HeightBindingRequested.store(heightBindingRequested, std::memory_order_release);
        if (heightBindingRequested)
            LogShimA(LogLevel::Info, "terrain-height", "[TERRAIN-HEIGHT] domain binding requested by terrain feature settings");
        if (terrainProbeRequested)
        {
            g_TerrainProbeConfig = ReadTerrainProbeConfig();
            g_TerrainCaptureCount.store(0, std::memory_order_release);
            std::lock_guard<std::mutex> lock(g_TerrainProbeMutex);
            g_TerrainObservedBuffers.clear();
            g_TerrainNextOrdinal = 0;
        }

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
            LogShimA(
                LogLevel::Warn,
                kComponent,
                "[DX11 Observer] failed to start discovery thread (err=%lu); diagnostics disabled",
                GetLastError());
        }
    }

    void EnsureTerrainHeightDomainHook(ID3D11Device* device)
    {
        if (!device || !g_HeightBindingRequested.load(std::memory_order_acquire))
            return;
        const bool installed = InstallOgreProgramBindHooks();
        LogShimA(installed ? LogLevel::Info : LogLevel::Warn, "terrain-height",
            "[TERRAIN-HEIGHT] Ogre program bind hooks %s", installed ? "installed" : "unavailable (renderer build not recognised); height binding off");
        if (installed)
            TerrainHeightDomainHookInstalled();
    }

    void ShutdownDx11ColorSpaceDiagnostic()
    {
        g_ShutdownRequested.store(true, std::memory_order_release);
        ReleaseTerrainTessQueries();

        if (g_DiscoveryThread)
        {
            WaitForSingleObject(reinterpret_cast<HANDLE>(g_DiscoveryThread), 1000);
            CloseHandle(reinterpret_cast<HANDLE>(g_DiscoveryThread));
            g_DiscoveryThread = 0;
        }
    }
}
