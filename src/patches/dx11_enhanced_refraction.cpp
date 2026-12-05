// dx11_enhanced_refraction.cpp
//
// DX11 Enhanced special refraction ([DX11Enhanced] SpecialRefraction,
// Docs/DX11_ENHANCED_SPECIAL_REFRACTION.md). Render-only.
//
// At the world/UI seam (the first render queue group >= 60 of the main
// viewport, the same boundary the FXAA scene pass uses) this walks the
// GameObject arena for units whose obj76 state flags carry an active Phantom
// VIR (ImageRefract) or RED Field (RadarDamper), keeps the ones the local
// player may see (include/dx11_enhanced_refraction_policy.h), copies the
// bound scene target once, and draws one screen-aligned quad per unit that
// samples the copy at a displaced UV (shaders/dx11_enhanced_refraction.hlsl).
// The player's own craft draws that ellipse in external views and a
// full-screen edge cue in cockpit view. No copy and no draw happen on frames
// without a qualifying unit on screen or an own-craft cue.
//
// Order with FXAA: the FXAA scene listener calls
// RunDx11EnhancedRefractionAtSceneBoundary before its own pass, and the
// pass runs at most once per frame, so the refraction always lands before
// FXAA whichever listener Ogre fires first.
#include "dx11_enhanced_refraction.h"
#include "dx11_enhanced_refraction_policy.h"
#include "dx11_enhanced_refraction_resources.h"

#include "bzr_hooks_internal.h"
#include "diagnostic_switch.h"
#include "engine_globals.h"
#include "frame_bridge_camera_observer.h"
#include "hook_engine.h"
#include "os_version_handshake.h"
#include "render_profile_runtime.h"
#include "shim_log.h"
// After bzr_hooks_internal.h: d3d11.h pulls in rpcndr.h, whose `small`
// macro breaks bzr_string.h.
#include "dx11_enhanced_refraction_mesh.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <optional>

namespace BZROpenShim
{
    namespace
    {
        using RefractionPolicy::ScreenEllipse;
        using RefractionPolicy::SpecialKind;

        constexpr char kComponent[] = "dx11-enhanced-refraction";
        constexpr char kEnvironmentSwitch[] = "OPENSHIM_DX11_ENHANCED_REFRACTION";
        constexpr char kIniSection[] = "DX11Enhanced";
        constexpr char kIniKey[] = "SpecialRefraction";
        constexpr char kFlagTraceSwitch[] = "OPENSHIM_DX11_ENHANCED_REFRACTION_FLAG_TRACE";
        constexpr UINT kMaxShaderClassInstances = 256;
        constexpr size_t kMaxUnits = 32;
        // Groups 60 and up are screen-space (see dx11_enhanced_fxaa.cpp). The
        // pass runs at the first group >= kSceneSeamGroup (59): the mesh
        // group when a refraction mesh is queued, else 60 as before
        // (RefractionPolicy::kSceneSeamGroup).
        constexpr unsigned kSceneSeamGroup = RefractionPolicy::kSceneSeamGroup;
        // Used when GameObject::GetSphere cannot be read.
        constexpr float kFallbackRadius = 4.0f;

        // The word the specials set. ImageRefract/RadarDamper::Activate OR
        // their bits into *(special+0x18)+0x14; the owner is the unit's obj76
        // (multiplayer_vehicle_flags.cpp hides flag billboards on obj76+0x14
        // & 0x600), and the BZ 1.5 PDB types special+0x18 as _OBJ76*
        // (ImageRefract::Activate 0x005306FA, obj_set_flag). The trace
        // OPENSHIM_DX11_ENHANCED_REFRACTION_FLAG_TRACE logs both
        // candidate words live; if the GameObject word turns out to be the
        // one, flip this constant and nothing else.
        constexpr bool kSpecialFlagsOnObj76 = true;
        constexpr size_t kSpecialFlagsOffset = Hooks::kObjStateFlagsOffset;
        static_assert(kSpecialFlagsOffset == 0x14, "ImageRefract/RadarDamper write owner+0x14");

        std::atomic<bool> g_Requested{ false };
        std::atomic<bool> g_ShutdownRequested{ false };
        std::atomic<bool> g_PermanentFault{ false };
        bool g_UnsupportedFormatLogged = false;
        bool g_FlagTraceRequested = false;
        // OPENSHIM_DX11_ENHANCED_REFRACTION_DEBUG_FORCE = cloak | red (env only):
        // live-capture aid that draws every non-player unit as that kind.
        // The player's own craft keeps its real flags (OwnCraftCue).
        SpecialKind g_DebugForceKind = SpecialKind::None;
        // DEBUG_FORCE = selfcloak | selfred: the player's own craft only, as
        // if that special were active (own-craft cue capture aid).
        SpecialKind g_DebugForceSelfKind = SpecialKind::None;
        int g_ModuleAnchor = 0;
        std::mutex g_RuntimeMutex;

