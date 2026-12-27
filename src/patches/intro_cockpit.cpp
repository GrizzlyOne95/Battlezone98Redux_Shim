// intro_cockpit.cpp
// BZR Open Shim - the 1998 intro film's cockpit for any craft
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// The dash is one shim-owned mesh (openshim\ui\osh_film_dash.mesh) on its own
// node at the camera. Its shader draws it straight in view space, built around
// the pilot's eye, so no craft's POV or cockpit size matters and it never lags
// the view. Nothing of ours hangs on a node the engine destroys.
//
// The craft's own cockpit stays loaded: the entities on its first-person node
// (GameObject+0xF0 render owner, +0xC8, UpdateCockpitNode GOG 0x00681610) get
// their submeshes switched off while the dash is up and back on after.
// Parts are only touched while found attached to the live node.
//
// The HUD draws after the scene, so the stock radar (grid, cone, compass,
// contacts) stays live; PlaceRadar moves its projection onto the dish. The
// stock hull, ammo and scrap readouts yield through ContextualHud ownership.
#include "intro_cockpit.h"

#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "contextual_hud.h"
#include "engine_globals.h"
#include "hook_engine.h"
#include "hud_ownership_policy.h"
#include "intro_cockpit_policy.h"
#include "ogre_runtime.h"
#include "shell_screens.h"
#include "shim_log.h"

#include <Windows.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>

namespace BZROpenShim::IntroCockpit
{
    namespace
    {
        using Hooks::ResolveOgreProc;
        namespace Policy = IntroCockpitPolicy;

        constexpr const char* kComponent = "introcockpit";
        constexpr const char* kMesh = "osh_film_dash.mesh";
        constexpr const char* kMaterial = "osh_film_dash";
        constexpr const char* kGroup = "OpenShimFilmCockpit";
        constexpr uintptr_t kCurrentViewOffset = 8;    // View_Record.Current_View
        constexpr uintptr_t kRenderOwnerOffset = 0xF0;
        constexpr uintptr_t kCockpitNodeOffset = 0xC8;
        constexpr unsigned kMaxParts = 128;
        constexpr uint8_t kNoQueueGroup = 0xFF;
        constexpr size_t kSharedPtrUseCountOffset = 0x14;

        // Ogre::SharedPtr<T> as laid out by the shipping OgreMain.dll.
        struct SharedPtr { void* rep = nullptr; void* info = nullptr; };

        using FnU16 = uint16_t(__thiscall*)(void*);
        using FnAt = void*(__thiscall*)(void*, uint16_t);
        using FnGetU32 = uint32_t(__thiscall*)(void*);
        using FnSubAt = void*(__thiscall*)(void*, uint32_t);
        using FnGetU8 = uint8_t(__thiscall*)(void*);
        using FnSetU8 = void(__thiscall*)(void*, uint8_t);
        using FnSetBool = void(__thiscall*)(void*, bool);
        using FnQuaternion = const float*(__thiscall*)(void*);
        using FnGetByName = SharedPtr*(__thiscall*)(void*, SharedPtr*, const std::string&, const std::string&);
        using FnShared = SharedPtr*(__thiscall*)(void*, SharedPtr*);
        using FnBool = bool(__thiscall*)(void*);
        using FnFind = const void*(__thiscall*)(void*, const std::string&, bool);
        using FnSetVector4 = void(__thiscall*)(void*, const std::string&, const float*);

        struct Api
        {
            FnU16 attachedCount = nullptr;
            FnAt attachedAt = nullptr;
            const void* entityTables[3]{};
            FnGetU32 subCount = nullptr;
            FnSubAt subAt = nullptr;
            FnBool subVisible = nullptr;
            FnSetBool subSetVisible = nullptr;
            FnGetU8 getQueue = nullptr;
            FnSetU8 setQueue = nullptr;
            void(__thiscall* setFlags)(void*, uint32_t) = nullptr;
            FnSetBool setCastShadows = nullptr;
            FnQuaternion orientation = nullptr;
            Hooks::FnOgreGetResourceGroupManager groups = nullptr;
            Hooks::FnOgreResourceGroupExists groupExists = nullptr;
            Hooks::FnOgreCreateResourceGroup createGroup = nullptr;
            Hooks::FnOgreAddResourceLocation addLocation = nullptr;
            Hooks::FnOgreInitialiseResourceGroup initGroup = nullptr;
            Hooks::FnOgreGetResourceGroupManager materials = nullptr;
            FnGetByName getMaterial = nullptr;
            FnU16 techniqueCount = nullptr;
            FnAt techniqueAt = nullptr;
            FnU16 passCount = nullptr;
            FnAt passAt = nullptr;
            FnBool hasVertex = nullptr;
            FnBool hasFragment = nullptr;
            FnShared vertexParameters = nullptr;
            FnShared fragmentParameters = nullptr;
            FnFind findConstant = nullptr;
            FnSetVector4 setVector4 = nullptr;
        };
        Api g_api;
        int g_apiState = 0;     // 0 untried, 1 ready, -1 unavailable
        int g_assetState = 0;

