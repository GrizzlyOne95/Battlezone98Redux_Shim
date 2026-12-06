// dx11_enhanced_refraction_mesh.cpp
//
// Mesh method of the DX11 Enhanced special refraction
// (Docs/DX11_ENHANCED_SPECIAL_REFRACTION.md, "Mesh method"). Render only.
//
// At frameStarted (after the sim frame's bridge update FUN_00680bd0, before
// Ogre traverses the scene) every unit that passed the visibility rule and
// whose Entity is proven live is drawn with its own mesh:
//  - Phantom VIR: each SubEntity of the unit's Entity gets
//    OpenShim/Refraction/Cloak, the Entity stops casting shadows, and its
//    render queue group is forced to kMeshRenderQueueGroup (59) every frame
//    after the game set it (0 while cloaked);
//  - RED Field: a shim-owned Entity of the same mesh shares the unit's
//    skeleton instance, carries OpenShim/Refraction/RedField (vertices pushed
//    out along the normal), casts no shadows, sits in group 59 and is
//    attached to the unit's SceneNode. The unit's own Entity is untouched.
// The seam pass then copies the scene into the Ogre texture both materials
// sample, at the start of group 59, before the meshes draw.
// Every write goes to an Entity the live SceneManager maps back to itself
// (OgreEntityLiveness); one that fails the proof is forgotten, never touched.
// bzr_hooks_internal.h first: d3d11.h (via the mesh header) pulls in
// rpcndr.h, whose `small` macro breaks bzr_string.h.
#include "bzr_hooks_internal.h"

#include "dx11_enhanced_refraction_mesh.h"
#include "dx11_enhanced_refraction.h"
#include "dx11_enhanced_refraction_mesh_assets.h"

#include "live_object_gate.h"
#include "ogre_entity_liveness.h"
#include "shim_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <unordered_set>
#include <vector>

namespace BZROpenShim::RefractionMesh
{
    namespace
    {
        using RefractionPolicy::SpecialKind;
        namespace Assets = RefractionMeshAssets;

        constexpr char kComponent[] = "dx11-enhanced-refraction";
        constexpr char kAutodetectGroup[] = "Autodetect";
        constexpr char kTextureGroup[] = "General";
        constexpr char kTextureNamePrefix[] = "OpenShim/Refraction/SceneCopy/";
        // Visibility flags every unit carried in the live trace; used only
        // when a unit is first seen already hidden (flags 0).
        constexpr uint32_t kVisibleFlagsFallback = 0x7;

        // Bridge root = *(GameObject+0xF0); see the policy header for the
        // proving addresses (FUN_004db100 0x004DB498 -> FUN_00680bd0).
        constexpr size_t kGameObjectRootOffset = 0xF0;
        constexpr size_t kRootObj76Offset = 0x00;
        constexpr size_t kRootEntityOffset = 0x94;
        constexpr size_t kRootNodeOffset = 0x98;
        constexpr size_t kRootFadeWrapperOffset = 0x9C;
        constexpr unsigned kMaxSubEntities = 64;

        // Ogre enums (OgreTexture.h / OgrePixelFormat.h, 1.10).
        constexpr int kTexType2D = 2;
        constexpr int kTextureUsageStatic = 1;
        constexpr int kPfA8R8G8B8 = 12;
        constexpr int kPfA8B8G8R8 = 13;
        constexpr int kPfA2B10G10R10 = 16;
        constexpr int kPfFloat16Rgba = 23;
        constexpr int kPfX8R8G8B8 = 26;
        // Ogre::SharedPtrInfo::useCount in the shipped OgreMain.dll (as
        // gpu_skinning.cpp).
        constexpr size_t kSharedPtrUseCountOffset = 0x14;

        struct SharedPtr
        {
            void* rep = nullptr;
            void* info = nullptr;
        };

        using FnSingleton = void*(__cdecl*)();
        using FnCount = unsigned(__thiscall*)(void*);
        using FnSubAt = void*(__thiscall*)(void*, unsigned);
        using FnStringRef = const std::string*(__thiscall*)(void*);
        using FnSetMaterialName = void(__thiscall*)(void*, const std::string&, const std::string&);
        using FnSetBool = void(__thiscall*)(void*, bool);
        using FnGetBool = bool(__thiscall*)(void*);
        using FnSetGroup = void(__thiscall*)(void*, uint8_t);
        using FnGetGroup = uint8_t(__thiscall*)(void*);
        using FnSetFlags = void(__thiscall*)(void*, uint32_t);
        using FnGetFlags = uint32_t(__thiscall*)(void*);
        using FnPointer = void*(__thiscall*)(void*);
        using FnSharedRef = const SharedPtr*(__thiscall*)(void*);
        using FnFloat = float(__thiscall*)(void*);
        using FnCreateEntityFromMesh = void*(__thiscall*)(void*, const SharedPtr&);
        using FnPointerArg = void(__thiscall*)(void*, void*);
        using FnSetCustom = void(__thiscall*)(void*, size_t, const float*);
        using FnGetByName = SharedPtr*(__thiscall*)(void*, SharedPtr*, const std::string&, const std::string&);
        using FnCreateManual = SharedPtr*(__thiscall*)(void*, SharedPtr*, const std::string&, const std::string&, int,
                                                       unsigned, unsigned, unsigned, int, int, int, void*, bool,
                                                       unsigned, const std::string&);
        using FnRemoveByName = void(__thiscall*)(void*, const std::string&);
        using FnAtU16 = void*(__thiscall*)(void*, unsigned short);
        using FnByName = void*(__thiscall*)(void*, const std::string&);
        using FnSetTexture = void(__thiscall*)(void*, const SharedPtr&);
        using FnLoad = void(__thiscall*)(void*, bool);
        using FnU16 = unsigned short(__thiscall*)(void*);
        using FnGetTex2D = ID3D11Texture2D*(__thiscall*)(void*);
        using FnGetSrv = ID3D11ShaderResourceView*(__thiscall*)(void*);
        using FnVertexDataAt = void*(__thiscall*)(void*, unsigned short);
        using FnFindElement = const void*(__thiscall*)(void*, int, unsigned short);

        // Ogre::VertexElementSemantic (1.10).
        constexpr int kVesPosition = 1;
        constexpr int kVesNormal = 4;