        using FnD3DCompile = HRESULT(WINAPI*)(
            LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*,
            LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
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

        // ---- engine reads ---------------------------------------------------

        using FnGameObjectGetSphere = void*(__thiscall*)(void*);
        using FnIsAlly = uint8_t(__thiscall*)(void*, void*);
        FnGameObjectGetSphere g_GetSphere = nullptr;
        FnIsAlly g_IsAlly = nullptr;

        bool EngineRowsBound()
        {
            static const bool bound = [] {
                uint32_t sphere = 0;
                uint32_t ally = 0;
                const HookEngine::EngineRow rows[] = {
                    { "GameObjectGetSphere", &sphere },
                    { "RtsPowerIsAlly", &ally },
                };
                if (!HookEngine::BindEngineRows("DX11 Enhanced refraction", rows))
                    return false;
                g_GetSphere = reinterpret_cast<FnGameObjectGetSphere>(sphere);
                g_IsAlly = reinterpret_cast<FnIsAlly>(ally);
                return true;
            }();
            return bound;
        }

        bool ReadU32Guarded(const void* address, uint32_t& value)
        {
            __try
            {
                value = *static_cast<const uint32_t*>(address);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                value = 0;
                return false;
            }
        }

        bool ReadSpecialFlags(void* gameObject, uint32_t& flags)
        {
            flags = 0;
            if constexpr (!kSpecialFlagsOnObj76)
                return ReadU32Guarded(static_cast<uint8_t*>(gameObject) + kSpecialFlagsOffset, flags);
            void* obj76 = nullptr;
            return Hooks::TryGetGameObjectObj76(gameObject, obj76) && obj76 &&
                   ReadU32Guarded(static_cast<uint8_t*>(obj76) + kSpecialFlagsOffset, flags);
        }

        float ReadRadiusGuarded(void* gameObject)
        {
            if (!g_GetSphere)
                return kFallbackRadius;
            __try
            {
                const auto* sphere = static_cast<const uint8_t*>(g_GetSphere(gameObject));
                if (!sphere)
                    return kFallbackRadius;
                const float radius = *reinterpret_cast<const float*>(sphere + 0x0C);
                return std::isfinite(radius) && radius > 0.0f && radius <= RefractionPolicy::kMaxRadius
                           ? radius
                           : kFallbackRadius;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return kFallbackRadius;
            }
        }

        bool IsAllyGuarded(void* localObject, void* other)
        {
            if (!g_IsAlly || !localObject || !other)
                return false;
            __try
            {
                return g_IsAlly(localObject, other) != 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // CurrentViewMode (1 = cockpit), the global EXU GetCameraView reads.
        // Nothing when the row is missing or the read faults.
        std::optional<int> ReadViewMode()
        {
            const uint32_t address = HookEngine::EngineAddress("CurrentViewMode");
            if (!address)
                return std::nullopt;
            uint32_t value = 0;
            if (!ReadU32Guarded(reinterpret_cast<const void*>(static_cast<uintptr_t>(address)), value))
                return std::nullopt;
            return static_cast<int>(value);
        }

        // Sim world -> Ogre render space (render = x-o.x, y-o.y, -z-o.z).
        bool ToRenderSpace(float (&position)[3])
        {
            const uintptr_t originAddr = Hooks::WorldRenderOriginAddr();
            if (!originAddr)
                return false;
            __try
            {
                const float* origin = reinterpret_cast<const float*>(originAddr);
                position[0] -= origin[0];
                position[1] -= origin[1];
                position[2] = -position[2] - origin[2];
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            return std::isfinite(position[0]) && std::isfinite(position[1]) && std::isfinite(position[2]);
        }

        struct UnitDraw
        {
            ScreenEllipse ellipse;
            SpecialKind kind = SpecialKind::None;
            float seed = 0.0f;
            // Re-checked once the depth target is known (DrawUnits).
            bool friendly = false;
            bool singlePlayer = false;
            bool mpGateLift = false;
            bool forced = false; // DEBUG_FORCE: no visibility rule
        };

        // A unit with a special that passed the visibility rule (depth
        // assumed; DrawUnits re-asks for ellipses without it).
        struct ClassifiedUnit
        {
            void* object = nullptr;
            SpecialKind kind = SpecialKind::None;
            bool friendly = false;
            float seed = 0.0f;
        };

        struct ClassifyContext
        {
            bool singlePlayer = false;
            bool mpGateLift = false;
            bool forced = false;
        };

        constexpr size_t kMaxClassifiedUnits = 128;

        // Walks the arena once and keeps the units whose special the local
        // player may see. `selfEdge` gets the special of the player's own
        // craft when it is drawn as the cockpit screen-edge cue instead of an
        // ellipse or mesh. Shared by the seam pass (ellipses) and frameStarted
        // (mesh method), so both apply the same rules and DEBUG_FORCE.
        size_t ClassifyUnits(ClassifiedUnit* out, size_t capacity, SpecialKind& selfEdge, ClassifyContext& context)
        {
            selfEdge = SpecialKind::None;
            context = ClassifyContext{};
            if (!EngineRowsBound())
                return 0;
            static void* s_objects[Hooks::kHeadlightObjectSlotCount];
            const size_t live = Hooks::CollectLiveGameObjectsFromArena(s_objects, Hooks::kHeadlightObjectSlotCount);
            if (live == 0)
                return 0;

            void* localObject = Hooks::TryGetHeadlightPlayerObject();
            if (localObject && !Hooks::IsLiveHeadlightObjectSlot(localObject))
                localObject = nullptr;
            const int localTeam = localObject ? Hooks::GetGameObjectTeamForLog(localObject) : 0;
            context.singlePlayer = Hooks::IsSinglePlayerSession();
            context.mpGateLift = !context.singlePlayer && OsVersionHandshake::MpGateLiftActive();
            context.forced = g_DebugForceKind != SpecialKind::None;
            const uintptr_t arena = EngineGlobals::GameObjectArena();

            size_t count = 0;
            for (size_t i = 0; i < live && count < capacity; ++i)
            {
                void* object = s_objects[i];
                const bool isLocal = object == localObject;
                // Debug force: every non-player unit, flags and visibility
                // ignored. The own craft keeps its real flags.
                SpecialKind kind = isLocal ? SpecialKind::None : g_DebugForceKind;
                uint32_t flags = 0;
                bool friendly = false;
                if (kind == SpecialKind::None)
                {
                    if (isLocal && g_DebugForceSelfKind != SpecialKind::None)
                        kind = g_DebugForceSelfKind;
                    else if (!ReadSpecialFlags(object, flags))
                        continue;
                    else
                        kind = RefractionPolicy::DecodeSpecial(flags);
                    if (kind == SpecialKind::None)
                        continue;
                    if (isLocal)
                    {
                        const RefractionPolicy::OwnCraftDraw cue =
                            RefractionPolicy::OwnCraftCue(kind, ReadViewMode());
                        if (cue == RefractionPolicy::OwnCraftDraw::Edge)
                            selfEdge = kind;
                        if (cue != RefractionPolicy::OwnCraftDraw::Normal)
                            continue;
                        friendly = true;
                    }
                    else
                    {
                        const int team = Hooks::GetGameObjectTeamForLog(object);
                        friendly = RefractionPolicy::IsFriendly(
                            localTeam, team, team != localTeam && IsAllyGuarded(localObject, object));
                        // Depth is assumed here; DrawUnits re-asks without it.
                        if (!RefractionPolicy::ShouldDraw(kind, friendly, context.singlePlayer, context.mpGateLift,
                                                          true))
                            continue;
                    }
                }
                ClassifiedUnit& unit = out[count++];
                unit.object = object;
                unit.kind = kind;
                unit.friendly = friendly;
                const uintptr_t slot =
                    arena ? (reinterpret_cast<uintptr_t>(object) - arena) / Hooks::kHeadlightObjectSlotSize : i;
                unit.seed = std::fmod(static_cast<float>(slot) * 0.618034f, 1.0f);
            }
            return count;
        }

        // The units drawn as ellipses this frame: every classified unit the
        // mesh method does not cover (RefractionPolicy::DrawEllipse).
        size_t GatherUnits(const FrameBridge::CameraSnapshot& camera, UnitDraw* out, size_t capacity,
                           SpecialKind& selfEdge)
        {
            static ClassifiedUnit s_units[kMaxClassifiedUnits];
            ClassifyContext context;
            const size_t classified = ClassifyUnits(s_units, kMaxClassifiedUnits, selfEdge, context);
            size_t count = 0;
            for (size_t i = 0; i < classified && count < capacity; ++i)
            {
                const ClassifiedUnit& unit = s_units[i];
                if (!RefractionPolicy::DrawEllipse(unit.kind, RefractionMesh::Covers(unit.object)))
                    continue;
                float position[3] = {};
                if (!Hooks::TryGetGameObjectWorldPosition(unit.object, position) || !ToRenderSpace(position))
                    continue;
                const float radius = ReadRadiusGuarded(unit.object) * RefractionPolicy::BubbleScale(unit.kind);
                UnitDraw& draw = out[count];
                if (!RefractionPolicy::ProjectSphere(camera.view, camera.projection, position, radius,
                                                     RefractionPolicy::kMaxDistance,
                                                     static_cast<float>(camera.width),
                                                     static_cast<float>(camera.height), draw.ellipse))
                    continue;
                draw.kind = unit.kind;
                draw.friendly = unit.friendly;
                draw.singlePlayer = context.singlePlayer;
                draw.mpGateLift = context.mpGateLift;
                draw.forced = context.forced;
                draw.seed = unit.seed;
                ++count;
            }
            return count;
        }

        // ---- flag trace -----------------------------------------------------

        // One line per change of a special bit pair on either candidate word,
        // so a live run shows which word ImageRefract/RadarDamper write.
        void TraceSpecialFlags()
        {
            static ULONGLONG s_nextTick = 0;
            static long s_budget = 200;
            static uint32_t s_previousObject[Hooks::kHeadlightObjectSlotCount] = {};
            static uint32_t s_previousObj76[Hooks::kHeadlightObjectSlotCount] = {};
            const ULONGLONG now = GetTickCount64();
            if (now < s_nextTick || s_budget <= 0)
                return;
            s_nextTick = now + 250;
            auto* arena = reinterpret_cast<uint8_t*>(EngineGlobals::GameObjectArena());
            if (!arena)
                return;
            constexpr uint32_t kTracked =
                RefractionPolicy::kImageRefractActiveBits | RefractionPolicy::kRadarDamperActiveBits;
            for (size_t slot = 0; slot < Hooks::kHeadlightObjectSlotCount && s_budget > 0; ++slot)
            {
                void* object = arena + slot * Hooks::kHeadlightObjectSlotSize;
                uint32_t objectWord = 0;
                uint32_t obj76Word = 0;
                if (Hooks::IsLiveHeadlightObjectSlot(object))
                {
                    ReadU32Guarded(static_cast<uint8_t*>(object) + kSpecialFlagsOffset, objectWord);
                    void* obj76 = nullptr;
                    if (Hooks::TryGetGameObjectObj76(object, obj76) && obj76)
                        ReadU32Guarded(static_cast<uint8_t*>(obj76) + kSpecialFlagsOffset, obj76Word);
                }
                const bool changed = ((objectWord ^ s_previousObject[slot]) & kTracked) != 0 ||
                                     ((obj76Word ^ s_previousObj76[slot]) & kTracked) != 0;
                if (changed)
                {
                    --s_budget;
                    LogShimA(LogLevel::Info, kComponent,
                        "[REFRACT-FLAGS] slot=%u object=0x%p team=%d GameObject+0x14 0x%08X->0x%08X obj76+0x14 0x%08X->0x%08X decode(obj76)=%u",
                        static_cast<unsigned>(slot), object, objectWord || obj76Word ? Hooks::GetGameObjectTeamForLog(object) : 0,
                        s_previousObject[slot], objectWord, s_previousObj76[slot], obj76Word,
                        static_cast<unsigned>(RefractionPolicy::DecodeSpecial(obj76Word)));
                }
                s_previousObject[slot] = objectWord;
                s_previousObj76[slot] = obj76Word;
            }
            if (s_budget <= 0)
                LogShimA(LogLevel::Info, kComponent, "[REFRACT-FLAGS] log budget spent; trace stops");
        }

        // ---- D3D resources --------------------------------------------------

        HMODULE GetThisModule()
        {
            HMODULE module = nullptr;
            if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                    reinterpret_cast<LPCSTR>(&g_ModuleAnchor), &module))
                return nullptr;
            return module;
        }

        bool LoadEmbeddedShader(const void*& data, UINT& size)
        {
            data = nullptr;
            size = 0;
            HMODULE module = GetThisModule();
            HRSRC resource = module ? FindResourceA(module, MAKEINTRESOURCEA(IDR_DX11_ENHANCED_REFRACTION_HLSL), RT_RCDATA) : nullptr;
            HGLOBAL loaded = resource ? LoadResource(module, resource) : nullptr;
            if (!loaded)
                return false;
            size = SizeofResource(module, resource);
            data = LockResource(loaded);
            return data && size;
        }

        bool LoadD3DCompiler()
        {
            if (g_D3DCompile)
                return true;
            constexpr const wchar_t* kCandidates[] = { L"d3dcompiler_47.dll", L"d3dcompiler_46.dll", L"d3dcompiler_43.dll" };
            for (const wchar_t* candidate : kCandidates)
            {
                HMODULE module = LoadLibraryW(candidate);
                if (!module)
                    continue;
                auto compile = reinterpret_cast<FnD3DCompile>(GetProcAddress(module, "D3DCompile"));
                if (compile)
                {
                    g_D3DCompilerModule = module;
                    g_D3DCompile = compile;
                    return true;
                }
                FreeLibrary(module);
            }
            LogShimA(LogLevel::Error, kComponent,
                "[DX11 Enhanced refraction] no compatible d3dcompiler DLL; refraction disabled for this process");
            return false;
        }

        HRESULT CompileEmbeddedShader(const char* entryPoint, const char* target, ID3DBlob** bytecode)
        {
            *bytecode = nullptr;
            if (!LoadD3DCompiler())
                return E_NOINTERFACE;
            const void* source = nullptr;
            UINT sourceSize = 0;
            if (!LoadEmbeddedShader(source, sourceSize))
                return HRESULT_FROM_WIN32(ERROR_RESOURCE_DATA_NOT_FOUND);
            ID3DBlob* errors = nullptr;
            const HRESULT hr = g_D3DCompile(source, sourceSize, "dx11_enhanced_refraction.hlsl", nullptr, nullptr,
                                            entryPoint, target,
                                            D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                                            bytecode, &errors);
            if (FAILED(hr))
            {
                const bool hasText = errors && errors->GetBufferPointer() && errors->GetBufferSize();
                LogShimA(LogLevel::Error, kComponent, "[DX11 Enhanced refraction] %s/%s compile failed hr=0x%08X: %.*s",
                    entryPoint, target, static_cast<unsigned>(hr),
                    hasText ? static_cast<int>((std::min)(static_cast<SIZE_T>(4096), errors->GetBufferSize())) : 0,
                    hasText ? static_cast<const char*>(errors->GetBufferPointer()) : "");
            }
            SafeRelease(errors);
            return hr;
        }

        struct DrawConstants
        {
            float ellipse[4];
            float params[4];
            float target[4];
            float seed[4];
        };
        static_assert(sizeof(DrawConstants) % 16 == 0, "constant buffer size");

        struct Runtime
        {
            ID3D11Device* device = nullptr;
            ID3D11DeviceContext* context = nullptr;
            ID3D11VertexShader* vertexShader = nullptr;
            ID3D11PixelShader* pixelShader = nullptr;
            ID3D11SamplerState* sampler = nullptr;
            ID3D11Buffer* constants = nullptr;
            ID3D11RasterizerState* rasterizerState = nullptr;
            ID3D11BlendState* blendState = nullptr;
            ID3D11DepthStencilState* depthTested = nullptr;
            ID3D11DepthStencilState* depthOff = nullptr;
            ID3D11Texture2D* copyTexture = nullptr;
            ID3D11ShaderResourceView* copySrv = nullptr;
            UINT copyWidth = 0;
            UINT copyHeight = 0;
            DXGI_FORMAT copyFormat = DXGI_FORMAT_UNKNOWN;

            void ReleaseCopy()
            {
                SafeRelease(copySrv);
                SafeRelease(copyTexture);
                copyWidth = copyHeight = 0;
                copyFormat = DXGI_FORMAT_UNKNOWN;
            }

            void Reset()
            {
                ReleaseCopy();
                SafeRelease(depthOff);
                SafeRelease(depthTested);
                SafeRelease(blendState);
                SafeRelease(rasterizerState);
                SafeRelease(constants);
                SafeRelease(sampler);
                SafeRelease(pixelShader);
                SafeRelease(vertexShader);
                SafeRelease(context);
                SafeRelease(device);
            }
        };
        Runtime g_Runtime;

        bool CreateDeviceResources(ID3D11Device* device)
        {
            if (device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0)
            {
                LogShimA(LogLevel::Warn, kComponent,
                    "[DX11 Enhanced refraction] feature level 11_0 required; featureLevel=0x%X; refraction off",
                    static_cast<unsigned>(device->GetFeatureLevel()));
                g_PermanentFault.store(true);
                return false;
            }
            ID3DBlob* vsBlob = nullptr;
            ID3DBlob* psBlob = nullptr;
            if (FAILED(CompileEmbeddedShader("VSMain", "vs_5_0", &vsBlob)) ||
                FAILED(CompileEmbeddedShader("PSMain", "ps_5_0", &psBlob)))
            {
                SafeRelease(vsBlob);
                SafeRelease(psBlob);
                g_PermanentFault.store(true);
                return false;
            }
            HRESULT hr = device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr,
                                                    &g_Runtime.vertexShader);
            if (SUCCEEDED(hr))
                hr = device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr,
                                               &g_Runtime.pixelShader);
            SafeRelease(vsBlob);
            SafeRelease(psBlob);

            if (SUCCEEDED(hr))
            {
                D3D11_SAMPLER_DESC desc = {};
                desc.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
                desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
                desc.MaxAnisotropy = 1;
                desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
                desc.MaxLOD = FLT_MAX;
                hr = device->CreateSamplerState(&desc, &g_Runtime.sampler);
            }
            if (SUCCEEDED(hr))
            {
                D3D11_BUFFER_DESC desc = {};
                desc.ByteWidth = sizeof(DrawConstants);
                desc.Usage = D3D11_USAGE_DEFAULT;
                desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
                hr = device->CreateBuffer(&desc, nullptr, &g_Runtime.constants);
            }
            if (SUCCEEDED(hr))
            {
                D3D11_RASTERIZER_DESC desc = {};
                desc.FillMode = D3D11_FILL_SOLID;
                desc.CullMode = D3D11_CULL_NONE;
                desc.DepthClipEnable = TRUE;
                hr = device->CreateRasterizerState(&desc, &g_Runtime.rasterizerState);
            }
            if (SUCCEEDED(hr))
            {
                // Soft edge over the undisplaced scene; RGB only, so the
                // target's alpha (Glow reads it on some paths) is untouched.
                D3D11_BLEND_DESC desc = {};
                auto& rt = desc.RenderTarget[0];
                rt.BlendEnable = TRUE;
                rt.SrcBlend = D3D11_BLEND_SRC_ALPHA;
                rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
                rt.BlendOp = D3D11_BLEND_OP_ADD;
                rt.SrcBlendAlpha = D3D11_BLEND_ZERO;
                rt.DestBlendAlpha = D3D11_BLEND_ONE;
                rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
                rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN |
                                           D3D11_COLOR_WRITE_ENABLE_BLUE;
                hr = device->CreateBlendState(&desc, &g_Runtime.blendState);
            }
            if (SUCCEEDED(hr))
            {
                // Tested against the scene depth at the sphere's near point,
                // so terrain or a craft in front of the unit hides the effect.
                D3D11_DEPTH_STENCIL_DESC desc = {};
                desc.DepthEnable = TRUE;
                desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
                desc.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
                hr = device->CreateDepthStencilState(&desc, &g_Runtime.depthTested);
            }
            if (SUCCEEDED(hr))
            {
                D3D11_DEPTH_STENCIL_DESC desc = {};
                desc.DepthEnable = FALSE;
                desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
                desc.DepthFunc = D3D11_COMPARISON_ALWAYS;
                hr = device->CreateDepthStencilState(&desc, &g_Runtime.depthOff);
            }
            if (FAILED(hr))
            {
                LogShimA(LogLevel::Error, kComponent,
                    "[DX11 Enhanced refraction] failed to create shaders/state hr=0x%08X", static_cast<unsigned>(hr));
                return false;
            }
            LogShimA(LogLevel::Info, kComponent, "[DX11 Enhanced refraction] shaders and state ready");
            return true;
        }

