// dx11_soft_particles.cpp
//
// Soft particles for DX11 Enhanced ([DX11Enhanced] SoftParticles,
// include/dx11_soft_particles.h). Render-only.
//
// Shaders: at frame start (outside any render traversal) the HLSL4 delegates
// of the sprite pixel shaders, Effect_fragmentHLSL4 (stock) and
// CR_Effect_fragmentHLSL4 (Campaign Reimagined), get a fade that scales the
// sprite's alpha by how far it sits in front of the scene depth
// (SoftParticles::PatchEffectFragmentSource), and are reloaded. Ogre 1.10
// keys its microcode cache by program name, so the entry is dropped before
// the reload (or the stock microcode would come back) and again after it, so
// the patched microcode is never saved under the stock name. A compile error
// restores the stock source. A mod's programs are re-parsed on mission load,
// so the check repeats on each mission edge and every few seconds.
//
// Depth: in the scene pass (the first pass of a frame that renders the main
// camera, not reflected; see dx11_ssao.cpp), when render queue group 50
// (world sprites) starts, the bound DSV's texture is copied into an owned
// typeless twin, and that view plus a small parameter texture (projection
// terms, fade distance, clear depth) go to PS t37/t38. MSAA depth is first
// reduced to sample 0 in an R32F texture by a compute pass. The slots are
// unbound when the screen-space groups (60+) start, at the end of the pass and
// at the start of every other pass, where the patched shader then draws
// exactly like the stock one.
//
// Blend mode: the fog correction differs for alpha-blended and additive
// sprites, which share one shader. A RenderObjectListener binds t40 before each
// alpha-blended draw of those groups and unbinds it for the rest (#1754).
//
// Fails closed: a non-D3D11 renderer, a non-Enhanced profile, an unsupported
// depth buffer or camera, or a shader that does not match the expected text
// leaves the slots unbound or the shader stock, and logs one line why.
#include "dx11_soft_particles.h"
#include "dx11_soft_particles_policy.h"
#include "dx11_volumetric_fog.h"