        struct OgreApi
        {
            FnCount subEntityCount = nullptr;
            FnSubAt subEntityAt = nullptr;
            FnStringRef subEntityMaterialName = nullptr;
            FnSetMaterialName subEntitySetMaterialName = nullptr;
            FnSetCustom setCustomParameter = nullptr;
            FnSetBool setCastShadows = nullptr;
            FnGetBool getCastShadows = nullptr;
            FnSetGroup setRenderQueueGroup = nullptr;
            FnGetGroup getRenderQueueGroup = nullptr;
            FnSetBool setVisible = nullptr;
            FnGetBool getVisible = nullptr;
            FnSetFlags setVisibilityFlags = nullptr;
            FnGetFlags getVisibilityFlags = nullptr;
            FnPointer parentSceneNode = nullptr;
            FnSharedRef entityMesh = nullptr;
            FnFloat boundingRadius = nullptr;
            FnGetBool hasSkeleton = nullptr;
            FnPointerArg shareSkeleton = nullptr;
            FnCreateEntityFromMesh createEntity = nullptr;
            FnPointerArg destroyEntity = nullptr;
            FnPointerArg attachObject = nullptr;
            FnSingleton materialManager = nullptr;
            FnGetByName getMaterial = nullptr;
            FnLoad loadResource = nullptr;
            FnU16 supportedTechniques = nullptr;
            FnAtU16 techniqueAt = nullptr;
            FnAtU16 passAt = nullptr;
            FnByName textureUnitByName = nullptr;
            FnSetTexture setTexture = nullptr;
            FnSharedRef texturePtr = nullptr;
            FnSingleton textureManager = nullptr;
            FnCreateManual createManual = nullptr;
            FnRemoveByName removeResource = nullptr;
            FnGetTex2D getTex2D = nullptr;
            FnGetSrv getSrv = nullptr;
            FnVertexDataAt vertexDataByTrackHandle = nullptr;
            FnFindElement findElementBySemantic = nullptr;
            FnStringRef movableName = nullptr;
        };
        OgreApi g_ogre;
        bool g_apiResolved = false;
        bool g_apiAvailable = false;

        struct Record
        {
            void* object = nullptr;
            uint32_t sequence = 0;
            SpecialKind kind = SpecialKind::None;
            void* sceneManager = nullptr;
            void* entity = nullptr;
            void* node = nullptr;
            float seed = 0.0f;
            // Cloak: the unit Entity's own state, put back on restore.
            std::vector<std::string> originals;
            bool castShadows = true;
            unsigned gameGroup = 0;
            // The game hides a cloaked unit with visibility flags 0 (live
            // trace: 0x7 -> 0 at cloak). Ours are worn only while Ogre renders.
            uint32_t gameVisibility = 0;
            uint32_t drawVisibility = kVisibleFlagsFallback;
            // True from our write until the game's value is put back: only a
            // value read while not holding is the game's.
            bool holdingVisibility = false;
            // RED Field: the shim-owned shell.
            void* shell = nullptr;
            std::string shellName; // checked again before destroyEntity
            bool seen = false;
            bool ended = false;
        };
        std::vector<Record> g_records;
        std::unordered_set<const void*> g_covered;
        // Objects whose setup failed this mission keep the ellipse.
        std::unordered_set<const void*> g_failedObjects;
        bool g_latchedOff = false;
        bool g_materialsReady = false;
        bool g_loggedFirstMesh = false;
        unsigned g_setupFailureLogs = 0;

        SharedPtr g_cloakMaterial;
        SharedPtr g_redMaterial;

        // Scene copy texture (Ogre-owned D3D texture; not AddRef'd).
        SharedPtr g_texture;
        std::string g_textureName;
        unsigned g_textureSerial = 0;
        UINT g_textureWidth = 0;
        UINT g_textureHeight = 0;
        DXGI_FORMAT g_textureFormat = DXGI_FORMAT_UNKNOWN;
        ID3D11Texture2D* g_textureD3D = nullptr;
        // What the seam saw last; the texture follows it at frameStarted.
        UINT g_wantWidth = 0;
        UINT g_wantHeight = 0;
        DXGI_FORMAT g_wantFormat = DXGI_FORMAT_UNKNOWN;

        const char* g_stage = "idle";
        char g_faultDetail[160] = {};

        // Update() arguments, for the guarded body (no destructible locals
        // may sit in an SEH frame).
        const Candidate* g_candidates = nullptr;
        size_t g_candidateCount = 0;
        void* g_teardownSceneManager = nullptr;

        void Release(SharedPtr& pointer)
        {
            if (pointer.rep && pointer.info)
            {
                auto* count = reinterpret_cast<volatile LONG*>(static_cast<uint8_t*>(pointer.info) +
                                                               kSharedPtrUseCountOffset);
                if (InterlockedCompareExchange(count, 0, 0) > 1)
                    InterlockedDecrement(count);
            }
            pointer = {};
        }

        template <typename T>
        T Resolve(const char* name)
        {
            return Hooks::ResolveOgreProc<T>(name);
        }