        bool EnsureDeviceResources(ID3D11DeviceContext* context)
        {
            ID3D11Device* device = nullptr;
            context->GetDevice(&device);
            if (!device)
                return false;
            if (g_Runtime.device == device && g_Runtime.context == context && g_Runtime.vertexShader)
            {
                device->Release();
                return true;
            }
            static ULONGLONG s_nextAttemptTick = 0;
            const ULONGLONG now = GetTickCount64();
            if (now < s_nextAttemptTick)
            {
                device->Release();
                return false;
            }
            g_Runtime.Reset();
            g_Runtime.device = device; // keeps GetDevice's reference
            context->AddRef();
            g_Runtime.context = context;
            if (!CreateDeviceResources(device))
            {
                g_Runtime.Reset();
                s_nextAttemptTick = now + 1000;
                return false;
            }
            return true;
        }

        bool IsSupportedFormat(DXGI_FORMAT format)
        {
            switch (format)
            {
            case DXGI_FORMAT_R8G8B8A8_UNORM:
            case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            case DXGI_FORMAT_B8G8R8A8_UNORM:
            case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            case DXGI_FORMAT_B8G8R8X8_UNORM:
            case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
            case DXGI_FORMAT_R10G10B10A2_UNORM:
            case DXGI_FORMAT_R16G16B16A16_FLOAT:
                return true;
            default:
                return false;
            }
        }