        std::atomic<bool> g_toggle{false};
        std::atomic<bool> g_showing{false};

        // Game thread only.
        bool g_on = false;
        int g_startOn = -1;
        uint32_t g_viewModeAddr = 0;
        uint32_t g_viewRecordAddr = 0;
        void* g_scene = nullptr;
        void* g_node = nullptr;
        void* g_entity = nullptr;
        bool g_createFailed = false;    // until the next scene
        uint8_t g_queue = kNoQueueGroup;
        Policy::HiddenParts g_hidden;
        Policy::Ball g_ball;
        Policy::Static g_static;
        std::atomic<bool> g_radarOut{false};    // the static covers the stock radar
        bool g_cleanView = false, g_hullLow = false, g_ammoLow = false;
        float g_heading = 0;
        uint32_t g_owned = 0;
        Policy::WeaponList g_weaponList;
        std::atomic<int> g_viewWidth{0}, g_viewHeight{0};
        float g_lastTurn[4]{};
        float g_lastEye[3]{};
        const void* g_lastNode = nullptr;
        const char* g_missing = nullptr;    // what kept the dash away last step

#define OS_STR "?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@"
        bool ApiReady()
        {
            if (g_apiState) return g_apiState > 0;
            Api& o = g_api;
            o.attachedCount = ResolveOgreProc<FnU16>("?numAttachedObjects@SceneNode@Ogre@@UBEGXZ");
            o.attachedAt = ResolveOgreProc<FnAt>("?getAttachedObject@SceneNode@Ogre@@UAEPAVMovableObject@2@G@Z");
            o.entityTables[0] = ResolveOgreProc<const void*>("??_7Entity@Ogre@@6B@");
            o.entityTables[1] = ResolveOgreProc<const void*>("??_7Entity@Ogre@@6BAnimableObject@1@@");
            o.entityTables[2] = ResolveOgreProc<const void*>("??_7Entity@Ogre@@6BShadowCaster@1@@");
            o.subCount = ResolveOgreProc<FnGetU32>("?getNumSubEntities@Entity@Ogre@@QBEIXZ");
            o.subAt = ResolveOgreProc<FnSubAt>("?getSubEntity@Entity@Ogre@@QBEPAVSubEntity@2@I@Z");
            o.subVisible = ResolveOgreProc<FnBool>("?isVisible@SubEntity@Ogre@@UBE_NXZ");
            o.subSetVisible = ResolveOgreProc<FnSetBool>("?setVisible@SubEntity@Ogre@@UAEX_N@Z");
            o.getQueue = ResolveOgreProc<FnGetU8>("?getRenderQueueGroup@MovableObject@Ogre@@UBEEXZ");
            o.setQueue = ResolveOgreProc<FnSetU8>("?setRenderQueueGroup@Entity@Ogre@@UAEXE@Z");
            o.setFlags = ResolveOgreProc<void(__thiscall*)(void*, uint32_t)>("?setVisibilityFlags@MovableObject@Ogre@@UAEXI@Z");
            o.setCastShadows = ResolveOgreProc<FnSetBool>("?setCastShadows@MovableObject@Ogre@@QAEX_N@Z");
            o.orientation = ResolveOgreProc<FnQuaternion>("?_getDerivedOrientation@Node@Ogre@@UBEABVQuaternion@2@XZ");
            o.groups = ResolveOgreProc<Hooks::FnOgreGetResourceGroupManager>("?getSingletonPtr@ResourceGroupManager@Ogre@@SAPAV12@XZ");
            o.groupExists = ResolveOgreProc<Hooks::FnOgreResourceGroupExists>("?resourceGroupExists@ResourceGroupManager@Ogre@@QAE_NABV" OS_STR "@Z");
            o.createGroup = ResolveOgreProc<Hooks::FnOgreCreateResourceGroup>("?createResourceGroup@ResourceGroupManager@Ogre@@QAEXABV" OS_STR "_N@Z");
            o.addLocation = ResolveOgreProc<Hooks::FnOgreAddResourceLocation>("?addResourceLocation@ResourceGroupManager@Ogre@@QAEXABV" OS_STR "00_N1@Z");
            o.initGroup = ResolveOgreProc<Hooks::FnOgreInitialiseResourceGroup>("?initialiseResourceGroup@ResourceGroupManager@Ogre@@QAEXABV" OS_STR "@Z");
            o.materials = ResolveOgreProc<Hooks::FnOgreGetResourceGroupManager>("?getSingletonPtr@MaterialManager@Ogre@@SAPAV12@XZ");
            o.getMaterial = ResolveOgreProc<FnGetByName>("?getByName@MaterialManager@Ogre@@QAE?AV?$SharedPtr@VMaterial@Ogre@@@2@ABV" OS_STR "0@Z");
            o.techniqueCount = ResolveOgreProc<FnU16>("?getNumTechniques@Material@Ogre@@QBEGXZ");
            o.techniqueAt = ResolveOgreProc<FnAt>("?getTechnique@Material@Ogre@@QAEPAVTechnique@2@G@Z");
            o.passCount = ResolveOgreProc<FnU16>("?getNumPasses@Technique@Ogre@@QBEGXZ");
            o.passAt = ResolveOgreProc<FnAt>("?getPass@Technique@Ogre@@QAEPAVPass@2@G@Z");
            o.hasVertex = ResolveOgreProc<FnBool>("?hasVertexProgram@Pass@Ogre@@QBE_NXZ");
            o.hasFragment = ResolveOgreProc<FnBool>("?hasFragmentProgram@Pass@Ogre@@QBE_NXZ");
            o.vertexParameters = ResolveOgreProc<FnShared>("?getVertexProgramParameters@Pass@Ogre@@QBE?AV?$SharedPtr@VGpuProgramParameters@Ogre@@@2@XZ");
            o.fragmentParameters = ResolveOgreProc<FnShared>("?getFragmentProgramParameters@Pass@Ogre@@QBE?AV?$SharedPtr@VGpuProgramParameters@Ogre@@@2@XZ");
            o.findConstant = ResolveOgreProc<FnFind>("?_findNamedConstantDefinition@GpuProgramParameters@Ogre@@QBEPBUGpuConstantDefinition@2@ABV" OS_STR "_N@Z");
            o.setVector4 = ResolveOgreProc<FnSetVector4>("?setNamedConstant@GpuProgramParameters@Ogre@@QAEXABV" OS_STR "ABVVector4@2@@Z");
            const HookEngine::EngineRow rows[] = { {"CurrentViewMode", &g_viewModeAddr}, {"ViewRecord", &g_viewRecordAddr} };
            const bool ok = o.attachedCount && o.attachedAt && o.entityTables[0] && o.entityTables[1] && o.entityTables[2] &&
                o.subCount && o.subAt && o.subVisible && o.subSetVisible && o.getQueue && o.setQueue &&
                o.setFlags && o.setCastShadows && o.orientation && o.groups && o.groupExists && o.createGroup && o.addLocation &&
                o.initGroup && o.materials && o.getMaterial && o.techniqueCount && o.techniqueAt && o.passCount &&
                o.passAt && o.hasVertex && o.hasFragment && o.vertexParameters && o.fragmentParameters &&
                o.findConstant && o.setVector4 && HookEngine::BindEngineRows("Intro film cockpit", rows);
            g_apiState = ok ? 1 : -1;
            if (!ok) LogShimA(LogLevel::Warn, kComponent, "Unavailable: an Ogre export or engine row did not resolve");
            return ok;
        }
#undef OS_STR