        bool ResolveApi()
        {
            if (g_apiResolved)
                return g_apiAvailable;
            g_apiResolved = true;
            OgreApi& o = g_ogre;
            o.subEntityCount = Resolve<FnCount>("?getNumSubEntities@Entity@Ogre@@QBEIXZ");
            o.subEntityAt = Resolve<FnSubAt>("?getSubEntity@Entity@Ogre@@QBEPAVSubEntity@2@I@Z");
            o.subEntityMaterialName = Resolve<FnStringRef>(
                "?getMaterialName@SubEntity@Ogre@@QBEABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ");
            o.subEntitySetMaterialName = Resolve<FnSetMaterialName>(
                "?setMaterialName@SubEntity@Ogre@@QAEXABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@0@Z");
            o.setCustomParameter = Resolve<FnSetCustom>("?setCustomParameter@Renderable@Ogre@@QAEXIABVVector4@2@@Z");
            o.setCastShadows = Resolve<FnSetBool>("?setCastShadows@MovableObject@Ogre@@QAEX_N@Z");
            o.getCastShadows = Resolve<FnGetBool>("?getCastShadows@MovableObject@Ogre@@UBE_NXZ");
            o.setRenderQueueGroup = Resolve<FnSetGroup>("?setRenderQueueGroup@Entity@Ogre@@UAEXE@Z");
            o.getRenderQueueGroup = Resolve<FnGetGroup>("?getRenderQueueGroup@MovableObject@Ogre@@UBEEXZ");
            o.setVisible = Resolve<FnSetBool>("?setVisible@MovableObject@Ogre@@UAEX_N@Z");
            o.getVisible = Resolve<FnGetBool>("?getVisible@MovableObject@Ogre@@UBE_NXZ");
            o.setVisibilityFlags = Resolve<FnSetFlags>("?setVisibilityFlags@MovableObject@Ogre@@UAEXI@Z");
            o.getVisibilityFlags = Resolve<FnGetFlags>("?getVisibilityFlags@MovableObject@Ogre@@UBEIXZ");
            o.parentSceneNode = Resolve<FnPointer>("?getParentSceneNode@MovableObject@Ogre@@UBEPAVSceneNode@2@XZ");
            o.entityMesh = Resolve<FnSharedRef>("?getMesh@Entity@Ogre@@QBEABV?$SharedPtr@VMesh@Ogre@@@2@XZ");
            o.boundingRadius = Resolve<FnFloat>("?getBoundingRadius@Entity@Ogre@@UBEMXZ");
            o.hasSkeleton = Resolve<FnGetBool>("?hasSkeleton@Entity@Ogre@@QBE_NXZ");
            o.shareSkeleton = Resolve<FnPointerArg>("?shareSkeletonInstanceWith@Entity@Ogre@@QAEXPAV12@@Z");
            o.createEntity = Resolve<FnCreateEntityFromMesh>(
                "?createEntity@SceneManager@Ogre@@UAEPAVEntity@2@ABV?$SharedPtr@VMesh@Ogre@@@2@@Z");
            o.destroyEntity = Resolve<FnPointerArg>("?destroyEntity@SceneManager@Ogre@@UAEXPAVEntity@2@@Z");
            o.attachObject = Resolve<FnPointerArg>("?attachObject@SceneNode@Ogre@@UAEXPAVMovableObject@2@@Z");
            o.materialManager = Resolve<FnSingleton>("?getSingletonPtr@MaterialManager@Ogre@@SAPAV12@XZ");
            o.getMaterial = Resolve<FnGetByName>(
                "?getByName@MaterialManager@Ogre@@QAE?AV?$SharedPtr@VMaterial@Ogre@@@2@ABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@0@Z");
            o.loadResource = Resolve<FnLoad>("?load@Resource@Ogre@@UAEX_N@Z");
            o.supportedTechniques = Resolve<FnU16>("?getNumSupportedTechniques@Material@Ogre@@QBEGXZ");
            o.techniqueAt = Resolve<FnAtU16>("?getTechnique@Material@Ogre@@QAEPAVTechnique@2@G@Z");
            o.passAt = Resolve<FnAtU16>("?getPass@Technique@Ogre@@QAEPAVPass@2@G@Z");
            o.textureUnitByName = Resolve<FnByName>(
                "?getTextureUnitState@Pass@Ogre@@QAEPAVTextureUnitState@2@ABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z");
            o.setTexture = Resolve<FnSetTexture>("?setTexture@TextureUnitState@Ogre@@QAEXABV?$SharedPtr@VTexture@Ogre@@@2@@Z");
            o.texturePtr = Resolve<FnSharedRef>("?_getTexturePtr@TextureUnitState@Ogre@@QBEABV?$SharedPtr@VTexture@Ogre@@@2@XZ");
            o.textureManager = Resolve<FnSingleton>("?getSingletonPtr@TextureManager@Ogre@@SAPAV12@XZ");
            o.createManual = Resolve<FnCreateManual>(
                "?createManual@TextureManager@Ogre@@UAE?AV?$SharedPtr@VTexture@Ogre@@@2@ABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@0W4TextureType@2@IIIHW4PixelFormat@2@HPAVManualResourceLoader@2@_NI0@Z");
            o.removeResource = Resolve<FnRemoveByName>(
                "?remove@ResourceManager@Ogre@@UAEXABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z");
            o.vertexDataByTrackHandle = Resolve<FnVertexDataAt>("?getVertexDataByTrackHandle@Mesh@Ogre@@QAEPAVVertexData@2@G@Z");
            o.findElementBySemantic = Resolve<FnFindElement>(
                "?findElementBySemantic@VertexDeclaration@Ogre@@UBEPBVVertexElement@2@W4VertexElementSemantic@2@G@Z");
            o.movableName = Resolve<FnStringRef>(
                "?getName@MovableObject@Ogre@@UBEABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ");
            HMODULE renderer = GetModuleHandleW(L"RenderSystem_Direct3D11.dll");
            if (renderer)
            {
                o.getTex2D = reinterpret_cast<FnGetTex2D>(
                    GetProcAddress(renderer, "?GetTex2D@D3D11Texture@Ogre@@QAEPAUID3D11Texture2D@@XZ"));
                o.getSrv = reinterpret_cast<FnGetSrv>(
                    GetProcAddress(renderer, "?getTexture@D3D11Texture@Ogre@@QAEPAUID3D11ShaderResourceView@@XZ"));
            }
            g_apiAvailable = o.subEntityCount && o.subEntityAt && o.subEntityMaterialName &&
                             o.subEntitySetMaterialName && o.setCustomParameter && o.setCastShadows &&
                             o.getCastShadows && o.setRenderQueueGroup && o.getRenderQueueGroup && o.setVisible &&
                             o.getVisible && o.setVisibilityFlags && o.getVisibilityFlags && o.parentSceneNode && o.entityMesh && o.boundingRadius && o.hasSkeleton &&
                             o.shareSkeleton && o.createEntity && o.destroyEntity && o.attachObject &&
                             o.materialManager && o.getMaterial && o.loadResource && o.supportedTechniques &&
                             o.techniqueAt && o.passAt && o.textureUnitByName && o.setTexture && o.texturePtr &&
                             o.textureManager && o.createManual && o.removeResource && o.getTex2D && o.getSrv &&
                             o.vertexDataByTrackHandle && o.findElementBySemantic && o.movableName &&
                             OgreEntityLiveness::Available();
            return g_apiAvailable;
        }

        void LatchOff(const char* why)
        {
            if (g_latchedOff)
                return;
            g_latchedOff = true;
            LogShimA(LogLevel::Warn, kComponent,
                "[DX11 Enhanced refraction] mesh method off for this session (%s); units keep the ellipse", why);
        }

        // ---- engine reads ------------------------------------------------

        bool ReadPointerSeh(const void* address, void*& value)
        {
            __try
            {
                value = *static_cast<void* const*>(address);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                value = nullptr;
                return false;
            }
        }

        bool ReadU32Seh(const void* address, uint32_t& value)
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

        bool IsPointerShaped(const void* pointer)
        {
            return LiveObjectGate::IsCandidatePointer(reinterpret_cast<uintptr_t>(pointer));
        }

        struct UnitView
        {
            void* entity = nullptr;
            void* node = nullptr;
            uint32_t sequence = 0;
            bool fadeWrapper = false;
            bool proven = false;
        };

        // root = *(GameObject+0xF0); root[0] must be the unit's obj76 (the
        // bridge reads its matrix there), root+0x94 the Entity, root+0x98
        // the Entity's parent node.
        void ResolveUnit(void* sceneManager, void* object, UnitView& view)
        {
            view = UnitView{};
            void* obj76 = nullptr;
            if (!Hooks::TryGetGameObjectObj76(object, obj76) || !obj76)
                return;
            auto* base = static_cast<uint8_t*>(object);
            void* root = nullptr;
            if (!ReadPointerSeh(base + kGameObjectRootOffset, root) || !IsPointerShaped(root))
                return;
            auto* rootBytes = static_cast<uint8_t*>(root);
            void* rootObj76 = nullptr;
            void* fade = nullptr;
            if (!ReadPointerSeh(rootBytes + kRootObj76Offset, rootObj76) || rootObj76 != obj76 ||
                !ReadPointerSeh(rootBytes + kRootEntityOffset, view.entity) ||
                !ReadPointerSeh(rootBytes + kRootNodeOffset, view.node) ||
                !ReadPointerSeh(rootBytes + kRootFadeWrapperOffset, fade) ||
                !ReadU32Seh(base + LiveObjectGate::kGameObjectSequenceOffset, view.sequence))
                return;
            view.fadeWrapper = fade != nullptr;
            if (!view.entity || !view.node || !IsPointerShaped(view.node) ||
                !OgreEntityLiveness::IsOgreEntityObject(view.entity) ||
                !OgreEntityLiveness::EntityProvenLive(sceneManager, view.entity))
                return;
            g_stage = "parent-node";
            view.proven = g_ogre.parentSceneNode(view.entity) == view.node;
        }