#include "bzr_hooks_internal.h"
#include "diagnostic_switch.h"
#include "engine_globals.h"
#include "frame_bridge_camera.h"
#include "frame_bridge_camera_observer.h"
#include "render_profile.h"
#include "render_profile_runtime.h"
#include "shim_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include "d3d_compile_cache.h"
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace BZROpenShim
{
    namespace
    {
        using Microsoft::WRL::ComPtr;
        namespace Soft = SoftParticles;

        constexpr char kComponent[] = "dx11-soft-particles";
        constexpr char kIniSection[] = "DX11Enhanced";
        constexpr char kIniKey[] = "SoftParticles";
        constexpr const char* kTargetPrograms[] = { "Effect_fragmentHLSL4", "CR_Effect_fragmentHLSL4",
                                                    "OSE_Compat_Effect_fragment" };
        constexpr size_t kCompatTarget = 2; // PatchCompatSource; the others PatchEffectFragmentSource
        constexpr size_t kTargetCount = sizeof(kTargetPrograms) / sizeof(kTargetPrograms[0]);
        constexpr char kProgramTarget[] = "ps_4_0";
        // Re-check the shaders this often (frames) besides each mission edge.
        constexpr unsigned kProgramCheckInterval = 300;
        // While a declared shader is not loaded yet: the compat one loads
        // when the first mod sprite is drawn, often mid-mission.
        constexpr unsigned kUnloadedCheckInterval = 30;

        constexpr char kResolveShader[] = R"(
Texture2DMS<float> depthInput : register(t0);
RWTexture2D<float> depthOutput : register(u0);
cbuffer Parameters : register(b0) { uint4 dims; };
[numthreads(8, 8, 1)]
void ResolveMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= dims.x || id.y >= dims.y)
        return;
    depthOutput[id.xy] = depthInput.Load(int2(id.xy), 0);
}
)";

        // ---- Ogre access ---------------------------------------------------

        using FnRootSingleton = void*(__cdecl*)();
        using FnRootRenderSystem = void*(__thiscall*)(void*);
        using FnRenderSystemViewport = void*(__thiscall*)(void*);
        using FnRenderSystemGetDevice = void*(__thiscall*)(void*);
        using FnDeviceGetImmediateContext = ID3D11DeviceContext*(__thiscall*)(void*);
        using FnRenderQueueListener = void(__thiscall*)(void*, void*);
        using FnRenderObjectListener = void(__thiscall*)(void*, void*);
        using FnPassBlendFactor = int(__thiscall*)(const void*);
        using FnPassDepthWrite = bool(__thiscall*)(const void*);
        using FnViewportCamera = void*(__thiscall*)(void*);
        using FnRootFrameNumber = unsigned long(__thiscall*)(void*);
        using FnFrustumReflected = bool(__thiscall*)(void*);

        struct SharedPtr
        {
            void* rep = nullptr;
            void* info = nullptr;
        };
        using FnManagerSingleton = void*(__cdecl*)();
        using FnGetProgramByName = SharedPtr*(__thiscall*)(void*, SharedPtr*, const std::string&, const std::string&);
        using FnGetSource = const std::string&(__thiscall*)(void*);
        using FnSetSource = void(__thiscall*)(void*, const std::string&);
        using FnBool = bool(__thiscall*)(void*);
        using FnReload = void(__thiscall*)(void*, int);
        using FnRemoveMicrocode = void(__thiscall*)(void*, const std::string&);
        // Ogre::SharedPtrInfo::useCount in the shipped OgreMain.dll (see
        // gpu_skinning.cpp), not the header's +4.
        constexpr size_t kSharedPtrUseCountOffset = 0x14;

        struct OgreApi
        {
            FnRootSingleton root = nullptr;
            FnRootRenderSystem renderSystem = nullptr;
            FnRenderSystemViewport currentViewport = nullptr;
            FnViewportCamera viewportCamera = nullptr;
            FnRootFrameNumber nextFrameNumber = nullptr;
            FnFrustumReflected isReflected = nullptr;
            FnRenderSystemGetDevice getDevice = nullptr;
            FnDeviceGetImmediateContext getContext = nullptr;
            FnRenderQueueListener addListener = nullptr;
            FnRenderQueueListener removeListener = nullptr;
            // Optional: without all five, every sprite gets the additive fog correction.
            FnRenderObjectListener addObjectListener = nullptr;
            FnRenderObjectListener removeObjectListener = nullptr;
            FnPassBlendFactor sourceBlend = nullptr;
            FnPassBlendFactor destBlend = nullptr;
            FnPassDepthWrite depthWrite = nullptr;
            FnManagerSingleton programManager = nullptr;
            FnGetProgramByName getProgramByName = nullptr;
            FnGetSource getSource = nullptr;
            FnSetSource setSource = nullptr;
            FnBool hasCompileError = nullptr;
            FnBool isLoaded = nullptr;
            FnReload reload = nullptr;
            FnManagerSingleton gpuProgramManager = nullptr;
            FnRemoveMicrocode removeMicrocode = nullptr;
        };

        struct Runtime
        {
            ComPtr<ID3D11Device> device;
            ComPtr<ID3D11DeviceContext> context;
            ComPtr<ID3D11Texture2D> paramsTexture;
            ComPtr<ID3D11ShaderResourceView> paramsSrv;
            ComPtr<ID3D11SamplerState> froxelSampler;
            // The froxel volume the params texture was last written for (a
            // reference, so a nested-pass rebind binds the same one); null
            // when that texel's fog intensity is 0.
            ComPtr<ID3D11ShaderResourceView> froxelSrv;
            ComPtr<ID3D11Buffer> constants;
            ComPtr<ID3D11ComputeShader> resolveShader;
            D3D11_TEXTURE2D_DESC depthDesc{};
            ComPtr<ID3D11Texture2D> depthCopy;
            ComPtr<ID3D11ShaderResourceView> depthCopySrv;
            ComPtr<ID3D11Texture2D> resolved;
            ComPtr<ID3D11ShaderResourceView> resolvedSrv;
            ComPtr<ID3D11UnorderedAccessView> resolvedUav;
            bool failed = false;

            void ReleaseSized()
            {
                depthDesc = {};
                depthCopy.Reset(); depthCopySrv.Reset();
                resolved.Reset(); resolvedSrv.Reset(); resolvedUav.Reset();
            }
            void Reset()
            {
                ReleaseSized();
                resolveShader.Reset(); constants.Reset();
                paramsSrv.Reset(); paramsTexture.Reset(); froxelSampler.Reset(); froxelSrv.Reset();
                context.Reset(); device.Reset();
                failed = false;
            }
        };

        // The pass runs for SoftParticles (the depth fade) or VolumetricFog
        // (the sprite fog scale, #1707); g_FadeRequested is SoftParticles.
        std::atomic<bool> g_Requested{ false };
        std::atomic<bool> g_FadeRequested{ false };
        std::atomic<bool> g_ShutdownRequested{ false };
        std::atomic<bool> g_WorldChanged{ false };
        std::atomic<bool> g_ProgramCheckDue{ true };
        OgreApi g_Ogre;
        bool g_ApiResolved = false, g_ApiAvailable = false;
        uintptr_t g_RenderGlobalsSlot = 0;
        Runtime g_Runtime;
        void* g_RegisteredSceneManager = nullptr;
        bool g_ListenerFailed = false;
        bool g_Bound = false;
        // What t38/t40 are bound for right now; Additive is what Bind() sets.
        Soft::SpriteBlend g_BoundBlend = Soft::SpriteBlend::Additive;
        bool g_LoggedAlphaBlend = false;
        // Set while the scene pass is between group 50 and the screen-space
        // groups, so a nested pass that unbinds can be undone.
        bool g_SceneSpritesActive = false;
        bool g_SceneDoneThisFrame = false;
        bool g_InScenePass = false;
        unsigned long g_SceneFrame = ~0ul;
        constexpr unsigned kMaxPassDepth = 8;
        bool g_PassStack[kMaxPassDepth] = {};
        unsigned g_PassDepth = 0;
        unsigned g_FramesSinceProgramCheck = 0;
        bool g_ProgramAwaitingLoad = false;
        bool g_ProgramFailed[kTargetCount] = {};
        bool g_ProgramPatchLogged[kTargetCount] = {};
        bool g_LoggedBound = false;
        unsigned g_LoggedStandby = 0;
        HMODULE g_CompilerModule = nullptr;
        decltype(&D3DCompile) g_Compile = nullptr;
        bool g_CompilerTried = false;

        enum class Standby : unsigned
        {
            NotDirect3D11,
            NotEnhancedProfile,
            NoCamera,
            ProjectionNotPerspective,
            NoDepthBound,
            UnsupportedDepth,
            ResourceFailure,
        };

        const char* Describe(Standby reason)
        {
            switch (reason)
            {
            case Standby::NotDirect3D11: return "the renderer is not Direct3D 11";
            case Standby::NotEnhancedProfile: return "the render profile is not Enhanced";
            case Standby::NoCamera: return "no main camera";
            case Standby::ProjectionNotPerspective: return "the main camera's projection is not a recognized perspective";
            case Standby::NoDepthBound: return "no depth buffer is bound in the scene pass";
            case Standby::UnsupportedDepth: return "the scene depth buffer has an unsupported layout";
            case Standby::ResourceFailure: return "creating the depth copy resources failed";
            }
            return "unknown";
        }

        void LogStandby(Standby reason, const char* detail = nullptr)
        {
            const unsigned bit = 1u << static_cast<unsigned>(reason);
            if (g_LoggedStandby & bit)
                return;
            g_LoggedStandby |= bit;
            LogShimA(LogLevel::Info, kComponent, "[SOFTPART] SoftParticles requested but does nothing: %s%s%s",
                Describe(reason), detail ? " - " : "", detail ? detail : "");
        }

        bool PassAllowed()
        {
            return g_Requested.load(std::memory_order_acquire) && !g_ShutdownRequested.load(std::memory_order_acquire);
        }

        bool ProfileIsEnhanced()
        {
            return RenderProfiles::Exports::GetEffectiveRenderProfile() == RenderProfiles::Abi::kProfileEnhanced;
        }