        bool EnsureCopy(UINT width, UINT height, DXGI_FORMAT format)
        {
            if (g_Runtime.copyTexture && g_Runtime.copyWidth == width && g_Runtime.copyHeight == height &&
                g_Runtime.copyFormat == format)
                return true;
            g_Runtime.ReleaseCopy();
            D3D11_TEXTURE2D_DESC desc = {};
            desc.Width = width;
            desc.Height = height;
            desc.MipLevels = 1;
            desc.ArraySize = 1;
            desc.Format = format;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            HRESULT hr = g_Runtime.device->CreateTexture2D(&desc, nullptr, &g_Runtime.copyTexture);
            if (SUCCEEDED(hr))
                hr = g_Runtime.device->CreateShaderResourceView(g_Runtime.copyTexture, nullptr, &g_Runtime.copySrv);
            if (FAILED(hr))
            {
                LogShimA(LogLevel::Error, kComponent,
                    "[DX11 Enhanced refraction] failed to create %ux%u scene copy format=%u hr=0x%08X",
                    width, height, static_cast<unsigned>(format), static_cast<unsigned>(hr));
                g_Runtime.ReleaseCopy();
                return false;
            }
            g_Runtime.copyWidth = width;
            g_Runtime.copyHeight = height;
            g_Runtime.copyFormat = format;
            LogShimA(LogLevel::Info, kComponent, "[DX11 Enhanced refraction] scene copy ready %ux%u format=%u",
                width, height, static_cast<unsigned>(format));
            return true;
        }

        // Every context state the pass changes, restored on scope exit
        // (the FXAA pass's SavedContextState plus VS constant buffer 0).
        struct SavedContextState
        {
            explicit SavedContextState(ID3D11DeviceContext* ctx) : context(ctx)
            {
                context->OMGetRenderTargets(static_cast<UINT>(renderTargets.size()), renderTargets.data(), &depthStencilView);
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
                context->VSGetConstantBuffers(0, 1, &vsConstantBuffer0);
                context->PSGetShaderResources(0, 1, &psSrv0);
                context->PSGetSamplers(0, 1, &psSampler0);
                context->PSGetConstantBuffers(0, 1, &psConstantBuffer0);
                context->GetPredication(&predicate, &predicateValue);
            }