        bool EntityProven(void* sceneManager, void* entity)
        {
            return sceneManager && entity && OgreEntityLiveness::IsOgreEntityObject(entity) &&
                   OgreEntityLiveness::EntityProvenLive(sceneManager, entity);
        }

        // Still the unit the record was made for: same arena sequence,
        // root+0x94 still the recorded Entity, root+0x98 still its node and
        // the Entity's parent. An address and name proof alone would accept
        // another unit's Entity (a wreck) created at the freed address.
        bool SameUnit(const Record& record)
        {
            UnitView view;
            void* obj76 = nullptr;
            if (!Hooks::TryGetGameObjectObj76(record.object, obj76) || !obj76)
                return false;
            auto* base = static_cast<uint8_t*>(record.object);
            void* root = nullptr;
            void* rootObj76 = nullptr;
            if (!ReadPointerSeh(base + kGameObjectRootOffset, root) || !IsPointerShaped(root) ||
                !ReadPointerSeh(static_cast<uint8_t*>(root) + kRootObj76Offset, rootObj76) || rootObj76 != obj76 ||
                !ReadPointerSeh(static_cast<uint8_t*>(root) + kRootEntityOffset, view.entity) ||
                !ReadPointerSeh(static_cast<uint8_t*>(root) + kRootNodeOffset, view.node) ||
                !ReadU32Seh(base + LiveObjectGate::kGameObjectSequenceOffset, view.sequence))
                return false;
            if (view.sequence != record.sequence || view.entity != record.entity || view.node != record.node)
                return false;
            g_stage = "same-unit-node";
            return g_ogre.parentSceneNode(record.entity) == record.node;
        }

        // ---- materials and scene texture ---------------------------------

        bool LoadMaterial(const char* name, SharedPtr& out)
        {
            Release(out);
            void* manager = g_ogre.materialManager();
            if (!manager)
                return false;
            g_ogre.getMaterial(manager, &out, std::string(name), std::string(kAutodetectGroup));
            if (!out.rep)
                return false;
            g_ogre.loadResource(out.rep, false);
            return g_ogre.supportedTechniques(out.rep) > 0;
        }

        bool EnsureMaterials()
        {
            if (g_materialsReady)
                return true;
            g_stage = "materials";
            if (!LoadMaterial(Assets::kCloakMaterial, g_cloakMaterial) ||
                !LoadMaterial(Assets::kRedFieldMaterial, g_redMaterial))
            {
                LatchOff("materials missing or their shaders did not compile (openshim_refraction_mesh.material in "
                         "the chunk cache)");
                return false;
            }
            g_materialsReady = true;
            LogShimA(LogLevel::Info, kComponent, "[DX11 Enhanced refraction] mesh materials ready");
            return true;
        }

        void* SceneTextureUnit(const SharedPtr& material)
        {
            void* technique = material.rep ? g_ogre.techniqueAt(material.rep, 0) : nullptr;
            void* pass = technique ? g_ogre.passAt(technique, 0) : nullptr;
            return pass ? g_ogre.textureUnitByName(pass, std::string(Assets::kSceneTextureUnit)) : nullptr;
        }

        // Binds the scene texture to both materials' texture unit when it is
        // not already there (a reload of the material would drop it).
        void BindSceneTexture()
        {
            for (const SharedPtr* material : { &g_cloakMaterial, &g_redMaterial })
            {
                void* unit = SceneTextureUnit(*material);
                if (!unit)
                    continue;
                const SharedPtr* current = g_ogre.texturePtr(unit);
                if (!current || current->rep != g_texture.rep)
                    g_ogre.setTexture(unit, g_texture);
            }
        }

        bool OgreFormatFor(DXGI_FORMAT format, int& pixelFormat, bool& gamma)
        {
            gamma = false;
            switch (format)
            {
            case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
                gamma = true;
                [[fallthrough]];
            case DXGI_FORMAT_R8G8B8A8_UNORM:
                pixelFormat = kPfA8B8G8R8;
                return true;
            case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
                gamma = true;
                [[fallthrough]];
            case DXGI_FORMAT_B8G8R8A8_UNORM:
                pixelFormat = kPfA8R8G8B8;
                return true;
            case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
                gamma = true;
                [[fallthrough]];
            case DXGI_FORMAT_B8G8R8X8_UNORM:
                pixelFormat = kPfX8R8G8B8;
                return true;
            case DXGI_FORMAT_R10G10B10A2_UNORM:
                pixelFormat = kPfA2B10G10R10;
                return true;
            case DXGI_FORMAT_R16G16B16A16_FLOAT:
                pixelFormat = kPfFloat16Rgba;
                return true;
            default:
                return false;
            }
        }

        // The typeless group CopySubresourceRegion/ResolveSubresource require.
        DXGI_FORMAT TypelessFamily(DXGI_FORMAT format)
        {
            switch (format)
            {
            case DXGI_FORMAT_R8G8B8A8_TYPELESS:
            case DXGI_FORMAT_R8G8B8A8_UNORM:
            case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
                return DXGI_FORMAT_R8G8B8A8_TYPELESS;
            case DXGI_FORMAT_B8G8R8A8_TYPELESS:
            case DXGI_FORMAT_B8G8R8A8_UNORM:
            case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
                return DXGI_FORMAT_B8G8R8A8_TYPELESS;
            case DXGI_FORMAT_B8G8R8X8_TYPELESS:
            case DXGI_FORMAT_B8G8R8X8_UNORM:
            case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
                return DXGI_FORMAT_B8G8R8X8_TYPELESS;
            case DXGI_FORMAT_R10G10B10A2_TYPELESS:
            case DXGI_FORMAT_R10G10B10A2_UNORM:
                return DXGI_FORMAT_R10G10B10A2_TYPELESS;
            case DXGI_FORMAT_R16G16B16A16_TYPELESS:
            case DXGI_FORMAT_R16G16B16A16_FLOAT:
                return DXGI_FORMAT_R16G16B16A16_TYPELESS;
            default:
                return format;
            }
        }

        void RemoveTexture(SharedPtr& texture, const std::string& name)
        {
            if (!texture.rep)
                return;
            void* manager = g_ogre.textureManager();
            if (manager && !name.empty())
                g_ogre.removeResource(manager, name);
            Release(texture);
        }