        // Drops our reference without ever freeing: the use count is only
        // decremented while another owner holds one (as craft_material_owner.cpp).
        struct Held
        {
            SharedPtr ptr;
            Held() = default;
            Held(const Held&) = delete;
            Held& operator=(const Held&) = delete;
            ~Held()
            {
                if (!ptr.rep || !ptr.info) return;
                auto* const count = reinterpret_cast<volatile LONG*>(static_cast<uint8_t*>(ptr.info) + kSharedPtrUseCountOffset);
                if (InterlockedCompareExchange(count, 0, 0) > 1) InterlockedDecrement(count);
            }
        };

        void FindMaterial(Held& out)
        {
            static const std::string name = kMaterial, group = "Autodetect";
            if (void* const manager = g_api.materials()) g_api.getMaterial(manager, &out.ptr, name, group);
        }

        // openshim\ui is already in "General", where scripts were parsed before
        // it was added. The same folder in a group of our own parses the dash's
        // material and programs, at first use only.
        bool AssetsReady()
        {
            if (g_assetState) return g_assetState > 0;
            g_assetState = -1;
            try
            {
                wchar_t path[MAX_PATH]{};
                const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
                if (!length || length >= MAX_PATH) return false;
                const std::filesystem::path dir = std::filesystem::path(path).parent_path() / "openshim" / "ui";
                std::error_code ec;
                for (const char* file : {kMesh, "osh_film_dash.material", "osh_film_dash.program", "osh_film_dash.hlsl",
                                         "osh_film_dash_d.dds", "osh_film_dash_e.dds", "osh_film_dash_n.dds", "osh_film_glyphs.dds"})
                    if (!std::filesystem::exists(dir / file, ec))
                    {
                        LogShimA(LogLevel::Warn, kComponent, "Unavailable: openshim\\ui\\%s is missing", file);
                        return false;
                    }
                void* const manager = g_api.groups();
                if (!manager) { g_assetState = 0; return false; }
                const std::string group = kGroup;
                if (!g_api.groupExists(manager, group))
                {
                    g_api.createGroup(manager, group, true);
                    g_api.addLocation(manager, dir.string(), "FileSystem", group, false, false);
                    g_api.initGroup(manager, group);
                }
                Held material;
                FindMaterial(material);
                if (material.ptr.rep) g_assetState = 1;
                else LogShimA(LogLevel::Warn, kComponent, "Unavailable: the dash material did not parse");
            }
            catch (...)
            {
                LogShimA(LogLevel::Warn, kComponent, "Unavailable: loading the dash's files threw");
            }
            return g_assetState > 0;
        }