            ~SavedContextState()
            {
                context->SetPredication(predicate, predicateValue);
                context->IASetInputLayout(inputLayout);
                context->IASetPrimitiveTopology(topology);
                context->VSSetShader(vertexShader, vsClasses.data(), vsClassCount);
                context->PSSetShader(pixelShader, psClasses.data(), psClassCount);
                context->GSSetShader(geometryShader, gsClasses.data(), gsClassCount);
                context->HSSetShader(hullShader, hsClasses.data(), hsClassCount);
                context->DSSetShader(domainShader, dsClasses.data(), dsClassCount);
                context->VSSetConstantBuffers(0, 1, &vsConstantBuffer0);
                context->PSSetShaderResources(0, 1, &psSrv0);
                context->PSSetSamplers(0, 1, &psSampler0);
                context->PSSetConstantBuffers(0, 1, &psConstantBuffer0);
                context->RSSetState(rasterizerState);
                if (viewportCount > 0)
                    context->RSSetViewports(viewportCount, viewports.data());
                context->OMSetBlendState(blendState, blendFactor, sampleMask);
                context->OMSetDepthStencilState(depthStencilState, stencilRef);
                context->OMSetRenderTargets(static_cast<UINT>(renderTargets.size()), renderTargets.data(), depthStencilView);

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
                SafeRelease(vsConstantBuffer0);
                SafeRelease(psSrv0);
                SafeRelease(psSampler0);
                SafeRelease(psConstantBuffer0);
                SafeRelease(predicate);
            }

            SavedContextState(const SavedContextState&) = delete;
            SavedContextState& operator=(const SavedContextState&) = delete;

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
            ID3D11Buffer* vsConstantBuffer0 = nullptr;
            ID3D11ShaderResourceView* psSrv0 = nullptr;
            ID3D11SamplerState* psSampler0 = nullptr;
            ID3D11Buffer* psConstantBuffer0 = nullptr;
            ID3D11Predicate* predicate = nullptr;
            BOOL predicateValue = FALSE;
        };

        float SecondsNow()
        {
            static LARGE_INTEGER s_frequency = {};
            if (!s_frequency.QuadPart)
                QueryPerformanceFrequency(&s_frequency);
            LARGE_INTEGER now = {};
            QueryPerformanceCounter(&now);
            // Wrap hourly so the float keeps sub-millisecond resolution.
            const double seconds = static_cast<double>(now.QuadPart) / static_cast<double>(s_frequency.QuadPart);
            return static_cast<float>(std::fmod(seconds, 3600.0));
        }

        // Copies/resolves the bound scene target and draws the quads, then
        // the own-craft edge cue (selfEdge != None) as one full-screen quad.
        // With `meshCopy` it also copies the target into the Ogre texture the
        // mesh method's materials sample (RefractionMesh::CopyScene); the
        // meshes themselves draw after this, in the same group.
        // The caller holds g_RuntimeMutex and has made the device resources
        // ready.
        void DrawUnits(const UnitDraw* draws, size_t count, SpecialKind selfEdge, bool meshCopy)
        {
            ID3D11DeviceContext* context = g_Runtime.context;
            ID3D11RenderTargetView* rtv = nullptr;
            ID3D11DepthStencilView* dsv = nullptr;
            context->OMGetRenderTargets(1, &rtv, &dsv);
            if (!rtv)
            {
                SafeRelease(dsv);
                return;
            }
            D3D11_RENDER_TARGET_VIEW_DESC rtvDesc = {};
            rtv->GetDesc(&rtvDesc);
            ID3D11Resource* resource = nullptr;
            rtv->GetResource(&resource);
            ID3D11Texture2D* texture = nullptr;
            if (resource)
                resource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&texture));
            SafeRelease(resource);
            D3D11_TEXTURE2D_DESC desc = {};
            if (texture)
                texture->GetDesc(&desc);
            const bool wholeSurface = texture && desc.ArraySize == 1 &&
                ((rtvDesc.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D && rtvDesc.Texture2D.MipSlice == 0) ||
                 rtvDesc.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2DMS);
            const bool supported = wholeSurface && desc.Width && desc.Height && IsSupportedFormat(rtvDesc.Format);
            if (!supported)
            {
                if (!g_UnsupportedFormatLogged)
                {
                    g_UnsupportedFormatLogged = true;
                    LogShimA(LogLevel::Warn, kComponent,
                        "[DX11 Enhanced refraction] scene target not supported (format=%u view=%u size=%ux%u); refraction stands down",
                        static_cast<unsigned>(rtvDesc.Format), static_cast<unsigned>(rtvDesc.ViewDimension),
                        desc.Width, desc.Height);
                }
                if (meshCopy)
                    RefractionMesh::NotifySceneTargetUnsupported();
                SafeRelease(texture);
                SafeRelease(dsv);
                SafeRelease(rtv);
                return;
            }