        // Follows the size and format the seam saw last. A frame before it
        // matches draws no mesh pixels (the shaders discard).
        void EnsureSceneTexture()
        {
            g_textureD3D = nullptr;
            if (!g_wantWidth || !g_wantHeight)
                return;
            g_stage = "scene-texture";
            if (!g_texture.rep || g_textureWidth != g_wantWidth || g_textureHeight != g_wantHeight ||
                g_textureFormat != g_wantFormat)
            {
                int pixelFormat = 0;
                bool gamma = false;
                if (!OgreFormatFor(g_wantFormat, pixelFormat, gamma))
                {
                    LatchOff("scene target format has no Ogre texture twin");
                    return;
                }
                void* manager = g_ogre.textureManager();
                if (!manager)
                    return;
                char name[96] = {};
                std::snprintf(name, sizeof(name), "%s%u", kTextureNamePrefix, ++g_textureSerial);
                SharedPtr created;
                g_ogre.createManual(manager, &created, std::string(name), std::string(kTextureGroup), kTexType2D,
                                    g_wantWidth, g_wantHeight, 1, 0, pixelFormat, kTextureUsageStatic, nullptr, gamma,
                                    0, std::string());
                ID3D11Texture2D* d3d = created.rep ? g_ogre.getTex2D(created.rep) : nullptr;
                ID3D11ShaderResourceView* srv = created.rep ? g_ogre.getSrv(created.rep) : nullptr;
                D3D11_TEXTURE2D_DESC desc = {};
                D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
                if (d3d)
                    d3d->GetDesc(&desc);
                if (srv)
                    srv->GetDesc(&srvDesc);
                const bool usable = d3d && srv && desc.Width == g_wantWidth && desc.Height == g_wantHeight &&
                                    desc.SampleDesc.Count == 1 && desc.Usage == D3D11_USAGE_DEFAULT &&
                                    TypelessFamily(desc.Format) == TypelessFamily(g_wantFormat) &&
                                    srvDesc.Format == g_wantFormat;
                if (!usable)
                {
                    LogShimA(LogLevel::Warn, kComponent,
                        "[DX11 Enhanced refraction] Ogre scene texture unusable: want %ux%u format=%u, got tex=%p "
                        "%ux%u format=%u samples=%u usage=%u srvFormat=%u",
                        g_wantWidth, g_wantHeight, static_cast<unsigned>(g_wantFormat), static_cast<void*>(d3d),
                        desc.Width, desc.Height, static_cast<unsigned>(desc.Format), desc.SampleDesc.Count,
                        static_cast<unsigned>(desc.Usage), static_cast<unsigned>(srvDesc.Format));
                    RemoveTexture(created, name);
                    LatchOff("no copyable Ogre scene texture");
                    return;
                }
                RemoveTexture(g_texture, g_textureName);
                g_texture = created;
                g_textureName = name;
                g_textureWidth = g_wantWidth;
                g_textureHeight = g_wantHeight;
                g_textureFormat = g_wantFormat;
                LogShimA(LogLevel::Info, kComponent, "[DX11 Enhanced refraction] mesh scene texture %s %ux%u format=%u",
                    name, g_wantWidth, g_wantHeight, static_cast<unsigned>(g_wantFormat));
            }
            BindSceneTexture();
            // Re-read every frame: a device reset recreates the D3D texture.
            g_textureD3D = g_ogre.getTex2D(g_texture.rep);
        }

        // ---- per-unit work -----------------------------------------------

        // w: the Entity's bounding radius (mesh units), which sizes the
        // shaders' hull-fixed patterns to the unit.
        void WriteUnitParameters(void* entity, float inflate, float seed)
        {
            float radius = g_ogre.boundingRadius(entity);
            if (!(radius > 0.0f) || radius > 1.0e4f)
                radius = 0.0f;
            const float values[4] = { inflate, 1.0f, seed, radius };
            const unsigned count = g_ogre.subEntityCount(entity);
            for (unsigned i = 0; i < count && i < kMaxSubEntities; ++i)
                if (void* sub = g_ogre.subEntityAt(entity, i))
                    g_ogre.setCustomParameter(sub, RefractionPolicy::kMeshCustomParameter, values);
        }

        // The vertex program reads POSITION and NORMAL; a SubMesh without
        // them would fail its D3D11 input layout at draw time. Track handle
        // i + 1 is SubMesh i's own data, 0 the shared data (gpu_skinning.cpp
        // WeightsForSubEntity reads the declaration the same way).
        bool MeshHasPositionsAndNormals(void* entity, unsigned subEntities)
        {
            const SharedPtr* mesh = g_ogre.entityMesh(entity);
            if (!mesh || !mesh->rep)
                return false;
            for (unsigned i = 0; i < subEntities; ++i)
            {
                void* vertexData = g_ogre.vertexDataByTrackHandle(mesh->rep, static_cast<unsigned short>(i + 1));
                if (!vertexData)
                    vertexData = g_ogre.vertexDataByTrackHandle(mesh->rep, 0);
                void* declaration = vertexData
                    ? *reinterpret_cast<void**>(static_cast<uint8_t*>(vertexData) + sizeof(void*))
                    : nullptr;
                if (!declaration || !g_ogre.findElementBySemantic(declaration, kVesPosition, 0) ||
                    !g_ogre.findElementBySemantic(declaration, kVesNormal, 0))
                    return false;
            }
            return true;
        }

        bool SwapCloak(Record& record)
        {
            g_stage = "swap-cloak";
            const unsigned count = g_ogre.subEntityCount(record.entity);
            if (count == 0 || count > kMaxSubEntities || !MeshHasPositionsAndNormals(record.entity, count))
                return false;
            record.originals.assign(count, std::string());
            for (unsigned i = 0; i < count; ++i)
            {
                void* sub = g_ogre.subEntityAt(record.entity, i);
                const std::string* name = sub ? g_ogre.subEntityMaterialName(sub) : nullptr;
                // No stock name to restore (a clone of ours left on it).
                if (!name || name->empty() || Assets::IsRefractionMaterialName(*name))
                    return false;
                record.originals[i] = *name;
            }
            record.castShadows = g_ogre.getCastShadows(record.entity);
            record.gameGroup = g_ogre.getRenderQueueGroup(record.entity);
            record.gameVisibility = g_ogre.getVisibilityFlags(record.entity);
            if (record.gameVisibility != 0)
                record.drawVisibility = record.gameVisibility;
            const std::string material(Assets::kCloakMaterial);
            const std::string group(kAutodetectGroup);
            for (unsigned i = 0; i < count; ++i)
                g_ogre.subEntitySetMaterialName(g_ogre.subEntityAt(record.entity, i), material, group);
            WriteUnitParameters(record.entity, 0.0f, record.seed);
            g_ogre.setCastShadows(record.entity, false);
            g_ogre.setRenderQueueGroup(record.entity, static_cast<uint8_t>(RefractionPolicy::kMeshRenderQueueGroup));
            g_ogre.setVisibilityFlags(record.entity, record.drawVisibility);
            record.holdingVisibility = true;
            return true;
        }

        // frameStarted: the flags read while not holding are the game's
        // latest value (it runs between frameEnded and frameStarted); a
        // non-zero one is also what the unit wears when shown.
        void KeepDrawVisibility(Record& record)
        {
            if (!record.holdingVisibility)
            {
                record.gameVisibility = g_ogre.getVisibilityFlags(record.entity);
                if (record.gameVisibility != 0)
                    record.drawVisibility = record.gameVisibility;
            }
            g_ogre.setVisibilityFlags(record.entity, record.drawVisibility);
            record.holdingVisibility = true;
        }