#define OS_STR "?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@"
        bool ResolveOgreApi()
        {
            if (g_ApiResolved)
                return g_ApiAvailable;
            g_ApiResolved = true;
            HMODULE ogre = GetModuleHandleW(L"OgreMain.dll");
            HMODULE renderer = GetModuleHandleW(L"RenderSystem_Direct3D11.dll");
            g_RenderGlobalsSlot = EngineGlobals::RenderGlobals();
            if (!ogre || !renderer || !g_RenderGlobalsSlot)
                return false;
            auto proc = [ogre](const char* name) { return GetProcAddress(ogre, name); };
            OgreApi& o = g_Ogre;
            o.root = reinterpret_cast<FnRootSingleton>(proc("?getSingletonPtr@Root@Ogre@@SAPAV12@XZ"));
            o.renderSystem = reinterpret_cast<FnRootRenderSystem>(proc("?getRenderSystem@Root@Ogre@@QAEPAVRenderSystem@2@XZ"));
            o.currentViewport = reinterpret_cast<FnRenderSystemViewport>(proc("?_getViewport@RenderSystem@Ogre@@UAEPAVViewport@2@XZ"));
            o.viewportCamera = reinterpret_cast<FnViewportCamera>(proc("?getCamera@Viewport@Ogre@@QBEPAVCamera@2@XZ"));
            o.nextFrameNumber = reinterpret_cast<FnRootFrameNumber>(proc("?getNextFrameNumber@Root@Ogre@@QBEKXZ"));
            o.isReflected = reinterpret_cast<FnFrustumReflected>(proc("?isReflected@Frustum@Ogre@@UBE_NXZ"));
            o.addListener = reinterpret_cast<FnRenderQueueListener>(
                proc("?addRenderQueueListener@SceneManager@Ogre@@UAEXPAVRenderQueueListener@2@@Z"));
            o.removeListener = reinterpret_cast<FnRenderQueueListener>(
                proc("?removeRenderQueueListener@SceneManager@Ogre@@UAEXPAVRenderQueueListener@2@@Z"));
            o.getDevice = reinterpret_cast<FnRenderSystemGetDevice>(
                GetProcAddress(renderer, "?_getDevice@D3D11RenderSystem@Ogre@@QAEAAVD3D11Device@2@XZ"));
            o.getContext = reinterpret_cast<FnDeviceGetImmediateContext>(
                GetProcAddress(renderer, "?GetImmediateContext@D3D11Device@Ogre@@QAEPAUID3D11DeviceContext@@XZ"));
            o.programManager = reinterpret_cast<FnManagerSingleton>(
                proc("?getSingletonPtr@HighLevelGpuProgramManager@Ogre@@SAPAV12@XZ"));
            o.getProgramByName = reinterpret_cast<FnGetProgramByName>(proc(
                "?getByName@HighLevelGpuProgramManager@Ogre@@QAE?AV?$SharedPtr@VHighLevelGpuProgram@Ogre@@@2@ABV" OS_STR "0@Z"));
            o.getSource = reinterpret_cast<FnGetSource>(proc("?getSource@GpuProgram@Ogre@@UBEABV" OS_STR "XZ"));
            o.setSource = reinterpret_cast<FnSetSource>(proc("?setSource@GpuProgram@Ogre@@UAEXABV" OS_STR "@Z"));
            o.hasCompileError = reinterpret_cast<FnBool>(proc("?hasCompileError@GpuProgram@Ogre@@UBE_NXZ"));
            o.isLoaded = reinterpret_cast<FnBool>(proc("?isLoaded@Resource@Ogre@@UBE_NXZ"));
            o.reload = reinterpret_cast<FnReload>(proc("?reload@Resource@Ogre@@UAEXW4LoadingFlags@12@@Z"));
            o.gpuProgramManager = reinterpret_cast<FnManagerSingleton>(proc("?getSingletonPtr@GpuProgramManager@Ogre@@SAPAV12@XZ"));
            o.removeMicrocode = reinterpret_cast<FnRemoveMicrocode>(
                proc("?removeMicrocodeFromCache@GpuProgramManager@Ogre@@UAEXABV" OS_STR "@Z"));
            o.addObjectListener = reinterpret_cast<FnRenderObjectListener>(
                proc("?addRenderObjectListener@SceneManager@Ogre@@UAEXPAVRenderObjectListener@2@@Z"));
            o.removeObjectListener = reinterpret_cast<FnRenderObjectListener>(
                proc("?removeRenderObjectListener@SceneManager@Ogre@@UAEXPAVRenderObjectListener@2@@Z"));
            o.sourceBlend = reinterpret_cast<FnPassBlendFactor>(
                proc("?getSourceBlendFactor@Pass@Ogre@@QBE?AW4SceneBlendFactor@2@XZ"));
            o.destBlend = reinterpret_cast<FnPassBlendFactor>(
                proc("?getDestBlendFactor@Pass@Ogre@@QBE?AW4SceneBlendFactor@2@XZ"));
            o.depthWrite = reinterpret_cast<FnPassDepthWrite>(proc("?getDepthWriteEnabled@Pass@Ogre@@QBE_NXZ"));
            g_ApiAvailable = o.root && o.renderSystem && o.currentViewport && o.viewportCamera && o.nextFrameNumber &&
                             o.isReflected && o.addListener && o.removeListener && o.getDevice && o.getContext &&
                             o.programManager && o.getProgramByName && o.getSource && o.setSource &&
                             o.hasCompileError && o.isLoaded && o.reload && o.gpuProgramManager && o.removeMicrocode;
            return g_ApiAvailable;
        }