            // Depth-test only against a depth target that matches the colour.
            bool useDepth = false;
            if (dsv)
            {
                ID3D11Resource* depthResource = nullptr;
                dsv->GetResource(&depthResource);
                ID3D11Texture2D* depthTexture = nullptr;
                if (depthResource)
                    depthResource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&depthTexture));
                SafeRelease(depthResource);
                if (depthTexture)
                {
                    D3D11_TEXTURE2D_DESC depthDesc = {};
                    depthTexture->GetDesc(&depthDesc);
                    useDepth = depthDesc.Width == desc.Width && depthDesc.Height == desc.Height &&
                               depthDesc.SampleDesc.Count == desc.SampleDesc.Count;
                }
                SafeRelease(depthTexture);
            }

            const bool ellipses = count > 0 || selfEdge != SpecialKind::None;
            const bool ellipseCopy = ellipses && EnsureCopy(desc.Width, desc.Height, rtvDesc.Format);
            if (meshCopy && !ellipseCopy)
            {
                SavedContextState saved(context);
                context->SetPredication(nullptr, FALSE);
                context->OMSetRenderTargets(0, nullptr, nullptr);
                RefractionMesh::CopyScene(context, texture, desc, rtvDesc.Format);
            }
            if (ellipseCopy)
            {
                SavedContextState saved(context);
                context->SetPredication(nullptr, FALSE);
                context->OMSetRenderTargets(0, nullptr, nullptr);
                if (meshCopy)
                    RefractionMesh::CopyScene(context, texture, desc, rtvDesc.Format);
                if (desc.SampleDesc.Count > 1)
                    context->ResolveSubresource(g_Runtime.copyTexture, 0, texture, 0, rtvDesc.Format);
                else
                    context->CopySubresourceRegion(g_Runtime.copyTexture, 0, 0, 0, 0, texture, 0, nullptr);
                context->OMSetRenderTargets(1, &rtv, useDepth ? dsv : nullptr);

                const FLOAT blendFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
                context->OMSetBlendState(g_Runtime.blendState, blendFactor, 0xFFFFFFFFu);
                context->OMSetDepthStencilState(useDepth ? g_Runtime.depthTested : g_Runtime.depthOff, 0);
                context->RSSetState(g_Runtime.rasterizerState);
                // The game's viewport stays: Ogre's NDC maps onto it.
                context->IASetInputLayout(nullptr);
                context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                context->VSSetShader(g_Runtime.vertexShader, nullptr, 0);
                context->GSSetShader(nullptr, nullptr, 0);
                context->HSSetShader(nullptr, nullptr, 0);
                context->DSSetShader(nullptr, nullptr, 0);
                context->PSSetShader(g_Runtime.pixelShader, nullptr, 0);
                context->VSSetConstantBuffers(0, 1, &g_Runtime.constants);
                context->PSSetConstantBuffers(0, 1, &g_Runtime.constants);
                context->PSSetShaderResources(0, 1, &g_Runtime.copySrv);
                context->PSSetSamplers(0, 1, &g_Runtime.sampler);

                const float time = SecondsNow();
                auto drawQuad = [&](const ScreenEllipse& ellipse, float shaderKind, float seed) {
                    DrawConstants constants = {};
                    constants.ellipse[0] = ellipse.centerX;
                    constants.ellipse[1] = ellipse.centerY;
                    constants.ellipse[2] = ellipse.radiusX;
                    constants.ellipse[3] = ellipse.radiusY;
                    constants.params[0] = shaderKind;
                    constants.params[1] = ellipse.strength;
                    constants.params[2] = time;
                    constants.params[3] = ellipse.depth;
                    constants.target[0] = 1.0f / static_cast<float>(desc.Width);
                    constants.target[1] = 1.0f / static_cast<float>(desc.Height);
                    constants.target[2] = static_cast<float>(desc.Width);
                    constants.target[3] = static_cast<float>(desc.Height);
                    constants.seed[0] = seed;
                    context->UpdateSubresource(g_Runtime.constants, 0, nullptr, &constants, 0, 0);
                    context->Draw(6, 0);
                };
                for (size_t i = 0; i < count; ++i)
                {
                    const UnitDraw& draw = draws[i];
                    if (!draw.forced && !RefractionPolicy::ShouldDraw(draw.kind, draw.friendly, draw.singlePlayer,
                                                                      draw.mpGateLift, useDepth))
                        continue;
                    drawQuad(draw.ellipse, RefractionPolicy::ShaderKind(draw.kind, false), draw.seed);
                }
                if (selfEdge != SpecialKind::None)
                {
                    // Whole viewport, no depth test: the cue sits on the
                    // screen edges and the shader leaves the centre alone.
                    ScreenEllipse screen;
                    screen.radiusX = 1.0f;
                    screen.radiusY = 1.0f;
                    screen.strength = 1.0f;
                    context->OMSetDepthStencilState(g_Runtime.depthOff, 0);
                    drawQuad(screen, RefractionPolicy::ShaderKind(selfEdge, true), 0.0f);
                }

                // Unbind the copy before the game's state comes back, so the
                // next frame's copy is not a read hazard.
                ID3D11ShaderResourceView* nullSrv = nullptr;
                context->PSSetShaderResources(0, 1, &nullSrv);

                static unsigned s_passLogs = 0;
                if (s_passLogs < 3)
                {
                    ++s_passLogs;
                    LogShimA(LogLevel::Info, kComponent,
                        "[DX11 Enhanced refraction] pass drew %u unit(s) selfEdge=%u meshCopy=%u %ux%u format=%u samples=%u depthTest=%u",
                        static_cast<unsigned>(count), static_cast<unsigned>(selfEdge), meshCopy ? 1u : 0u,
                        desc.Width, desc.Height, static_cast<unsigned>(rtvDesc.Format), desc.SampleDesc.Count,
                        useDepth ? 1u : 0u);
                }
            }

            SafeRelease(texture);
            SafeRelease(dsv);
            SafeRelease(rtv);
        }

        // ---- Ogre seam ------------------------------------------------------

        using FnRootSingleton = void*(__cdecl*)();
        using FnRootRenderSystem = void*(__thiscall*)(void*);
        using FnRenderSystemViewport = void*(__thiscall*)(void*);
        using FnRenderSystemGetDevice = void*(__thiscall*)(void*);
        using FnDeviceGetImmediateContext = ID3D11DeviceContext*(__thiscall*)(void*);
        using FnAddRenderQueueListener = void(__thiscall*)(void*, void*);
        using FnAddFrameListener = void(__thiscall*)(void*, void*);

        struct OgreApi
        {
            FnRootSingleton root = nullptr;
            FnRootRenderSystem renderSystem = nullptr;
            FnRenderSystemViewport currentViewport = nullptr;
            FnRenderSystemGetDevice getDevice = nullptr;
            FnDeviceGetImmediateContext getContext = nullptr;
            FnAddRenderQueueListener addListener = nullptr;
            FnAddRenderQueueListener removeListener = nullptr; // same signature
            FnAddFrameListener addFrameListener = nullptr;
        };
        OgreApi g_Ogre;
        uintptr_t g_RenderGlobalsSlot = 0;
        void* g_RegisteredSceneManager = nullptr;
        bool g_ListenerFailed = false;
        bool g_PassDoneThisFrame = false;
        // Set at each mission run-state edge (lifecycle_seams.cpp).
        std::atomic<bool> g_WorldChanged{ false };

        bool ResolveOgreApi()
        {
            HMODULE ogre = GetModuleHandleW(L"OgreMain.dll");
            HMODULE renderer = GetModuleHandleW(L"RenderSystem_Direct3D11.dll");
            g_RenderGlobalsSlot = EngineGlobals::RenderGlobals();
            if (!ogre || !renderer || !g_RenderGlobalsSlot)
                return false;
            g_Ogre.root = reinterpret_cast<FnRootSingleton>(GetProcAddress(ogre, "?getSingletonPtr@Root@Ogre@@SAPAV12@XZ"));
            g_Ogre.renderSystem = reinterpret_cast<FnRootRenderSystem>(
                GetProcAddress(ogre, "?getRenderSystem@Root@Ogre@@QAEPAVRenderSystem@2@XZ"));
            g_Ogre.currentViewport = reinterpret_cast<FnRenderSystemViewport>(
                GetProcAddress(ogre, "?_getViewport@RenderSystem@Ogre@@UAEPAVViewport@2@XZ"));
            g_Ogre.addListener = reinterpret_cast<FnAddRenderQueueListener>(
                GetProcAddress(ogre, "?addRenderQueueListener@SceneManager@Ogre@@UAEXPAVRenderQueueListener@2@@Z"));
            g_Ogre.removeListener = reinterpret_cast<FnAddRenderQueueListener>(
                GetProcAddress(ogre, "?removeRenderQueueListener@SceneManager@Ogre@@UAEXPAVRenderQueueListener@2@@Z"));
            g_Ogre.addFrameListener = reinterpret_cast<FnAddFrameListener>(
                GetProcAddress(ogre, "?addFrameListener@Root@Ogre@@QAEXPAVFrameListener@2@@Z"));
            g_Ogre.getDevice = reinterpret_cast<FnRenderSystemGetDevice>(
                GetProcAddress(renderer, "?_getDevice@D3D11RenderSystem@Ogre@@QAEAAVD3D11Device@2@XZ"));
            g_Ogre.getContext = reinterpret_cast<FnDeviceGetImmediateContext>(
                GetProcAddress(renderer, "?GetImmediateContext@D3D11Device@Ogre@@QAEPAUID3D11DeviceContext@@XZ"));
            return g_Ogre.root && g_Ogre.renderSystem && g_Ogre.currentViewport && g_Ogre.addListener &&
                   g_Ogre.getDevice && g_Ogre.getContext;
        }

        // Only called once IdentifyActiveRenderSystem() said Direct3D 11.
        ID3D11DeviceContext* QueryContextGuarded()
        {
            __try
            {
                void* root = g_Ogre.root();
                void* renderSystem = root ? g_Ogre.renderSystem(root) : nullptr;
                void* device = renderSystem ? g_Ogre.getDevice(renderSystem) : nullptr;
                return device ? g_Ogre.getContext(device) : nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        // RenderGlobals record: SceneManager at +0x08, main viewport at +0x1C
        // (the same reads the FXAA scene listener makes).
        bool IsMainViewportRendering()
        {
            __try
            {
                const uintptr_t record = *reinterpret_cast<const uintptr_t*>(g_RenderGlobalsSlot);
                if (!record)
                    return false;
                void* mainViewport = *reinterpret_cast<void* const*>(record + 0x1C);
                void* root = g_Ogre.root();
                void* renderSystem = root ? g_Ogre.renderSystem(root) : nullptr;
                return mainViewport && renderSystem && g_Ogre.currentViewport(renderSystem) == mainViewport;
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

        // Ogre::RenderQueueListener's five virtual slots (see the FXAA
        // SceneBoundaryListener, checked against the stock listeners).
        class SceneBoundaryListener
        {
        public:
            virtual ~SceneBoundaryListener() = default;
            virtual void preRenderQueues();
            virtual void postRenderQueues() {}
            virtual void renderQueueStarted(unsigned char queueGroup, const void*, bool&);
            virtual void renderQueueEnded(unsigned char, const void*, bool&) {}
        };
        SceneBoundaryListener g_Listener;

        // Opens the frame for the main viewport; other viewports (shadow
        // textures, previews) leave the flag alone.
        void SceneBoundaryListener::preRenderQueues()
        {
            if (g_RegisteredSceneManager && IsMainViewportRendering())
                g_PassDoneThisFrame = false;
        }

        void SceneBoundaryListener::renderQueueStarted(unsigned char queueGroup, const void*, bool&)
        {
            RunDx11EnhancedRefractionAtSceneBoundary(queueGroup);
        }

        void RemoveListenerGuarded(void* sceneManager)
        {
            if (!g_Ogre.removeListener)
                return;
            __try
            {
                g_Ogre.removeListener(sceneManager, &g_Listener);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        bool AddListenerGuarded(void* sceneManager)
        {
            __try
            {
                g_Ogre.addListener(sceneManager, &g_Listener);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool ProfileAllowsPass()
        {
            return RenderProfiles::Exports::GetEffectiveRenderProfile() == RenderProfiles::Abi::kProfileEnhanced;
        }

        void EnsureListener()
        {
            if (g_ListenerFailed)
                return;
            static int s_backend = 0;
            if (s_backend == 0 || s_backend == -1)
            {
                s_backend = RenderProfiles::IdentifyActiveRenderSystem();
                if (s_backend == 0 || s_backend == -1)
                    return;
                if (s_backend != 1)
                {
                    g_ListenerFailed = true;
                    LogShimA(LogLevel::Info, kComponent,
                        "[DX11 Enhanced refraction] renderer is not Direct3D 11 (backend=%d); refraction stays off", s_backend);
                    return;
                }
                if (!ResolveOgreApi())
                {
                    g_ListenerFailed = true;
                    LogShimA(LogLevel::Warn, kComponent,
                        "[DX11 Enhanced refraction] Ogre/D3D11 exports or RenderGlobals unavailable; refraction stays off");
                    return;
                }
            }
            void* sceneManager = ReadSceneManagerGuarded();
            if (!sceneManager)
                return;
            // A new world can bring a SceneManager at the old address, so the
            // mission seam forces a re-register too. Remove first: a no-op on
            // a fresh manager, and no duplicate entry on a surviving one.
            const bool worldChanged = g_WorldChanged.exchange(false, std::memory_order_acq_rel);
            if (sceneManager == g_RegisteredSceneManager && !worldChanged)
                return;
            RemoveListenerGuarded(sceneManager);
            if (!AddListenerGuarded(sceneManager))
            {
                g_ListenerFailed = true;
                g_RegisteredSceneManager = nullptr;
                LogShimA(LogLevel::Warn, kComponent,
                    "[DX11 Enhanced refraction] addRenderQueueListener faulted on SceneManager=0x%p; refraction stays off",
                    sceneManager);
                return;
            }
            g_RegisteredSceneManager = sceneManager;
            g_PassDoneThisFrame = false;
            LogShimA(LogLevel::Info, kComponent,
                "[DX11 Enhanced refraction] armed on SceneManager=0x%p: runs before render queue group %u on the main viewport, before FXAA",
                sceneManager, kSceneSeamGroup);
        }

        bool PassAllowed()
        {
            return g_Requested.load(std::memory_order_acquire) &&
                   !g_ShutdownRequested.load(std::memory_order_acquire) &&
                   !g_PermanentFault.load(std::memory_order_acquire);
        }

        // ---- mesh method driver ---------------------------------------------

        // Set at the mission run-state edges; the mesh method only runs while
        // a mission is started.
        bool g_MissionRunning = false;
        void* g_MeshListenerRoot = nullptr;

        // frameStarted runs after the sim frame (FUN_004db100 -> bridge update
        // FUN_00680bd0 re-sets each Entity's render queue group) and before
        // Ogre walks the scene, so the mesh group set here is the one the
        // frame renders with. Scene objects may be created and destroyed here
        // (the scene mutation drain uses the same point).
        // The lifecycle seam flips g_MissionRunning on the run-state edge to
        // Started; a launch that is already Started when the seam starts
        // watching (a direct .bzn launch) never sees that edge, so the live
        // run state counts too (gpu_skinning.cpp starts the same way).
        bool MissionRunningNow()
        {
            if (g_MissionRunning)
                return true;
            int state = 0;
            if (!Hooks::TryReadBzrRunState(state) || state != Hooks::kBzrRunStateStarted)
                return false;
            g_MissionRunning = true;
            LogShimA(LogLevel::Info, kComponent,
                "[DX11 Enhanced refraction] mission already running without a start edge; mesh method follows the run state");
            return true;
        }

        void MeshFrameStarted()
        {
            if (g_ShutdownRequested.load(std::memory_order_acquire))
                return;
            std::lock_guard<std::mutex> lock(g_RuntimeMutex);
            const bool enabled = PassAllowed() && MissionRunningNow() && g_RegisteredSceneManager && ProfileAllowsPass();
            if (!enabled)
            {
                RefractionMesh::Update(nullptr, 0, false);
                return;
            }
            static ClassifiedUnit s_units[kMaxClassifiedUnits];
            static RefractionMesh::Candidate s_candidates[kMaxClassifiedUnits];
            SpecialKind selfEdge = SpecialKind::None;
            ClassifyContext context;
            const size_t count = ClassifyUnits(s_units, kMaxClassifiedUnits, selfEdge, context);
            for (size_t i = 0; i < count; ++i)
            {
                s_candidates[i].object = s_units[i].object;
                s_candidates[i].kind = s_units[i].kind;
                s_candidates[i].seed = s_units[i].seed;
            }
            RefractionMesh::Update(s_candidates, count, true);
            // One line per run if units qualify but none took the mesh path,
            // so a silent ellipse fallback shows up in the log.
            static bool s_fallbackLogged = false;
            if (count > 0 && !RefractionMesh::WantsSceneCopy() && !s_fallbackLogged)
            {
                s_fallbackLogged = true;
                LogShimA(LogLevel::Info, kComponent,
                    "[DX11 Enhanced refraction] %u unit(s) qualify but none is on the mesh method; ellipse fallback",
                    static_cast<unsigned>(count));
            }
        }

        void MeshFrameEnded()
        {
            if (g_ShutdownRequested.load(std::memory_order_acquire))
                return;
            std::lock_guard<std::mutex> lock(g_RuntimeMutex);
            RefractionMesh::FrameEnded();
        }

        // Ogre::FrameListener, laid out to its vtable: frameStarted,
        // frameRenderingQueued, frameEnded, virtual destructor (as
        // local_damage.cpp).
        class MeshFrameListener
        {
        public:
            virtual bool frameStarted(const void*)
            {
                MeshFrameStarted();
                return true;
            }
            virtual bool frameRenderingQueued(const void*) { return true; }
            virtual bool frameEnded(const void*)
            {
                MeshFrameEnded();
                return true;
            }
            virtual ~MeshFrameListener() = default;
        };
        MeshFrameListener g_MeshListener;

        bool AddFrameListenerGuarded(void* root)
        {
            __try
            {
                g_Ogre.addFrameListener(root, &g_MeshListener);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void* RootGuarded()
        {
            __try
            {
                return g_Ogre.root ? g_Ogre.root() : nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        // Once per Ogre Root, after the seam listener is armed.
        void EnsureMeshFrameListener()
        {
            if (!g_RegisteredSceneManager || !g_Ogre.addFrameListener)
                return;
            void* root = RootGuarded();
            if (!root || root == g_MeshListenerRoot)
                return;
            if (!AddFrameListenerGuarded(root))
                return;
            g_MeshListenerRoot = root;
            LogShimA(LogLevel::Info, kComponent,
                "[DX11 Enhanced refraction] mesh method armed: frameStarted listener on Root=0x%p, mesh group %u",
                root, RefractionPolicy::kMeshRenderQueueGroup);
        }
    }

    void RunDx11EnhancedRefractionAtSceneBoundary(unsigned queueGroup)
    {
        if (queueGroup < kSceneSeamGroup || g_PassDoneThisFrame || !g_RegisteredSceneManager ||
            !PassAllowed() || !IsMainViewportRendering())
            return;
        g_PassDoneThisFrame = true;
        if (!ProfileAllowsPass())
            return;

        FrameBridge::CameraSnapshot camera{};
        if (!FrameBridge::ObserveViewportCamera(camera))
            return;
        std::lock_guard<std::mutex> lock(g_RuntimeMutex);
        if (!PassAllowed())
            return;
        UnitDraw draws[kMaxUnits];
        SpecialKind selfEdge = SpecialKind::None;
        const size_t count = GatherUnits(camera, draws, kMaxUnits, selfEdge);
        const bool meshCopy = RefractionMesh::WantsSceneCopy();
        if (count == 0 && selfEdge == SpecialKind::None && !meshCopy)
            return;

        ID3D11DeviceContext* context = QueryContextGuarded();
        if (!context || !EnsureDeviceResources(context))
            return;
        DrawUnits(draws, count, selfEdge, meshCopy);
    }

    void Dx11EnhancedRefractionNotifyMissionRunStateChanged(bool running)
    {
        g_WorldChanged.store(true, std::memory_order_release);
        std::lock_guard<std::mutex> lock(g_RuntimeMutex);
        g_MissionRunning = running;
        // Mission end: the debrief still renders this world, so the units get
        // their materials back and the shells go. Mission start: whatever the
        // last world left is forgotten untouched.
        if (running)
            RefractionMesh::ForgetAll("mission start");
        else
            RefractionMesh::RestoreAll("mission end");
    }

    void Dx11EnhancedRefractionNotifySceneEntitiesDestroying(void* sceneManager)
    {
        std::lock_guard<std::mutex> lock(g_RuntimeMutex);
        RefractionMesh::SceneTeardown(sceneManager);
    }

    void Dx11EnhancedRefractionRenderFrameTick()
    {
        if (g_FlagTraceRequested)
            TraceSpecialFlags();
        if (PassAllowed())
        {
            EnsureListener();
            EnsureMeshFrameListener();
        }
    }

    void InitializeDx11EnhancedRefraction()
    {
        const bool requested = DiagnosticSwitch::Requested(kEnvironmentSwitch, kIniSection, kIniKey);
        g_Requested.store(requested, std::memory_order_release);
        g_ShutdownRequested.store(false, std::memory_order_release);
        char traceValue[8] = {};
        const DWORD traceLength = GetEnvironmentVariableA(kFlagTraceSwitch, traceValue, sizeof(traceValue));
        g_FlagTraceRequested = traceLength == 1 && traceValue[0] == '1';
        char forceValue[16] = {};
        GetEnvironmentVariableA("OPENSHIM_DX11_ENHANCED_REFRACTION_DEBUG_FORCE", forceValue, sizeof(forceValue));
        g_DebugForceKind = _stricmp(forceValue, "cloak") == 0 ? SpecialKind::Cloak
                         : _stricmp(forceValue, "red") == 0   ? SpecialKind::RedField
                                                              : SpecialKind::None;
        g_DebugForceSelfKind = _stricmp(forceValue, "selfcloak") == 0 ? SpecialKind::Cloak
                             : _stricmp(forceValue, "selfred") == 0   ? SpecialKind::RedField
                                                                      : SpecialKind::None;
        if (requested && g_DebugForceSelfKind != SpecialKind::None)
            LogShimA(LogLevel::Warn, kComponent,
                "[DX11 Enhanced refraction] DEBUG_FORCE=%s: own craft drawn as if that special were active",
                forceValue);
        if (requested && g_DebugForceKind != SpecialKind::None)
            LogShimA(LogLevel::Warn, kComponent,
                "[DX11 Enhanced refraction] DEBUG_FORCE=%s: every non-player unit drawn as that kind; flags and visibility rule ignored (own craft keeps its real flags)",
                forceValue);
        if (requested)
            LogShimA(LogLevel::Info, kComponent,
                "[DX11 Enhanced refraction] requested; waits for Direct3D 11 with the Enhanced profile (flag word: %s+0x%X)",
                kSpecialFlagsOnObj76 ? "obj76" : "GameObject", static_cast<unsigned>(kSpecialFlagsOffset));
        if (g_FlagTraceRequested)
            LogShimA(LogLevel::Info, kComponent,
                "[REFRACT-FLAGS] trace armed: logs GameObject+0x14 and obj76+0x14 changes of bits 0x%08X/0x%08X",
                RefractionPolicy::kImageRefractActiveBits, RefractionPolicy::kRadarDamperActiveBits);
    }

    void ShutdownDx11EnhancedRefraction()
    {
        g_Requested.store(false, std::memory_order_release);
        g_ShutdownRequested.store(true, std::memory_order_release);
        std::lock_guard<std::mutex> lock(g_RuntimeMutex);
        // Forget only: Ogre may already be gone. The scene teardown hook
        // destroyed the shells before the world's Entities were freed.
        RefractionMesh::Shutdown();
        g_Runtime.Reset();
        if (g_D3DCompilerModule)
        {
            FreeLibrary(g_D3DCompilerModule);
            g_D3DCompilerModule = nullptr;
            g_D3DCompile = nullptr;
        }
    }
}