        // frameEnded and restore: give the game its value back, only if ours
        // is on (a swap that failed before writing never touches the flags).
        // Ogre renders between frameStarted and frameEnded; the sim does not.
        void PutGameVisibilityBack(Record& record)
        {
            if (!record.holdingVisibility)
                return;
            g_ogre.setVisibilityFlags(record.entity, record.gameVisibility);
            record.holdingVisibility = false;
        }

        // Every frame: the game may re-assign a material (it becomes the new
        // original) and re-sets the group each sim frame.
        bool MaintainCloak(Record& record)
        {
            g_stage = "maintain-cloak";
            const unsigned count = g_ogre.subEntityCount(record.entity);
            if (count != record.originals.size())
                return false;
            const std::string material(Assets::kCloakMaterial);
            const std::string group(kAutodetectGroup);
            bool reassigned = false;
            for (unsigned i = 0; i < count; ++i)
            {
                void* sub = g_ogre.subEntityAt(record.entity, i);
                const std::string* name = sub ? g_ogre.subEntityMaterialName(sub) : nullptr;
                if (!name)
                    return false;
                if (*name == material)
                    continue;
                // A clone of ours (a fade wrapper built while ours was on) is
                // never a stock material; keep the recorded original.
                if (!Assets::IsRefractionMaterialName(*name))
                    record.originals[i] = *name;
                g_ogre.subEntitySetMaterialName(sub, material, group);
                reassigned = true;
            }
            if (reassigned)
                WriteUnitParameters(record.entity, 0.0f, record.seed);
            const unsigned observed = g_ogre.getRenderQueueGroup(record.entity);
            record.gameGroup = RefractionPolicy::NextGameGroup(record.gameGroup, observed);
            if (observed != RefractionPolicy::kMeshRenderQueueGroup)
                g_ogre.setRenderQueueGroup(record.entity, static_cast<uint8_t>(RefractionPolicy::kMeshRenderQueueGroup));
            if (g_ogre.getCastShadows(record.entity))
                g_ogre.setCastShadows(record.entity, false);
            KeepDrawVisibility(record);
            return true;
        }

        // Only reached with a proven Entity. A SubEntity the game re-assigned
        // since keeps the game's material.
        void RestoreCloak(Record& record)
        {
            g_stage = "restore-cloak";
            const unsigned count = g_ogre.subEntityCount(record.entity);
            const std::string group(kAutodetectGroup);
            for (unsigned i = 0; i < count && i < record.originals.size(); ++i)
            {
                void* sub = g_ogre.subEntityAt(record.entity, i);
                const std::string* name = sub ? g_ogre.subEntityMaterialName(sub) : nullptr;
                if (name && Assets::IsRefractionMaterialName(*name) && !record.originals[i].empty())
                    g_ogre.subEntitySetMaterialName(sub, record.originals[i], group);
            }
            g_ogre.setCastShadows(record.entity, record.castShadows);
            // The value the game set this frame, if a sim frame ran since.
            const unsigned observed = g_ogre.getRenderQueueGroup(record.entity);
            record.gameGroup = RefractionPolicy::NextGameGroup(record.gameGroup, observed);
            g_ogre.setRenderQueueGroup(record.entity, static_cast<uint8_t>(record.gameGroup));
            PutGameVisibilityBack(record);
        }

        bool CreateShell(Record& record)
        {
            g_stage = "create-shell";
            const SharedPtr* mesh = g_ogre.entityMesh(record.entity);
            const unsigned unitSubEntities = g_ogre.subEntityCount(record.entity);
            if (!mesh || !mesh->rep || unitSubEntities == 0 || unitSubEntities > kMaxSubEntities ||
                !MeshHasPositionsAndNormals(record.entity, unitSubEntities))
                return false;
            record.shell = g_ogre.createEntity(record.sceneManager, *mesh);
            if (!record.shell)
                return false;
            if (const std::string* name = g_ogre.movableName(record.shell))
                record.shellName = *name;
            g_stage = "share-skeleton";
            if (g_ogre.hasSkeleton(record.entity) && g_ogre.hasSkeleton(record.shell))
                g_ogre.shareSkeleton(record.shell, record.entity);
            g_stage = "shell-material";
            const unsigned count = g_ogre.subEntityCount(record.shell);
            if (count == 0 || count > kMaxSubEntities)
                return false;
            const std::string material(Assets::kRedFieldMaterial);
            const std::string group(kAutodetectGroup);
            for (unsigned i = 0; i < count; ++i)
                if (void* sub = g_ogre.subEntityAt(record.shell, i))
                    g_ogre.subEntitySetMaterialName(sub, material, group);
            float radius = g_ogre.boundingRadius(record.entity);
            if (!(radius > 0.0f) || radius > 1.0e4f)
                radius = 0.0f;
            WriteUnitParameters(record.shell, radius * RefractionPolicy::kShellInflateFraction, record.seed);
            g_ogre.setCastShadows(record.shell, false);
            g_ogre.setRenderQueueGroup(record.shell, static_cast<uint8_t>(RefractionPolicy::kMeshRenderQueueGroup));
            g_ogre.setVisible(record.shell, g_ogre.getVisible(record.entity));
            g_stage = "attach-shell";
            g_ogre.attachObject(record.node, record.shell);
            return true;
        }

        bool MaintainShell(Record& record)
        {
            g_stage = "maintain-shell";
            if (!EntityProven(record.sceneManager, record.shell) ||
                g_ogre.parentSceneNode(record.shell) != record.node)
                return false;
            const bool visible = g_ogre.getVisible(record.entity);
            if (g_ogre.getVisible(record.shell) != visible)
                g_ogre.setVisible(record.shell, visible);
            return true;
        }

        // The shell is ours: destroyed whenever its record ends, provided
        // the scene that made it still owns it. destroyEntity detaches it
        // from the unit's node and hands the skeleton back.
        void DestroyShell(Record& record, void* sceneManager)
        {
            g_stage = "destroy-shell";
            if (record.shell && sceneManager && record.sceneManager == sceneManager && !record.shellName.empty() &&
                EntityProven(sceneManager, record.shell))
            {
                // The proof maps the live name back to the pointer; the name
                // must also still be the one Ogre gave our shell.
                const std::string* name = g_ogre.movableName(record.shell);
                if (name && *name == record.shellName)
                    g_ogre.destroyEntity(sceneManager, record.shell);
            }
            record.shell = nullptr;
            record.shellName.clear();
        }

        // Ends a record: restore (proven Entity) or forget, per
        // RefractionPolicy::DecideMeshRecord with stillWanted = false.
        void EndRecord(Record& record, void* sceneManager)
        {
            if (record.ended)
                return;
            record.ended = true;
            const bool sameSceneManager = sceneManager && record.sceneManager == sceneManager;
            g_stage = "end-proof";
            const bool proven = sameSceneManager && EntityProven(sceneManager, record.entity);
            const bool sameObject = proven && SameUnit(record);
            const RefractionPolicy::MeshRecordAction action =
                RefractionPolicy::DecideMeshRecord(false, sameObject, proven, sameSceneManager);
            if (record.kind == SpecialKind::Cloak && action == RefractionPolicy::MeshRecordAction::Restore)
                RestoreCloak(record);
            if (record.kind == SpecialKind::RedField)
                DestroyShell(record, sceneManager);
        }