        // The live craft and its first-person node (null when it has none).
        bool ReadCraft(void*& craft, void*& node) noexcept
        {
            craft = node = nullptr;
            const uintptr_t slot = EngineGlobals::UserObjectSlot();
            if (!slot || !g_viewModeAddr || !g_viewRecordAddr) return false;
            __try
            {
                const int keyMode = *reinterpret_cast<const int*>(static_cast<uintptr_t>(g_viewModeAddr));
                const int camera = *reinterpret_cast<const int*>(static_cast<uintptr_t>(g_viewRecordAddr) + kCurrentViewOffset);
                if (!Policy::InCockpitView(keyMode, camera)) return false;
                craft = *reinterpret_cast<void* const*>(slot);
                if (!craft) return false;
                const uintptr_t owner = *reinterpret_cast<const uintptr_t*>(reinterpret_cast<uintptr_t>(craft) + kRenderOwnerOffset);
                if (!owner) return true;
                void* const found = *reinterpret_cast<void* const*>(owner + kCockpitNodeOffset);
                if (found && OgreRuntime::ContainsAddress(*reinterpret_cast<void* const*>(found))) node = found;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { craft = node = nullptr; return false; }
        }

        // The first-person node whatever the view, for giving parts back.
        void* ReadCockpitNode() noexcept
        {
            const uintptr_t slot = EngineGlobals::UserObjectSlot();
            if (!slot) return nullptr;
            __try
            {
                const uintptr_t craft = *reinterpret_cast<const uintptr_t*>(slot);
                const uintptr_t owner = craft ? *reinterpret_cast<const uintptr_t*>(craft + kRenderOwnerOffset) : 0;
                void* const node = owner ? *reinterpret_cast<void* const*>(owner + kCockpitNodeOffset) : nullptr;
                return node && OgreRuntime::ContainsAddress(*reinterpret_cast<void* const*>(node)) ? node : nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
        }

        bool IsEntity(void* object)
        {
            const void* const table = *reinterpret_cast<void* const*>(object);
            return table == g_api.entityTables[0] || table == g_api.entityTables[1] || table == g_api.entityTables[2];
        }

        // The submeshes on the first-person node. The engine rewrites the
        // object's own visibility flags every frame, but never a submesh's.
        unsigned ReadParts(void* node, void* (&parts)[kMaxParts], bool (&visible)[kMaxParts], uint8_t (&queues)[kMaxParts]) noexcept
        {
            unsigned count = 0;
            __try
            {
                const unsigned attached = g_api.attachedCount(node);
                for (unsigned i = 0; i < attached; ++i)
                {
                    void* const object = g_api.attachedAt(node, static_cast<uint16_t>(i));
                    if (!object || !IsEntity(object)) continue;
                    const uint8_t queue = g_api.getQueue(object);
                    const uint32_t submeshes = g_api.subCount(object);
                    for (uint32_t sub = 0; sub < submeshes && count < kMaxParts; ++sub)
                    {
                        void* const part = g_api.subAt(object, sub);
                        if (!part) continue;
                        visible[count] = g_api.subVisible(part);
                        queues[count] = queue;
                        parts[count++] = part;
                    }
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {}
            return count;
        }

        void ShowPart(void* part, bool show) noexcept
        {
            __try { g_api.subSetVisible(part, show); }
            __except (EXCEPTION_EXECUTE_HANDLER) {}
        }

        void HideStockCockpit(void* node)
        {
            void* parts[kMaxParts]; bool visible[kMaxParts]; uint8_t queues[kMaxParts];
            const unsigned count = ReadParts(node, parts, visible, queues);
            unsigned hidden = 0;
            for (unsigned i = 0; i < count; ++i)
            {
                if (!g_hidden.Hide(parts[i], visible[i])) continue;
                ShowPart(parts[i], false);
                g_queue = queues[i];
                ++hidden;
            }
            if (hidden) LogShimA(LogLevel::Debug, kComponent, "Hid %u of %u stock cockpit submeshes (queue=%u)", hidden, count, g_queue);
        }

        void RestoreStockCockpit()
        {
            if (g_hidden.Empty()) return;
            void* const node = ReadCockpitNode();
            if (!node) return;
            void* parts[kMaxParts]; bool visible[kMaxParts]; uint8_t queues[kMaxParts];
            const unsigned count = ReadParts(node, parts, visible, queues);
            for (unsigned i = 0; i < count; ++i)
                if (g_hidden.Restore(parts[i], visible[i])) ShowPart(parts[i], true);
        }

        bool IsPerson(void* craft)
        {
            char buffer[128]{};
            const char* const name = Hooks::TryGetRttiClassName(craft, buffer, sizeof(buffer));
            return !name || std::strstr(name, "Person") != nullptr;
        }

        bool ReadTurn(void* node, float out[4]) noexcept
        {
            __try { std::memcpy(out, g_api.orientation(node), sizeof(float) * 4); return true; }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        // Main view (1, as the stock cockpit) and glow pass; not the target
        // camera's inset, whose viewport shows mask 2 of the same scene.
        constexpr uint32_t kMainViewFlags = 0x00010001u;

        bool PrepareEntity(void* entity, uint8_t queue) noexcept
        {
            __try
            {
                g_api.setCastShadows(entity, false);
                g_api.setFlags(entity, kMainViewFlags);
                if (queue != kNoQueueGroup) g_api.setQueue(entity, queue);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        bool EnsureDash()
        {
            void* const scene = Hooks::GetOgreSceneManagerRuntime();
            if (!scene) return false;
            if (g_entity && g_scene == scene) return true;
            if (g_createFailed) return false;
            g_scene = g_node = g_entity = nullptr;
            if (!Hooks::CreateShimOwnedStockMeshObject(kMesh, g_scene, g_node, g_entity))
            {
                g_createFailed = true;
                LogShimA(LogLevel::Warn, kComponent, "The dash mesh could not be created; stock cockpit kept");
                return false;
            }
            PrepareEntity(g_entity, g_queue);
            LogShimA(LogLevel::Info, kComponent, "Dash created (queue=%u)", g_queue);
            return true;
        }

        void SetConstant(void* parameters, const std::string& name, const float value[4])
        {
            if (parameters && g_api.findConstant(parameters, name, false)) g_api.setVector4(parameters, name, value);
        }

        // Every scheme's technique carries its own copy of the parameters.
        void WriteUniforms(const float state[4], const float roll[4], const float view[4])
        {
            static const std::string kState = "dashState", kRoll = "dashRoll", kView = "dashView";
            try
            {
                Held material;
                FindMaterial(material);
                if (!material.ptr.rep) return;
                const uint16_t techniques = g_api.techniqueCount(material.ptr.rep);
                for (uint16_t t = 0; t < techniques; ++t)
                {
                    void* const technique = g_api.techniqueAt(material.ptr.rep, t);
                    void* const pass = technique && g_api.passCount(technique) ? g_api.passAt(technique, 0) : nullptr;
                    if (!pass || !g_api.hasVertex(pass) || !g_api.hasFragment(pass)) continue;
                    Held vertex, fragment;
                    g_api.vertexParameters(pass, &vertex.ptr);
                    g_api.fragmentParameters(pass, &fragment.ptr);
                    SetConstant(vertex.ptr.rep, kRoll, roll);
                    SetConstant(fragment.ptr.rep, kRoll, roll);
                    SetConstant(vertex.ptr.rep, kView, view);
                    SetConstant(fragment.ptr.rep, kView, view);
                    SetConstant(fragment.ptr.rep, kState, state);
                }
            }
            catch (...) {}
        }

        void ClearRadarStatic()
        {
            g_static = {};
            g_radarOut.store(false, std::memory_order_release);
        }

        void StopShowing()
        {
            if (g_entity) Hooks::HideShimOwnedEntity(g_entity);
            RestoreStockCockpit();
            if (g_showing.exchange(false, std::memory_order_acq_rel)) ContextualHud::SetDashOwnership(0);
            g_lastNode = nullptr;
            ClearRadarStatic();
        }
    }

    void Configure(bool startOn, bool cleanView) noexcept
    {
        g_cleanView = cleanView;
        if (g_startOn == static_cast<int>(startOn)) return;
        g_startOn = startOn;
        g_on = startOn;
    }

    void RequestToggle() noexcept { g_toggle.store(true, std::memory_order_release); }
    bool Showing() noexcept { return g_showing.load(std::memory_order_acquire); }

    void Tick(float dt)
    {
        if (g_toggle.exchange(false, std::memory_order_acq_rel))
        {
            g_on = !g_on;
            LogShimA(LogLevel::Info, kComponent, "Intro film cockpit %s", g_on ? "on" : "off");
        }
        if (!g_on && !Showing() && g_hidden.Empty()) return;

        void* craft = nullptr;
        void* node = nullptr;
        ContextualHud::PlayerGauges gauges;
        float eye[3]{}, fovY = 0;
        const char* const missing = !g_on ? "" : !ApiReady() ? "engine calls" : !AssetsReady() ? "assets" :
            !ReadCraft(craft, node) ? "a craft in the cockpit view" : IsPerson(craft) ? "a craft (on foot)" :
            !ContextualHud::ReadPlayerGauges(gauges) ? "hull and ammo readings" :
            !Hooks::TryGetMainViewCamera(eye, &fovY) ? "the main camera" : nullptr;
        if (missing)
        {
            if (g_on && missing != g_missing) LogShimA(LogLevel::Info, kComponent, "Not shown: waiting for %s", missing);
            g_missing = missing;
            StopShowing();
            return;
        }
        g_missing = nullptr;

        // Before EnsureDash: the dash takes the stock cockpit's render queue.
        const uint8_t queueBefore = g_queue;
        if (!g_createFailed && node) HideStockCockpit(node);
        if (!EnsureDash()) { StopShowing(); return; }
        if (g_queue != queueBefore) PrepareEntity(g_entity, g_queue);

        float turn[4]{};
        if (node && ReadTurn(node, turn))
        {
            Policy::Motion m;
            const float up[3] = {0, 1, 0};
            float seen[3]{};
            const float north[3] = {0, 0, -1};
            Policy::IntoCraft(turn, north, seen);
            g_heading = Policy::Heading(seen[0], -seen[2]);
            Policy::IntoCraft(turn, up, seen);
            // The craft's node has x right and z behind, the dash x left and z ahead.
            m.upLeft = -seen[0]; m.upAhead = -seen[2];
            if (node == g_lastNode && dt > 0)
            {
                Policy::TurnRates(g_lastTurn, turn, dt, m.pitchRate, m.yawRate);
                m.pitchRate = -m.pitchRate;
                const float moved[3] = {(eye[0] - g_lastEye[0]) / dt, (eye[1] - g_lastEye[1]) / dt, (eye[2] - g_lastEye[2]) / dt};
                Policy::IntoCraft(turn, moved, seen);
                m.speedLeft = -seen[0]; m.speedAhead = -seen[2];
            }
            Policy::StepBall(g_ball, m, dt);
            std::memcpy(g_lastTurn, turn, sizeof(turn));
            std::memcpy(g_lastEye, eye, sizeof(eye));
            g_lastNode = node;
        }
        const float state[4] = { Policy::Fraction(gauges.hull, gauges.maxHull),
            Policy::Fraction(static_cast<float>(gauges.ammo), static_cast<float>(gauges.maxAmmo)),
            static_cast<float>(gauges.scrap), static_cast<float>(gauges.pilots) };
        float roll[4]{};
        Policy::BallQuaternion(g_ball, roll);
        Policy::StepStatic(g_static, craft, state[0], dt);
        const float broken = Policy::StaticLevel(g_static);
        g_radarOut.store(broken >= 1.0f, std::memory_order_release);
        g_hullLow = Policy::Warn(g_hullLow, gauges.hull, gauges.maxHull, Policy::kLowHull);
        g_ammoLow = Policy::Warn(g_ammoLow, static_cast<float>(gauges.ammo), static_cast<float>(gauges.maxAmmo), Policy::kLowAmmo);
        const float view[4] = { g_heading, broken, g_hullLow ? 1.0f : 0.0f, g_ammoLow ? 1.0f : 0.0f };
        WriteUniforms(state, roll, view);

        const float upright[4] = {1, 0, 0, 0}, unit[3] = {1, 1, 1};
        if (!Hooks::SetShimOwnedObjectTransform(g_node, g_entity, eye, upright, unit)) { StopShowing(); return; }
        const uint32_t owned = HudOwnership::Hull | HudOwnership::Ammo | HudOwnership::Scrap | HudOwnership::DashPilots |
            HudOwnership::DashRadar | (g_cleanView ? HudOwnership::Weapons : 0);
        const bool first = !g_showing.exchange(true, std::memory_order_acq_rel);
        if ((first || owned != g_owned) && !ContextualHud::SetDashOwnership(owned))
            LogShimA(LogLevel::Warn, kComponent, "The stock hull, ammo and scrap readouts could not be hidden; they overlap the dash");
        g_owned = owned;
    }

    void Suspend() { StopShowing(); }

    bool PlaceRadar(int& centreX, int& centreY, int& radius, int width, int height) noexcept
    {
        if (!Showing()) return false;
        const Policy::RadarPlace place = Policy::DishOnScreen(width, height);
        if (place.radius <= 0) return false;
        centreX = place.x; centreY = place.y; radius = place.radius;
        g_viewWidth.store(width, std::memory_order_relaxed);
        g_viewHeight.store(height, std::memory_order_relaxed);
        // Static: the stock radar runs on (its sounds and refresh), out of sight.
        if (g_radarOut.load(std::memory_order_acquire)) centreX = centreY = -100000;
        return true;
    }

    int NoticeBottom(int height) noexcept { return Showing() ? Policy::NoticeBottomOnScreen(height) : 0; }

    void BeginWeaponList() noexcept { Policy::NextListFrame(g_weaponList); }

    void PlaceWeaponRow(int& x, int& y) noexcept
    {
        const int height = g_viewHeight.load(std::memory_order_relaxed);
        const Policy::ListPlace place = Policy::ListOnScreen(g_viewWidth.load(std::memory_order_relaxed), height);
        Policy::PlaceRow(g_weaponList, Showing() && height > 0 ? &place : nullptr, x, y);
    }

    void SceneEnding(void* sceneManager, bool destroy)
    {
        if (g_scene && g_scene != sceneManager) return;
        if (destroy && g_entity) Hooks::DestroyShimOwnedMeshObject(g_scene, g_node, g_entity);
        g_scene = g_node = g_entity = nullptr;
        g_createFailed = false;
        g_hidden.Clear();
        g_lastNode = nullptr;
        g_ball = {};
        ClearRadarStatic();
        if (g_showing.exchange(false, std::memory_order_acq_rel)) ContextualHud::SetDashOwnership(0);
    }
}