#undef OS_STR

        // ---- shader patch (frame start) ------------------------------------

        // Drops a reference the caller owns. Never drops the last one, so it
        // cannot free; an object that would need freeing is leaked instead.
        void Release(SharedPtr& pointer)
        {
            if (pointer.rep && pointer.info)
            {
                auto* count = reinterpret_cast<volatile LONG*>(
                    reinterpret_cast<uint8_t*>(pointer.info) + kSharedPtrUseCountOffset);
                if (InterlockedCompareExchange(count, 0, 0) > 1)
                    InterlockedDecrement(count);
            }
            pointer = {};
        }

        void DropMicrocode(const std::string& key)
        {
            void* manager = g_Ogre.gpuProgramManager();
            if (manager)
                g_Ogre.removeMicrocode(manager, key);
        }

        // Ogre reports compile errors through hasCompileError (loadHighLevel
        // catches them); anything thrown is caught by the caller.
        void PatchProgram(size_t index)
        {
            const std::string name = kTargetPrograms[index];
            void* manager = g_Ogre.programManager();
            if (!manager)
                return;
            SharedPtr program;
            g_Ogre.getProgramByName(manager, &program, name, std::string("Autodetect"));
            // Only a loaded program: Resource::reload does nothing otherwise,
            // and its later first load would save the patched microcode under
            // the stock name. Not loaded yet: the next re-check gets it.
            if (!program.rep || !g_Ogre.isLoaded(program.rep))
            {
                if (program.rep)
                    g_ProgramAwaitingLoad = true;
                Release(program);
                return; // not declared (CR's program without CR) or not loaded yet
            }
            const std::string stock = g_Ogre.getSource(program.rep);
            std::string patched;
            const Soft::PatchResult result = index == kCompatTarget
                ? Soft::PatchCompatSource(stock, patched)
                : Soft::PatchEffectFragmentSource(stock, patched);
            if (result != Soft::PatchResult::Patched)
            {
                if (result == Soft::PatchResult::AnchorMissing && !g_ProgramPatchLogged[index])
                {
                    g_ProgramPatchLogged[index] = true;
                    LogShimA(LogLevel::Warn, kComponent,
                        "[SOFTPART] %s left stock: its source does not have the expected effect_fragment text (%u bytes)",
                        name.c_str(), static_cast<unsigned>(stock.size()));
                }
                Release(program);
                return;
            }
            const std::string key = Soft::MicrocodeCacheKey(name, kProgramTarget);
            DropMicrocode(key);
            g_Ogre.setSource(program.rep, patched);
            bool threw = false;
            try
            {
                g_Ogre.reload(program.rep, 0);
            }
            catch (...)
            {
                threw = true;
            }
            if (threw || g_Ogre.hasCompileError(program.rep))
            {
                g_ProgramFailed[index] = true;
                DropMicrocode(key);
                g_Ogre.setSource(program.rep, stock);
                g_Ogre.reload(program.rep, 0);
                LogShimA(LogLevel::Error, kComponent,
                    "[SOFTPART] %s: the patched shader %s; stock source restored (%s)",
                    name.c_str(), threw ? "threw on reload" : "failed to compile", g_Ogre.hasCompileError(program.rep) ? "stock reload also failed" : "stock reloaded");
                Release(program);
                return;
            }
            // Never leave the patched microcode in the cache under the stock name.
            DropMicrocode(key);
            Release(program);
            LogShimA(LogLevel::Info, kComponent, "[SOFTPART] %s patched and reloaded (soft fade over %.1f m)",
                name.c_str(), Soft::kFadeDistance);
        }

        void PatchPrograms()
        {
            g_ProgramAwaitingLoad = false;
            for (size_t i = 0; i < kTargetCount; ++i)
            {
                if (g_ProgramFailed[i])
                    continue;
                try
                {
                    PatchProgram(i);
                }
                catch (...)
                {
                    g_ProgramFailed[i] = true;
                    LogShimA(LogLevel::Error, kComponent, "[SOFTPART] %s: Ogre threw while patching; left as is",
                        kTargetPrograms[i]);
                }
            }
        }

        // ---- D3D ----------------------------------------------------------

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

        void SetSpriteBlend(ID3D11DeviceContext* context, Soft::SpriteBlend blend)
        {
            if (!context || blend == g_BoundBlend)
                return;
            // No parameters at t38: the shader draws like the stock one.
            ID3D11ShaderResourceView* params = g_Runtime.paramsSrv.Get();
            ID3D11ShaderResourceView* main = blend != Soft::SpriteBlend::None ? params : nullptr;
            ID3D11ShaderResourceView* alpha = blend == Soft::SpriteBlend::Alpha ? params : nullptr;
            context->PSSetShaderResources(Soft::kParamsSlot, 1, &main);
            context->PSSetShaderResources(Soft::kAlphaBlendSlot, 1, &alpha);
            g_BoundBlend = blend;
        }

        void Unbind(ID3D11DeviceContext* context)
        {
            if (!g_Bound || !context)
                return;
            SetSpriteBlend(context, Soft::SpriteBlend::Additive);
            ID3D11ShaderResourceView* nulls[Soft::kBoundSlots] = {};
            context->PSSetShaderResources(Soft::kDepthSlot, Soft::kBoundSlots, nulls);
            ID3D11SamplerState* noSampler = nullptr;
            context->PSSetSamplers(Soft::kFroxelSamplerSlot, 1, &noSampler);
            g_Bound = false;
        }

        // After a device reset the fog module can still hold the old device's
        // volume until its next render: never bind that on the new device.
        bool SameDevice(ID3D11ShaderResourceView* srv)
        {
            if (!srv || !g_Runtime.device)
                return false;
            ComPtr<ID3D11Device> owner;
            srv->GetDevice(owner.GetAddressOf());
            return owner.Get() == g_Runtime.device.Get();
        }

        // froxelSrv may be null (no fog volume): the params then hold a zero
        // fog intensity and the shader skips the fog scale.
        void Bind(ID3D11DeviceContext* context)
        {
            ID3D11ShaderResourceView* froxels = g_Runtime.froxelSrv.Get();
            ID3D11ShaderResourceView* depth =
                g_Runtime.resolvedSrv ? g_Runtime.resolvedSrv.Get() : g_Runtime.depthCopySrv.Get();
            if (!context || !depth || !g_Runtime.paramsSrv)
                return;
            ID3D11ShaderResourceView* views[Soft::kBoundSlots] = { depth, g_Runtime.paramsSrv.Get(), froxels };
            context->PSSetShaderResources(Soft::kDepthSlot, Soft::kBoundSlots, views);
            ID3D11SamplerState* sampler = g_Runtime.froxelSampler.Get();
            context->PSSetSamplers(Soft::kFroxelSamplerSlot, 1, &sampler);
            g_Bound = true;
        }

        bool EnsureDevice(ID3D11DeviceContext* context)
        {
            ComPtr<ID3D11Device> device;
            context->GetDevice(&device);
            if (!device)
                return false;
            if (device->GetDeviceRemovedReason() != S_OK)
            {
                g_Runtime.Reset();
                g_Bound = false;
                g_BoundBlend = Soft::SpriteBlend::Additive;
                return false;
            }
            if (g_Runtime.device.Get() == device.Get() && g_Runtime.context.Get() == context)
                return !g_Runtime.failed;
            g_Runtime.Reset();
            g_Bound = false;
            g_BoundBlend = Soft::SpriteBlend::Additive;
            g_Runtime.device = device;
            g_Runtime.context = context;
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = Soft::kParamsTexels;
            desc.Height = 1;
            desc.MipLevels = 1;
            desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_DYNAMIC;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            D3D11_SAMPLER_DESC sampler{};
            sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
            sampler.MaxLOD = D3D11_FLOAT32_MAX;
            const bool ok = SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &g_Runtime.paramsTexture)) &&
                            SUCCEEDED(device->CreateShaderResourceView(g_Runtime.paramsTexture.Get(), nullptr, &g_Runtime.paramsSrv)) &&
                            SUCCEEDED(device->CreateSamplerState(&sampler, &g_Runtime.froxelSampler));
            if (!ok)
            {
                g_Runtime.failed = true;
                LogStandby(Standby::ResourceFailure, "parameter texture");
            }
            return ok;
        }

        bool DepthFormats(DXGI_FORMAT format, DXGI_FORMAT& copyFormat, DXGI_FORMAT& viewFormat)
        {
            switch (format)
            {
            case DXGI_FORMAT_D24_UNORM_S8_UINT:
            case DXGI_FORMAT_R24G8_TYPELESS:
                copyFormat = DXGI_FORMAT_R24G8_TYPELESS;
                viewFormat = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
                return true;
            case DXGI_FORMAT_D32_FLOAT:
            case DXGI_FORMAT_R32_TYPELESS:
                copyFormat = DXGI_FORMAT_R32_TYPELESS;
                viewFormat = DXGI_FORMAT_R32_FLOAT;
                return true;
            default:
                return false;
            }
        }

        bool CompileResolve()
        {
            if (g_Runtime.resolveShader)
                return true;
            if (!g_Compile && !g_CompilerTried)
            {
                g_CompilerTried = true;
                g_CompilerModule = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
                g_Compile = g_CompilerModule
                    ? reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(g_CompilerModule, "D3DCompile"))
                    : nullptr;
            }
            if (!g_Compile)
                return false;
            ComPtr<ID3DBlob> bytecode, errors;
            const HRESULT hr = CompileHlslCached(kResolveShader, std::strlen(kResolveShader), "dx11_soft_particles",
                nullptr, "ResolveMain", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                &bytecode, &errors);
            if (FAILED(hr))
            {
                LogShimA(LogLevel::Error, kComponent, "[SOFTPART] depth resolve compile failed hr=0x%08X",
                    static_cast<unsigned>(hr));
                return false;
            }
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = 16;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            return SUCCEEDED(g_Runtime.device->CreateComputeShader(
                       bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr, &g_Runtime.resolveShader)) &&
                   SUCCEEDED(g_Runtime.device->CreateBuffer(&desc, nullptr, &g_Runtime.constants));
        }

        bool EnsureSized(const D3D11_TEXTURE2D_DESC& source, DXGI_FORMAT copyFormat, DXGI_FORMAT viewFormat)
        {
            const D3D11_TEXTURE2D_DESC& d = g_Runtime.depthDesc;
            if (g_Runtime.depthCopy && d.Width == source.Width && d.Height == source.Height &&
                d.Format == source.Format && d.SampleDesc.Count == source.SampleDesc.Count &&
                d.SampleDesc.Quality == source.SampleDesc.Quality)
                return true;
            g_Runtime.ReleaseSized();
            ID3D11Device* device = g_Runtime.device.Get();
            const bool multisampled = source.SampleDesc.Count > 1;
            D3D11_TEXTURE2D_DESC copy = source;
            copy.Format = copyFormat;
            copy.MipLevels = 1;
            copy.ArraySize = 1;
            copy.Usage = D3D11_USAGE_DEFAULT;
            copy.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            copy.CPUAccessFlags = 0;
            copy.MiscFlags = 0;
            D3D11_SHADER_RESOURCE_VIEW_DESC view{};
            view.Format = viewFormat;
            view.ViewDimension = multisampled ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
            view.Texture2D.MipLevels = 1;
            bool ok = SUCCEEDED(device->CreateTexture2D(&copy, nullptr, &g_Runtime.depthCopy)) &&
                      SUCCEEDED(device->CreateShaderResourceView(g_Runtime.depthCopy.Get(), &view, &g_Runtime.depthCopySrv));
            if (ok && multisampled)
            {
                D3D11_TEXTURE2D_DESC resolved{};
                resolved.Width = source.Width;
                resolved.Height = source.Height;
                resolved.MipLevels = 1;
                resolved.ArraySize = 1;
                resolved.Format = DXGI_FORMAT_R32_FLOAT;
                resolved.SampleDesc.Count = 1;
                resolved.Usage = D3D11_USAGE_DEFAULT;
                resolved.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
                ok = CompileResolve() &&
                     SUCCEEDED(device->CreateTexture2D(&resolved, nullptr, &g_Runtime.resolved)) &&
                     SUCCEEDED(device->CreateShaderResourceView(g_Runtime.resolved.Get(), nullptr, &g_Runtime.resolvedSrv)) &&
                     SUCCEEDED(device->CreateUnorderedAccessView(g_Runtime.resolved.Get(), nullptr, &g_Runtime.resolvedUav));
            }
            if (!ok)
            {
                g_Runtime.ReleaseSized();
                char detail[96];
                sprintf_s(detail, "%ux%u format=%u samples=%u", source.Width, source.Height,
                    static_cast<unsigned>(source.Format), source.SampleDesc.Count);
                LogStandby(Standby::ResourceFailure, detail);
                return false;
            }
            g_Runtime.depthDesc = source;
            LogShimA(LogLevel::Info, kComponent, "[SOFTPART] scene depth copy %ux%u format=%u samples=%u",
                source.Width, source.Height, static_cast<unsigned>(source.Format), source.SampleDesc.Count);
            return true;
        }

        // Sample 0 of an MSAA copy into the R32F texture; compute state restored.
        void ResolveSampleZero(ID3D11DeviceContext* context, UINT width, UINT height)
        {
            ID3D11ComputeShader* oldShader = nullptr;
            ID3D11ClassInstance* instances[D3D11_SHADER_MAX_INTERFACES] = {};
            UINT instanceCount = D3D11_SHADER_MAX_INTERFACES;
            ID3D11ShaderResourceView* oldView = nullptr;
            ID3D11UnorderedAccessView* oldTarget = nullptr;
            ID3D11Buffer* oldConstants = nullptr;
            context->CSGetShader(&oldShader, instances, &instanceCount);
            context->CSGetShaderResources(0, 1, &oldView);
            context->CSGetUnorderedAccessViews(0, 1, &oldTarget);
            context->CSGetConstantBuffers(0, 1, &oldConstants);

            const std::uint32_t dims[4] = { width, height, 0, 0 };
            context->UpdateSubresource(g_Runtime.constants.Get(), 0, nullptr, dims, 0, 0);
            ID3D11ShaderResourceView* view = g_Runtime.depthCopySrv.Get();
            ID3D11UnorderedAccessView* target = g_Runtime.resolvedUav.Get();
            ID3D11Buffer* constants = g_Runtime.constants.Get();
            context->CSSetShader(g_Runtime.resolveShader.Get(), nullptr, 0);
            context->CSSetShaderResources(0, 1, &view);
            context->CSSetUnorderedAccessViews(0, 1, &target, nullptr);
            context->CSSetConstantBuffers(0, 1, &constants);
            context->Dispatch((width + 7) / 8, (height + 7) / 8, 1);

            ID3D11ShaderResourceView* noView = nullptr;
            ID3D11UnorderedAccessView* noTarget = nullptr;
            context->CSSetShaderResources(0, 1, &noView);
            context->CSSetUnorderedAccessViews(0, 1, &noTarget, nullptr);
            context->CSSetShaderResources(0, 1, &oldView);
            context->CSSetUnorderedAccessViews(0, 1, &oldTarget, nullptr);
            context->CSSetConstantBuffers(0, 1, &oldConstants);
            context->CSSetShader(oldShader, instances, instanceCount);
            if (oldShader) oldShader->Release();
            if (oldView) oldView->Release();
            if (oldTarget) oldTarget->Release();
            if (oldConstants) oldConstants->Release();
            for (UINT i = 0; i < instanceCount; ++i)
                if (instances[i]) instances[i]->Release();
        }

        // Group 50 of the scene pass: copy the depth written so far (sky,
        // opaque meshes, terrain) and bind it for the sprites.
        void CopyAndBind()
        {
            ID3D11DeviceContext* context = QueryContextGuarded();
            if (!context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
                return;
            Unbind(context);
            if (!ProfileIsEnhanced())
                return LogStandby(Standby::NotEnhancedProfile);
            if (!EnsureDevice(context))
                return;
            FrameBridge::CameraSnapshot camera{};
            if (!FrameBridge::ObserveViewportCamera(camera))
                return LogStandby(Standby::NoCamera);
            const FrameBridge::ProjectionFacts facts = FrameBridge::InspectPerspective(camera);
            if (!facts.recognized)
                return LogStandby(Standby::ProjectionNotPerspective);

            ComPtr<ID3D11RenderTargetView> rtv;
            ComPtr<ID3D11DepthStencilView> dsv;
            context->OMGetRenderTargets(1, &rtv, &dsv);
            if (!dsv)
                return LogStandby(Standby::NoDepthBound);
            D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
            dsv->GetDesc(&dsvDesc);
            ComPtr<ID3D11Resource> resource;
            dsv->GetResource(&resource);
            ComPtr<ID3D11Texture2D> depth;
            if (!resource || FAILED(resource.As(&depth)))
                return LogStandby(Standby::UnsupportedDepth, "not a 2D texture");
            D3D11_TEXTURE2D_DESC desc{};
            depth->GetDesc(&desc);
            D3D11_VIEWPORT viewport{};
            UINT viewports = 1;
            context->RSGetViewports(&viewports, &viewport);
            DXGI_FORMAT copyFormat, viewFormat;
            const bool whole = (dsvDesc.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2D && dsvDesc.Texture2D.MipSlice == 0) ||
                               dsvDesc.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2DMS;
            // SV_Position.xy are render-target pixels: the depth must cover the
            // viewport from the same origin.
            if (!DepthFormats(desc.Format, copyFormat, viewFormat) || !whole || desc.ArraySize != 1 ||
                desc.Usage != D3D11_USAGE_DEFAULT || desc.SampleDesc.Count < 1 || desc.SampleDesc.Count > 8 ||
                viewports < 1 || viewport.TopLeftX != 0.0f || viewport.TopLeftY != 0.0f ||
                viewport.Width > static_cast<float>(desc.Width) || viewport.Height > static_cast<float>(desc.Height) ||
                viewport.MinDepth != 0.0f || viewport.MaxDepth != 1.0f)
            {
                char detail[160];
                sprintf_s(detail, "depth %ux%u format=%u samples=%u arrays=%u view=%u; viewport %.0f,%.0f %.0fx%.0f",
                    desc.Width, desc.Height, static_cast<unsigned>(desc.Format), desc.SampleDesc.Count, desc.ArraySize,
                    static_cast<unsigned>(dsvDesc.ViewDimension), viewport.TopLeftX, viewport.TopLeftY,
                    viewport.Width, viewport.Height);
                return LogStandby(Standby::UnsupportedDepth, detail);
            }
            if (!EnsureSized(desc, copyFormat, viewFormat))
                return;

            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(context->Map(g_Runtime.paramsTexture.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) || !mapped.pData)
                return;
            // The froxel volume is the previous frame's (built in the HDR
            // composite, after the sprites); fog is low-frequency, so a frame
            // of camera motion does not show. Its slices assume the standard
            // depth the composite assumes: no fog scale on reversed depth.
            ID3D11ShaderResourceView* froxels = nullptr;
            float fog[4] = {};
            if (facts.reversed || !Dx11VolumetricFogLastFroxels(froxels, fog) || !SameDevice(froxels))
            {
                froxels = nullptr;
                fog[3] = 0.0f;
            }
            g_Runtime.froxelSrv = froxels;
            const float* p = camera.projection;
            const float fade = g_FadeRequested.load(std::memory_order_acquire) ? 1.0f / Soft::kFadeDistance : 0.0f;
            const float texels[Soft::kParamsTexels * 4] = {
                p[10], p[11], p[14], fade,
                facts.reversed ? 0.0f : 1.0f, Soft::kParamsMagic, viewport.Width, viewport.Height,
                fog[0], fog[1], fog[2], fog[3],
            };
            std::memcpy(mapped.pData, texels, sizeof(texels));
            context->Unmap(g_Runtime.paramsTexture.Get(), 0);

            context->CopyResource(g_Runtime.depthCopy.Get(), depth.Get());
            if (g_Runtime.resolved)
                ResolveSampleZero(context, desc.Width, desc.Height);
            Bind(context);
            if (!g_LoggedBound)
            {
                g_LoggedBound = true;
                LogShimA(LogLevel::Info, kComponent,
                    "[SOFTPART] active: scene depth bound to t37/t38 for the sprite group, camera '%s' near=%.3f far=%.1f %s depth",
                    camera.name, camera.nearClip, camera.farClip, facts.reversed ? "reversed" : "standard");
            }
        }

        // ---- scene listener ------------------------------------------------

        struct PassFacts
        {
            bool mainCamera = false;
            unsigned long frame = 0;
        };

        // RenderGlobals record: main viewport at +0x1C, SceneManager at +0x08.
        bool CurrentPassGuarded(PassFacts& out)
        {
            __try
            {
                const uintptr_t record = *reinterpret_cast<const uintptr_t*>(g_RenderGlobalsSlot);
                void* root = g_Ogre.root();
                if (!record || !root)
                    return false;
                out.frame = g_Ogre.nextFrameNumber(root);
                void* mainViewport = *reinterpret_cast<void* const*>(record + 0x1C);
                void* renderSystem = g_Ogre.renderSystem(root);
                void* current = renderSystem ? g_Ogre.currentViewport(renderSystem) : nullptr;
                if (!mainViewport || !current)
                    return true;
                void* mainCamera = g_Ogre.viewportCamera(mainViewport);
                void* camera = g_Ogre.viewportCamera(current);
                out.mainCamera = mainCamera && camera == mainCamera && !g_Ogre.isReflected(camera);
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

        // Ogre::RenderQueueListener's five virtual slots (as dx11_ssao.cpp).
        class SceneListener
        {
        public:
            virtual ~SceneListener() = default;
            virtual void preRenderQueues();
            virtual void postRenderQueues();
            virtual void renderQueueStarted(unsigned char queueGroup, const void*, bool&);
            virtual void renderQueueEnded(unsigned char, const void*, bool&) {}
        };
        SceneListener g_Listener;

        Soft::SpriteBlend BlendOf(const void* pass)
        {
            return pass ? Soft::ClassifyBlend(g_Ogre.sourceBlend(pass), g_Ogre.destBlend(pass), g_Ogre.depthWrite(pass))
                        : Soft::SpriteBlend::None;
        }

        // Ogre::RenderObjectListener: raised before each renderable's draw
        // with the pass in use.
        class ObjectListener
        {
        public:
            virtual ~ObjectListener() = default;
            virtual void notifyRenderSingleObject(void*, const void* pass, const void*, const void*, bool)
            {
                if (!g_Bound || !g_InScenePass)
                    return;
                const Soft::SpriteBlend blend = BlendOf(pass);
                if (blend == g_BoundBlend)
                    return;
                SetSpriteBlend(QueryContextGuarded(), blend);
                if (g_BoundBlend == Soft::SpriteBlend::Alpha && !g_LoggedAlphaBlend)
                {
                    g_LoggedAlphaBlend = true;
                    LogShimA(LogLevel::Info, kComponent, "[SOFTPART] alpha-blended sprites get their own fog (t40)");
                }
            }
        };
        ObjectListener g_ObjectListener;

        bool ObjectListenerAvailable()
        {
            return g_Ogre.addObjectListener && g_Ogre.removeObjectListener && g_Ogre.sourceBlend && g_Ogre.destBlend &&
                   g_Ogre.depthWrite;
        }

        void SceneListener::preRenderQueues()
        {
            // Always pushed, so postRenderQueues can always pop.
            if (g_PassDepth < kMaxPassDepth)
                g_PassStack[g_PassDepth] = g_InScenePass;
            ++g_PassDepth;
            g_InScenePass = false;
            if (!g_RegisteredSceneManager)
                return;
            // Shadow cascades, reflections, glow, previews, the composite and
            // a nested RTT never see the scene depth.
            Unbind(QueryContextGuarded());
            if (!PassAllowed())
                return;
            PassFacts pass{};
            const bool scene = CurrentPassGuarded(pass) && pass.mainCamera && pass.frame != g_SceneFrame;
            if (!scene)
                return;
            g_SceneFrame = pass.frame;
            g_InScenePass = true;
            g_SceneDoneThisFrame = false;
            g_SceneSpritesActive = false;
        }

        void SceneListener::postRenderQueues()
        {
            if (g_InScenePass)
            {
                g_SceneSpritesActive = false;
                Unbind(QueryContextGuarded());
            }
            if (g_PassDepth > 0)
                --g_PassDepth;
            const bool outer = g_PassDepth < kMaxPassDepth ? g_PassStack[g_PassDepth] : false;
            g_InScenePass = outer;
            // A nested pass unbound the slots inside the scene's sprite groups.
            if (outer && g_SceneSpritesActive && PassAllowed())
                Bind(QueryContextGuarded());
        }

        void SceneListener::renderQueueStarted(unsigned char queueGroup, const void*, bool&)
        {
            if (!g_InScenePass)
                return;
            if (queueGroup >= Soft::kFirstScreenSpaceGroup)
            {
                g_SceneSpritesActive = false;
                Unbind(QueryContextGuarded());
                return;
            }
            if (queueGroup < Soft::kSpriteGroup || g_SceneDoneThisFrame || !PassAllowed())
                return;
            g_SceneDoneThisFrame = true;
            CopyAndBind();
            g_SceneSpritesActive = g_Bound;
        }

        void RemoveListenerGuarded(void* sceneManager)
        {
            __try
            {
                g_Ogre.removeListener(sceneManager, &g_Listener);
                if (ObjectListenerAvailable())
                    g_Ogre.removeObjectListener(sceneManager, &g_ObjectListener);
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
                if (ObjectListenerAvailable())
                    g_Ogre.addObjectListener(sceneManager, &g_ObjectListener);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool RootAliveGuarded()
        {
            __try
            {
                return g_Ogre.root() != nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Direct3D 11 with every export resolved; latched once decided.
        bool BackendReady()
        {
            static int s_state = 0; // 0 undecided, 1 ready, -1 never
            if (s_state != 0)
                return s_state > 0;
            const int backend = RenderProfiles::IdentifyActiveRenderSystem();
            if (backend == 0 || backend == -1)
                return false;
            if (backend != 1)
            {
                s_state = -1;
                LogStandby(Standby::NotDirect3D11);
                return false;
            }
            if (!ResolveOgreApi())
            {
                s_state = -1;
                LogShimA(LogLevel::Warn, kComponent,
                    "[SOFTPART] Ogre/D3D11 exports or RenderGlobals unavailable; SoftParticles does nothing");
                return false;
            }
            s_state = 1;
            return true;
        }

        void EnsureListener()
        {
            if (g_ListenerFailed || !BackendReady())
                return;
            void* sceneManager = ReadSceneManagerGuarded();
            if (!sceneManager)
                return;
            const bool worldChanged = g_WorldChanged.exchange(false, std::memory_order_acq_rel);
            if (sceneManager == g_RegisteredSceneManager && !worldChanged)
                return;
            // Off the new manager first, so it is never added twice; a previous
            // manager may already be freed and is left alone.
            RemoveListenerGuarded(sceneManager);
            g_RegisteredSceneManager = nullptr;
            if (!AddListenerGuarded(sceneManager))
            {
                g_ListenerFailed = true;
                LogShimA(LogLevel::Warn, kComponent,
                    "[SOFTPART] addRenderQueueListener faulted on SceneManager=0x%p; SoftParticles does nothing", sceneManager);
                return;
            }
            g_RegisteredSceneManager = sceneManager;
            g_InScenePass = false;
            g_SceneSpritesActive = false;
            g_SceneFrame = ~0ul;
            g_PassDepth = 0;
            LogShimA(LogLevel::Info, kComponent,
                "[SOFTPART] armed on SceneManager=0x%p: scene depth bound at render queue group %u of the scene pass",
                sceneManager, Soft::kSpriteGroup);
        }
    }

    void Dx11SoftParticlesRenderFrameTick()
    {
        if (PassAllowed())
            EnsureListener();
    }

    void Dx11SoftParticlesFrameStartedTick()
    {
        if (!PassAllowed())
            return;
        if (++g_FramesSinceProgramCheck >= (g_ProgramAwaitingLoad ? kUnloadedCheckInterval : kProgramCheckInterval))
            g_ProgramCheckDue.store(true, std::memory_order_release);
        if (!g_ProgramCheckDue.load(std::memory_order_acquire) || !BackendReady())
            return;
        // Only once the shaders can be used: the profile may still change.
        if (!ProfileIsEnhanced())
            return;
        g_ProgramCheckDue.store(false, std::memory_order_release);
        g_FramesSinceProgramCheck = 0;
        PatchPrograms();
    }

    void Dx11SoftParticlesNotifyMissionRunStateChanged()
    {
        g_WorldChanged.store(true, std::memory_order_release);
        g_ProgramCheckDue.store(true, std::memory_order_release);
    }

    void InitializeDx11SoftParticles()
    {
        const std::string iniPath = DiagnosticSwitch::OpenShimIniPath();
        const bool fade = DiagnosticSwitch::IniBool(kIniSection, kIniKey, false, iniPath.c_str());
        const bool fog = DiagnosticSwitch::Requested("OPENSHIM_DX11_VOLUMETRIC_FOG", kIniSection, "VolumetricFog");
        const bool requested = fade || fog;
        g_ShutdownRequested.store(false, std::memory_order_release);
        g_FadeRequested.store(fade, std::memory_order_release);
        g_Requested.store(requested, std::memory_order_release);
        if (requested)
            LogShimA(LogLevel::Info, kComponent,
                "[SOFTPART] sprite pass requested (SoftParticles fade %s, %.1f m; VolumetricFog sprite fog %s); waits for Direct3D 11 with the Enhanced profile",
                fade ? "on" : "off", Soft::kFadeDistance, fog ? "on" : "off");
    }

    void ReloadDx11SoftParticlesConfig()
    {
        const bool fog = DiagnosticSwitch::Requested("OPENSHIM_DX11_VOLUMETRIC_FOG", kIniSection, "VolumetricFog");
        const bool requested = fog || g_FadeRequested.load(std::memory_order_acquire);
        if (g_Requested.exchange(requested, std::memory_order_acq_rel) == requested)
            return;
        g_ProgramCheckDue.store(true, std::memory_order_release);
        LogShimA(LogLevel::Info, kComponent, "[SOFTPART] options: sprite pass %s (VolumetricFog %s)",
            requested ? "on" : "off", fog ? "on" : "off");
    }

    void ShutdownDx11SoftParticles()
    {
        g_Requested.store(false, std::memory_order_release);
        g_ShutdownRequested.store(true, std::memory_order_release);
        // Unregister only from a manager known to be alive (as dx11_ssao.cpp).
        if (g_RegisteredSceneManager && g_Ogre.root && GetModuleHandleW(L"OgreMain.dll") && RootAliveGuarded() &&
            ReadSceneManagerGuarded() == g_RegisteredSceneManager)
            RemoveListenerGuarded(g_RegisteredSceneManager);
        g_RegisteredSceneManager = nullptr;
        // Ogre may already be gone: release only, no context calls.
        g_Runtime.Reset();
        g_Bound = false;
        g_BoundBlend = Soft::SpriteBlend::Additive;
        g_Compile = nullptr;
        if (g_CompilerModule)
        {
            FreeLibrary(g_CompilerModule);
            g_CompilerModule = nullptr;
        }
    }
}