        Record* Find(const void* object)
        {
            for (Record& record : g_records)
                if (record.object == object && !record.ended)
                    return &record;
            return nullptr;
        }

        void LogSetupFailure(const Record& record)
        {
            if (g_setupFailureLogs >= 8)
                return;
            ++g_setupFailureLogs;
            LogShimA(LogLevel::Warn, kComponent,
                "[DX11 Enhanced refraction] mesh setup failed for object=0x%p kind=%u at %s; it keeps the ellipse",
                record.object, static_cast<unsigned>(record.kind), g_stage);
        }

        void UpdateBody()
        {
            void* const sceneManager = Hooks::GetOgreSceneManagerRuntime();
            for (Record& record : g_records)
                record.seen = false;
            if (!sceneManager)
            {
                g_records.clear();
                g_covered.clear();
                return;
            }
            if (!EnsureMaterials())
                return;
            EnsureSceneTexture();
            if (g_latchedOff)
                return;

            for (size_t i = 0; i < g_candidateCount; ++i)
            {
                const Candidate& candidate = g_candidates[i];
                if (g_failedObjects.count(candidate.object))
                    continue;
                g_stage = "resolve";
                UnitView view;
                ResolveUnit(sceneManager, candidate.object, view);
                const RefractionPolicy::DrawMethod method =
                    RefractionPolicy::ChooseDrawMethod(candidate.kind, true, view.proven, view.fadeWrapper);
                if (method != RefractionPolicy::DrawMethod::Mesh)
                    continue; // an existing record ends below, unseen
                Record* record = Find(candidate.object);
                if (record && (record->kind != candidate.kind || record->entity != view.entity ||
                               record->node != view.node || record->sequence != view.sequence ||
                               record->sceneManager != sceneManager))
                {
                    EndRecord(*record, sceneManager);
                    record = nullptr;
                }
                if (record)
                {
                    const bool kept = record->kind == SpecialKind::Cloak ? MaintainCloak(*record)
                                                                         : MaintainShell(*record);
                    if (!kept)
                    {
                        EndRecord(*record, sceneManager);
                        continue;
                    }
                    record->seen = true;
                    continue;
                }
                size_t live = 0;
                for (const Record& existing : g_records)
                    live += existing.ended ? 0u : 1u;
                if (live >= RefractionPolicy::kMaxMeshUnits)
                    continue;
                // In the list before any Ogre write, so a fault part-way
                // still restores it.
                Record fresh;
                fresh.object = candidate.object;
                fresh.sequence = view.sequence;
                fresh.kind = candidate.kind;
                fresh.sceneManager = sceneManager;
                fresh.entity = view.entity;
                fresh.node = view.node;
                fresh.seed = candidate.seed;
                g_records.push_back(std::move(fresh));
                Record& added = g_records.back();
                const bool ok = added.kind == SpecialKind::Cloak ? SwapCloak(added) : CreateShell(added);
                if (!ok)
                {
                    LogSetupFailure(added);
                    EndRecord(added, sceneManager);
                    g_failedObjects.insert(candidate.object);
                    continue;
                }
                added.seen = true;
                if (!g_loggedFirstMesh)
                {
                    g_loggedFirstMesh = true;
                    LogShimA(LogLevel::Info, kComponent,
                        "[DX11 Enhanced refraction] first unit on the mesh method: kind=%u object=0x%p entity=0x%p "
                        "subEntities=%u group=%u",
                        static_cast<unsigned>(added.kind), added.object, added.entity,
                        g_ogre.subEntityCount(added.kind == SpecialKind::Cloak ? added.entity : added.shell),
                        RefractionPolicy::kMeshRenderQueueGroup);
                }
            }

            g_covered.clear();
            for (Record& record : g_records)
            {
                if (!record.ended && !record.seen)
                    EndRecord(record, sceneManager);
                if (!record.ended)
                    g_covered.insert(record.object);
            }
            std::vector<Record> kept;
            kept.reserve(g_records.size());
            for (Record& record : g_records)
                if (!record.ended)
                    kept.push_back(std::move(record));
            g_records.swap(kept);
            g_stage = "idle";
        }

        // frameEnded: the cloak material is only worn while Ogre renders.
        // The sim frame between two renders sees the stock (or GPU-skinning
        // clone) names, so the alpha-fade wrapper FUN_006616a0 that the
        // bridge update builds on decloak captures those, never ours: its
        // per-SubEntity part (FUN_00662210 -> FUN_006623e0) stores
        // getByName(getMaterialName(sub)) at +0x04, FUN_00661f20 clones it
        // once into +0x0C, and its destructor (FUN_006622b0) and the
        // alpha <= 0.001 branch of FUN_00662340 setMaterialName the +0x04
        // name back. frameStarted swaps again (MaintainCloak).
        void FrameEndBody()
        {
            void* const sceneManager = Hooks::GetOgreSceneManagerRuntime();
            const std::string group(kAutodetectGroup);
            for (Record& record : g_records)
            {
                if (record.ended || record.kind != SpecialKind::Cloak)
                    continue;
                g_stage = "frame-end-proof";
                if (!sceneManager || record.sceneManager != sceneManager ||
                    !EntityProven(sceneManager, record.entity) || !SameUnit(record))
                {
                    record.ended = true; // forget: next frameStarted drops it
                    continue;
                }
                g_stage = "frame-end-names";
                const unsigned count = g_ogre.subEntityCount(record.entity);
                for (unsigned i = 0; i < count && i < record.originals.size(); ++i)
                {
                    void* sub = g_ogre.subEntityAt(record.entity, i);
                    const std::string* name = sub ? g_ogre.subEntityMaterialName(sub) : nullptr;
                    if (name && Assets::IsRefractionMaterialName(*name) && !record.originals[i].empty())
                        g_ogre.subEntitySetMaterialName(sub, record.originals[i], group);
                }
                PutGameVisibilityBack(record);
            }
            g_stage = "idle";
        }

        void RestoreBody()
        {
            void* const sceneManager = Hooks::GetOgreSceneManagerRuntime();
            for (Record& record : g_records)
                EndRecord(record, sceneManager);
            g_records.clear();
            g_covered.clear();
            g_stage = "idle";
        }

        void TeardownBody()
        {
            for (Record& record : g_records)
            {
                if (record.kind == SpecialKind::RedField)
                    DestroyShell(record, g_teardownSceneManager);
                record.ended = true;
            }
            g_records.clear();
            g_covered.clear();
            g_stage = "idle";
        }

        bool RunCxx(void (*work)())
        {
            try
            {
                work();
                return true;
            }
            catch (...)
            {
                strcpy_s(g_faultDetail, "C++ exception");
                return false;
            }
        }

        int RecordSehFault(EXCEPTION_POINTERS* info)
        {
            const EXCEPTION_RECORD* const record = info ? info->ExceptionRecord : nullptr;
            _snprintf_s(g_faultDetail, sizeof(g_faultDetail), _TRUNCATE, "SEH 0x%08lX at 0x%08X",
                record ? record->ExceptionCode : 0ul,
                static_cast<unsigned>(reinterpret_cast<uintptr_t>(record ? record->ExceptionAddress : nullptr)));
            return EXCEPTION_EXECUTE_HANDLER;
        }

        // No destructible locals: SEH and C++ unwinding do not mix in one frame.
        bool RunSeh(void (*work)())
        {
            bool ok = false;
            __try
            {
                ok = RunCxx(work);
            }
            __except (RecordSehFault(GetExceptionInformation()))
            {
                ok = false;
            }
            return ok;
        }

        void ForgetEverything()
        {
            g_records.clear();
            g_covered.clear();
        }

        // A fault latches the method off; one restore attempt follows, and
        // a fault inside it just forgets.
        void Guarded(void (*work)(), const char* what)
        {
            g_faultDetail[0] = '\0';
            if (RunSeh(work))
                return;
            LogShimA(LogLevel::Error, kComponent, "[DX11 Enhanced refraction] mesh %s fault: stage=%s %s", what,
                g_stage, g_faultDetail[0] ? g_faultDetail : "(no detail)");
            LatchOff("fault");
            if (!RunSeh(RestoreBody))
                LogShimA(LogLevel::Error, kComponent, "[DX11 Enhanced refraction] mesh restore after fault failed: %s",
                    g_faultDetail);
            ForgetEverything();
        }
    }

    void Update(const Candidate* candidates, size_t count, bool enabled)
    {
        if (!enabled || g_latchedOff)
        {
            if (!g_records.empty())
                Guarded(RestoreBody, "restore");
            g_covered.clear();
            return;
        }
        if (!ResolveApi())
        {
            LatchOff("Ogre exports missing");
            return;
        }
        g_candidates = candidates;
        g_candidateCount = count;
        Guarded(UpdateBody, "update");
        g_candidates = nullptr;
        g_candidateCount = 0;
        if (g_latchedOff && !g_records.empty())
            Guarded(RestoreBody, "restore");
    }

    void FrameEnded()
    {
        if (g_latchedOff || g_records.empty() || !g_apiAvailable)
            return;
        Guarded(FrameEndBody, "frame end");
    }

    bool Covers(const void* object)
    {
        return g_covered.count(object) != 0;
    }

    bool WantsSceneCopy()
    {
        return !g_covered.empty();
    }

    bool CopyScene(ID3D11DeviceContext* context, ID3D11Texture2D* source, const D3D11_TEXTURE2D_DESC& sourceDesc,
                   DXGI_FORMAT viewFormat)
    {
        g_wantWidth = sourceDesc.Width;
        g_wantHeight = sourceDesc.Height;
        g_wantFormat = viewFormat;
        if (!g_textureD3D || g_textureWidth != sourceDesc.Width || g_textureHeight != sourceDesc.Height ||
            g_textureFormat != viewFormat)
            return false;
        if (sourceDesc.SampleDesc.Count > 1)
            context->ResolveSubresource(g_textureD3D, 0, source, 0, viewFormat);
        else
            context->CopySubresourceRegion(g_textureD3D, 0, 0, 0, 0, source, 0, nullptr);
        return true;
    }

    void NotifySceneTargetUnsupported()
    {
        LatchOff("scene target not supported");
    }

    void RestoreAll(const char* reason)
    {
        if (!g_records.empty())
        {
            LogShimA(LogLevel::Info, kComponent, "[DX11 Enhanced refraction] mesh: restoring %u unit(s) (%s)",
                static_cast<unsigned>(g_records.size()), reason ? reason : "");
            if (g_apiAvailable)
                Guarded(RestoreBody, "restore");
        }
        ForgetEverything();
    }

    void ForgetAll(const char*)
    {
        ForgetEverything();
        g_failedObjects.clear();
        // The new mission's MaterialManager state is re-checked.
        g_materialsReady = false;
        Release(g_cloakMaterial);
        Release(g_redMaterial);
    }

    void SceneTeardown(void* sceneManager)
    {
        if (g_records.empty())
            return;
        if (!g_apiAvailable)
        {
            ForgetEverything();
            return;
        }
        g_teardownSceneManager = sceneManager;
        Guarded(TeardownBody, "scene teardown");
        g_teardownSceneManager = nullptr;
        ForgetEverything();
    }

    void Shutdown()
    {
        g_latchedOff = true;
        ForgetEverything();
        g_textureD3D = nullptr;
    }
}

namespace BZROpenShim
{
    void EnsureDx11EnhancedRefractionMeshAssets(const std::filesystem::path& cacheRoot,
                                                const std::vector<std::filesystem::path>& payloadDirectories)
    {
        // Written whatever the option says (as the LaserSight assets); each
        // file is rewritten only when its bytes differ. A file of the same
        // name at the top of another payload directory wins, and an
        // unmarked file in the cache is the user's and never touched.
        if (cacheRoot.empty())
            return;
        try
        {
            namespace Assets = RefractionMeshAssets;
            std::error_code ec;
            const auto readAll = [](const std::filesystem::path& path) {
                std::ifstream input(path, std::ios::binary);
                return std::string((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
            };
            const struct
            {
                const char* file;
                std::string text;
            } assets[] = {
                { Assets::kShaderFile, Assets::ShaderSource() },
                { Assets::kMaterialFile, Assets::MaterialScript() },
            };
            for (const auto& asset : assets)
            {
                const std::filesystem::path ours = cacheRoot / asset.file;
                const std::string existing = readAll(ours);
                if (!existing.empty() && !Assets::IsGeneratedText(existing))
                    continue;
                bool overridden = false;
                for (const auto& directory : payloadDirectories)
                {
                    if (std::filesystem::equivalent(directory, cacheRoot, ec) && !ec)
                        continue;
                    ec.clear();
                    if (std::filesystem::is_regular_file(directory / asset.file, ec) && !ec)
                    {
                        overridden = true;
                        break;
                    }
                    ec.clear();
                }
                if (overridden)
                {
                    if (!existing.empty())
                        std::filesystem::remove(ours, ec);
                    continue;
                }
                if (existing == asset.text)
                    continue;
                std::filesystem::create_directories(ours.parent_path(), ec);
                std::ofstream output(ours, std::ios::binary | std::ios::trunc);
                output.write(asset.text.data(), static_cast<std::streamsize>(asset.text.size()));
                output.close();
                LogShimA(LogLevel::Info, "dx11-enhanced-refraction", "[DX11 Enhanced refraction] wrote %s ok=%d",
                    ours.string().c_str(), output ? 1 : 0);
            }
        }
        catch (...)
        {
            // Without its assets the materials are missing and the mesh
            // method stands down; the ellipse remains.
        }
    }
}
