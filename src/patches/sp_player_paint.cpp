// sp_player_paint.cpp
// BZR Open Shim - single-player player paint (Docs/SP_PLAYER_PAINT.md).
//
// [SinglePlayer] PlayerPaint picks a row of SpPlayerPaint::kVariants. This
// file decides which craft shows which paint and tells the craft material
// owner (craft_material_owner.cpp, issue #1592): the local player's ship in
// single player and ordinary network games, the crafts the mission script
// names on a co-op map. The owner makes and assigns the materials
// (<material>@ospaint_<variant>), gives a craft its own materials back when
// its paint is taken away, and removes its copies at mission end and world
// teardown.
//
// Render only: no gameplay, sim or network state. It also runs in network
// games: it changes only how this player sees their own ship. Co-op maps
// (customtags "coop") are the exception: there nothing is painted until the
// mission script asks (SetCraftPaint), e.g. Campaign Reimagined's
// CRTeamSkins.lua, which shares every player's own choice and shows its team
// paint for those who kept stock.
#include "sp_player_paint.h"
#include "sp_player_paint_policy.h"

#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "coop_map.h"
#include "craft_lights.h"
#include "craft_material_owner.h"
#include "hook_engine.h"
#include "render_profile_runtime.h"
#include "shim_log.h"

#include <Windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace BZROpenShim
{
    namespace
    {
        using Hooks::ResolveOgreProc;
        namespace Policy = SpPlayerPaint;

        constexpr const char* kComponent = "sp-paint";
        constexpr uint32_t kAwaitTeardownFrameLimit = 300;

        using FnSingleton = void* (__cdecl*)();
        using FnAddListener = void(__thiscall*)(void*, void*);
        FnSingleton g_rootSingleton = nullptr;
        FnAddListener g_addFrameListener = nullptr;
        bool g_apiResolved = false;
        bool g_apiAvailable = false;

        // ---- State (render thread; RequestReload is the only cross-thread entry)
        std::atomic<bool> g_reloadRequested{false};
        std::atomic<bool> g_active{false};
        std::atomic<bool> g_failed{false};
        const Policy::Variant* g_variant = nullptr;
        // Per-hull overrides from [SinglePlayerPaintOverrides]: hullKey -> "stock" or variant key.
        std::unordered_map<std::string, std::string> g_overrides;
        bool g_missionEvaluated = false;
        bool g_teardownSeam = false;
        bool g_awaitTeardown = false;
        uint32_t g_awaitStartedFrames = 0;
        void* g_listenerRoot = nullptr;
        const char* g_stage = "idle";
        char g_faultDetail[96] = {};

        // The craft the local player's paint is on (0: none). Not on co-op maps.
        uint32_t g_playerCraft = 0;

        // ---- Co-op craft paint (SDK OpenShimSetCraftPaint) ---------------------
        // In a co-op map the local ship is not painted on its own: the mission
        // script names each craft and its paint, so every player sees the same.
        constexpr size_t kMaxCraftPaints = 32;
        std::atomic<bool> g_coopActive{false};
        // Script side: requests not yet taken by the render thread (null: the
        // craft gets its own material back), and the local player's craft with
        // the paint chosen for it.
        std::mutex g_coopLock;
        std::unordered_map<uint32_t, const Policy::Variant*> g_craftRequests;
        std::unordered_map<uint32_t, const Policy::Variant*> g_takenRequests;  // render thread scratch
        uint32_t g_localCraft = 0;
        const char* g_localCraftPaint = "stock";

        // ---- Change-only decision log ---------------------------------------
        std::string g_lastDecision;

        void Decide(const char* format, ...)
        {
            char text[256];
            va_list args;
            va_start(args, format);
            _vsnprintf_s(text, sizeof(text), _TRUNCATE, format, args);
            va_end(args);
            if (g_lastDecision == text)
                return;
            g_lastDecision = text;
            LogShimA(LogLevel::Info, kComponent, "%s", text);
        }

        // Network games: co-op detection is CoopMap (coop_map.cpp); an
        // unreadable map INI counts as Unknown there, which keeps paint
        // off below: co-op must never show it.

        // ---- Settings ----------------------------------------------------------
        const Policy::Variant* ReadVariant()
        {
            std::string value;
            if (!TryGetUserConfigString(Hooks::kUserConfigSinglePlayerSection, "PlayerPaint", value))
                return nullptr;
            return Policy::FindVariant(value);
        }

        std::string NormalizeOverrideValue(std::string_view raw)
        {
            while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\t'))
                raw.remove_prefix(1);
            while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t'))
                raw.remove_suffix(1);
            if (raw.empty())
                return {};
            std::string lower;
            lower.reserve(raw.size());
            for (char c : raw)
                lower.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c);
            if (lower == "inherit" || lower == "default" || lower == "global")
                return {};
            if (lower == "stock" || lower == "none" || lower == "off")
                return "stock";
            const Policy::Variant* const v = Policy::FindVariant(lower);
            return v ? std::string(v->key) : std::string{};
        }

        std::string ToLowerAsciiCopy(std::string_view text)
        {
            std::string out(text);
            for (char& c : out)
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<char>(c - 'A' + 'a');
            return out;
        }

        std::unordered_map<std::string, std::string> ReadOverridesMap()
        {
            std::unordered_map<std::string, std::string> out;
            // One read of the whole section: this runs at every scene rebuild,
            // so a read per hull (70+) would cost too much.
            std::unordered_map<std::string, std::string> entries;
            const auto path = GetUserConfigPath();
            std::vector<char> buf(32767);
            if (path.empty() ||
                !GetPrivateProfileSectionA(Policy::kOverridesIniSection, buf.data(),
                                           static_cast<DWORD>(buf.size()), path.string().c_str()))
                return out;
            for (const char* line = buf.data(); *line; line += std::strlen(line) + 1)
            {
                const std::string_view text(line);
                const size_t eq = text.find('=');
                if (eq == std::string_view::npos)
                    continue;
                // First one wins, any case, as GetPrivateProfileString.
                entries.emplace(ToLowerAsciiCopy(text.substr(0, text.find_last_not_of(" \t", eq - (eq ? 1 : 0)) + 1)),
                                std::string(text.substr(eq + 1)));
            }
            if (entries.empty())
                return out;
            std::unordered_set<std::string> seen;
            for (const Policy::MaskEntry& e : Policy::kMasks)
            {
                const std::string hull(Policy::HullKeyFromMaskFile(e.mask));
                if (hull.empty() || !seen.insert(hull).second)
                    continue;
                const auto entry = entries.find(ToLowerAsciiCopy(hull));
                if (entry == entries.end())
                    continue;
                std::string norm = NormalizeOverrideValue(entry->second);
                if (!norm.empty())
                    out.emplace(hull, std::move(norm));
            }
            return out;
        }

        const Policy::Variant* ResolveVariantForHullKey(std::string_view hullKey,
                                                        const Policy::Variant* globalVariant,
                                                        const std::unordered_map<std::string, std::string>& overrides)
        {
            if (!hullKey.empty())
            {
                const auto it = overrides.find(std::string(hullKey));
                if (it != overrides.end())
                    return it->second == "stock" ? nullptr : Policy::FindVariant(it->second);
            }
            return globalVariant;
        }

        bool GatePasses()
        {
            return RenderProfiles::Exports::GetActiveBackend() ==
                       static_cast<uint32_t>(RenderProfiles::ActiveBackend::DX11) &&
                   RenderProfiles::Exports::GetEffectiveRenderProfile() == RenderProfiles::Abi::kProfileEnhanced &&
                   RenderProfiles::IdentifyActiveRenderSystem() == 1;
        }

        // The two Ogre calls the frame listener needs; the materials are the
        // owner's business.
        bool ResolveApi()
        {
            if (g_apiResolved)
                return g_apiAvailable;
            g_apiResolved = true;
            g_rootSingleton = ResolveOgreProc<FnSingleton>("?getSingletonPtr@Root@Ogre@@SAPAV12@XZ");
            g_addFrameListener =
                ResolveOgreProc<FnAddListener>("?addFrameListener@Root@Ogre@@QAEXPAVFrameListener@2@@Z");
            g_apiAvailable = g_rootSingleton && g_addFrameListener && CraftMaterials::Available();
            return g_apiAvailable;
        }

        // The mission's craft paints end with it.
        void ForgetCraftRequests()
        {
            g_coopActive.store(false, std::memory_order_release);
            g_playerCraft = 0;
            g_takenRequests.clear();
            CraftLights::Forget();
            std::lock_guard<std::mutex> lock(g_coopLock);
            g_craftRequests.clear();
            g_localCraft = 0;
            g_localCraftPaint = "stock";
        }

        // Every painted craft still in the scene gets its own materials back.
        void RestoreAndRelease()
        {
            ForgetCraftRequests();
            CraftMaterials::RestoreAll();
        }

        // World already destroyed: nothing to put back.
        void ForgetAndRelease()
        {
            ForgetCraftRequests();
            CraftMaterials::Forget();
        }

        uint32_t LocalPlayerHandle()
        {
            return g_BzrFn_GetPlayerHandle ? static_cast<uint32_t>(g_BzrFn_GetPlayerHandle()) : 0;
        }

        // Co-op: publish the paint chosen for the local craft (the script sends
        // it to the other players) and paint the crafts the script asked for.
        void RenderCoopFrame()
        {
            g_stage = "coop-requests";
            const uint32_t local = LocalPlayerHandle();
            void* const entity = CraftMaterials::CraftEntity(local);
            const Policy::Variant* const chosen =
                entity ? ResolveVariantForHullKey(CraftMaterials::HullKey(entity), g_variant, g_overrides) : nullptr;
            {
                std::lock_guard<std::mutex> lock(g_coopLock);
                // Unresolved (between crafts): no answer yet, rather than stock.
                g_localCraft = entity ? local : 0;
                g_localCraftPaint = chosen ? chosen->key : "stock";
                if (!g_craftRequests.empty())
                    g_takenRequests.swap(g_craftRequests);
            }
            for (const auto& request : g_takenRequests)
                CraftMaterials::SetPaint(request.first, request.second);
            g_takenRequests.clear();
            g_stage = "coop-settle";
            CraftMaterials::Settle();
            g_stage = "idle";
        }

        void RenderFrame()
        {
            CraftMaterials::BeginFrame();
            if (g_coopActive.load(std::memory_order_acquire))
            {
                RenderCoopFrame();
                return;
            }
            g_stage = "player";
            const bool painting = g_variant || !g_overrides.empty();
            const uint32_t player = painting || CraftLights::Active() ? LocalPlayerHandle() : 0;
            uint32_t craft = 0;
            const Policy::Variant* paint = nullptr;
            if (painting)
            {
                void* const entity = CraftMaterials::CraftEntity(player);
                if (entity)
                    paint = ResolveVariantForHullKey(CraftMaterials::HullKey(entity), g_variant, g_overrides);
                if (paint)
                    craft = player;
            }
            // The player left a ship (hop out, another craft) or picked stock:
            // that ship gets its own materials back.
            if (g_playerCraft && g_playerCraft != craft)
                CraftMaterials::SetPaint(g_playerCraft, nullptr);
            g_playerCraft = craft;
            if (craft)
                CraftMaterials::SetPaint(craft, paint);
            // [Graphics] CraftLights: the owner has no frame listener of its
            // own yet, so its second client is driven from here too.
            g_stage = "lights";
            CraftLights::Frame(player);
            g_stage = "settle";
            CraftMaterials::Settle();
            g_stage = "idle";
        }
        // ---- Guards ------------------------------------------------------------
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
            g_faultDetail[0] = '\0';
            __try
            {
                ok = RunCxx(work);
            }
            __except (RecordSehFault(GetExceptionInformation()))
            {
                ok = false;
                if (GetExceptionCode() == EXCEPTION_STACK_OVERFLOW)
                    _resetstkoflw();
            }
            return ok;
        }

        void Disable(const char* why)
        {
            g_failed.store(true, std::memory_order_release);
            g_active.store(false, std::memory_order_release);
            LogShimA(LogLevel::Error, kComponent, "[PAINT] disabled for this session: %s", why);
            // Once only: a fault inside the cleanup itself is just logged.
            static bool s_cleaning = false;
            if (s_cleaning)
                return;
            s_cleaning = true;
            if (!RunSeh(RestoreAndRelease))
                LogShimA(LogLevel::Error, kComponent, "[PAINT] fault restoring on disable: %s", g_faultDetail);
        }

        void RunGuarded(void (*work)(), const char* what)
        {
            if (RunSeh(work))
                return;
            LogShimA(LogLevel::Error, kComponent, "[PAINT] %s fault: stage=%s/%s %s", what, g_stage,
                CraftMaterials::Stage(), g_faultDetail[0] ? g_faultDetail : "(no detail)");
            Disable(what);
        }

        void RenderFrameGuarded()
        {
            RunGuarded(RenderFrame, "frame update");
        }
        // Ogre::FrameListener, laid out to its vtable: frameStarted,
        // frameRenderingQueued, frameEnded, virtual destructor.
        class FrameListener
        {
        public:
            virtual bool frameStarted(const void*)
            {
                if (g_active.load(std::memory_order_acquire) && !g_failed.load(std::memory_order_acquire))
                    RenderFrameGuarded();
                return true;
            }
            virtual bool frameRenderingQueued(const void*) { return true; }
            virtual bool frameEnded(const void*) { return true; }
            virtual ~FrameListener() = default;
        };
        FrameListener g_listener;

        const char* VariantKey()
        {
            return g_variant ? g_variant->key : "stock";
        }
    }

    namespace SpPlayerPaint
    {        void RequestReload()
        {
            g_reloadRequested.store(true, std::memory_order_release);
        }

        bool CanPaintOnCurrentProfile()
        {
            return !g_failed.load(std::memory_order_acquire) && GatePasses() && ResolveApi();
        }

        const char* ReadConfiguredVariantKey()
        {
            const Policy::Variant* const v = ReadVariant();
            return v ? v->key : "stock";
        }

        std::string ReadOverrideVariantKey(std::string_view hullKey)
        {
            if (hullKey.empty())
                return {};
            std::string raw;
            if (!TryGetUserConfigString(Policy::kOverridesIniSection, std::string(hullKey).c_str(), raw))
                return {};
            return NormalizeOverrideValue(raw);
        }

        std::string ReadEffectiveVariantKey(std::string_view hullKey)
        {
            const std::string ov = ReadOverrideVariantKey(hullKey);
            if (!ov.empty())
                return ov;
            return ReadConfiguredVariantKey();
        }

        std::string ReadEffectiveVariantKeyForEntity(void* entity)
        {
            if (!entity || !ResolveApi())
                return ReadConfiguredVariantKey();
            try
            {
                return ReadEffectiveVariantKey(CraftMaterials::HullKey(entity));
            }
            catch (...)
            {
                return ReadConfiguredVariantKey();
            }
        }

        bool HasAnyOverrides()
        {
            return !ReadOverridesMap().empty();
        }

        bool SaveGlobalVariantKey(std::string_view variantKey)
        {
            const Policy::Variant* const v = Policy::FindVariant(variantKey);
            const char* const val = v ? v->key : "stock";
            if (!WriteShimUserConfigValue(Hooks::kUserConfigSinglePlayerSection, "PlayerPaint", val))
                return false;
            RequestReload();
            return true;
        }

        bool SaveOverrideVariantKey(std::string_view hullKey, std::string_view variantKey)
        {
            if (hullKey.empty())
                return false;
            const std::string norm = NormalizeOverrideValue(variantKey);
            const char* const val = norm.empty() ? "inherit" : norm.c_str();
            if (!WriteShimUserConfigValue(Policy::kOverridesIniSection, std::string(hullKey).c_str(), val))
                return false;
            RequestReload();
            return true;
        }

        bool PaintExternalEntity(void* entity, const char* variantKey)
        {
            if (!entity || !CanPaintOnCurrentProfile())
                return false;
            const Policy::Variant* const variant =
                (variantKey && variantKey[0]) ? Policy::FindVariant(variantKey) : nullptr;
            try
            {
                return CraftMaterials::PaintPreviewEntity(entity, variant);
            }
            catch (...)
            {
                return false;
            }
        }
        bool SetCraftPaint(uint32_t handle, const char* variantKey)
        {
            if (!handle || !g_coopActive.load(std::memory_order_acquire) || g_failed.load(std::memory_order_acquire))
                return false;
            const bool clear = !variantKey || !variantKey[0] || std::strcmp(variantKey, "stock") == 0;
            const Policy::Variant* const variant = clear ? nullptr : Policy::FindVariant(variantKey);
            if (!clear && !variant)
                return false;  // a paint this OpenShim does not know
            std::lock_guard<std::mutex> lock(g_coopLock);
            if (g_craftRequests.size() >= kMaxCraftPaints && !g_craftRequests.count(handle))
                return false;
            g_craftRequests[handle] = variant;
            return true;
        }

        bool GetLocalCraftPaint(uint32_t& handle, const char*& variantKey)
        {
            if (!g_coopActive.load(std::memory_order_acquire))
                return false;
            std::lock_guard<std::mutex> lock(g_coopLock);
            if (!g_localCraft)
                return false;
            handle = g_localCraft;
            variantKey = g_localCraftPaint;
            return true;
        }

        void ReleaseExternalClones()
        {
            CraftMaterials::ReleasePreviewMaterials();
        }
    }

    void SpPlayerPaintSetSceneTeardownSeam(bool installed)
    {
        g_teardownSeam = installed;
    }

    void SpPlayerPaintNotifySceneEntitiesDestroyed()
    {
        g_awaitTeardown = false;
        g_missionEvaluated = false;
        if (!g_active.exchange(false))
            return;
        RunGuarded(ForgetAndRelease, "scene teardown release");
    }

    void SpPlayerPaintNotifyMissionRunStateChanged(bool running)
    {
        if (!running)
        {
            g_missionEvaluated = false;
            if (!g_active.exchange(false))
                return;
            g_awaitTeardown = g_teardownSeam;
            g_awaitStartedFrames = 0;
            // The debrief still renders this world: put the stock paint back.
            RunGuarded(RestoreAndRelease, "mission-end restore");
            return;
        }

        g_missionEvaluated = true;
        g_variant = ReadVariant();
        g_overrides = ReadOverridesMap();
        if (g_failed.load(std::memory_order_acquire))
            return;
        bool coopMap = false;
        if (!Hooks::IsSinglePlayerSession())
        {
            char map[Hooks::kQueuedLoadNameBufferLen + 1] = {};
            const CoopMap::Read coop = CoopMap::ReadCurrentMap(map, sizeof(map));
            if (coop == CoopMap::Read::Coop)
                coopMap = true;
            else if (coop != CoopMap::Read::NotCoop)
            {
                Decide("[PAINT] network map %s: INI unreadable, player paint off", map[0] ? map : "?");
                return;
            }
        }
        if (!GatePasses())
        {
            Decide("[PAINT] render profile is not DX11 Enhanced: player paint off");
            return;
        }
        if (!ResolveApi())
        {
            Decide("[PAINT] Ogre exports missing: player paint off");
            return;
        }
        g_coopActive.store(coopMap, std::memory_order_release);
        g_active.store(true, std::memory_order_release);
        CraftLights::OnMissionStart();
        if (coopMap)
            Decide("[PAINT] co-op map: the mission script decides who is painted (own choice %s)", VariantKey());
        else
            Decide("[PAINT] single player: paint %s", VariantKey());
    }

    namespace
    {
        // Render thread. The next frame hands the new choice to the owner,
        // which shows it (or the ship's own materials for stock).
        void ApplyReload()
        {
            const Policy::Variant* const next = ReadVariant();
            auto nextOverrides = ReadOverridesMap();
            if (next == g_variant && nextOverrides == g_overrides)
                return;
            g_variant = next;
            g_overrides = std::move(nextOverrides);
            // A material that refused the old paint (a pattern) may take the new one.
            CraftMaterials::RetryRefused();
            if (g_active.load(std::memory_order_acquire))
            {
                Decide(g_coopActive.load(std::memory_order_acquire)
                           ? "[PAINT] co-op map: own choice %s (%u override(s))"
                           : "[PAINT] single player: paint %s (%u override(s))",
                       VariantKey(), static_cast<unsigned>(g_overrides.size()));
            }
        }
    }

    void SpPlayerPaintRenderFrameTick()
    {
        if (g_reloadRequested.exchange(false, std::memory_order_acq_rel))
            ApplyReload();
        // Started at the first world render of a mission, as GPU skinning.
        if (g_awaitTeardown)
        {
            int state = Hooks::kBzrRunStateUnknown;
            if (Hooks::TryReadBzrRunState(state) && state == Hooks::kBzrRunStateStarted &&
                ++g_awaitStartedFrames >= kAwaitTeardownFrameLimit)
                g_awaitTeardown = false;
        }
        if (!g_missionEvaluated && !g_awaitTeardown)
            SpPlayerPaintNotifyMissionRunStateChanged(true);
        if (!g_active.load(std::memory_order_acquire) || g_failed.load(std::memory_order_acquire))
            return;
        void* const root = g_rootSingleton ? g_rootSingleton() : nullptr;
        if (!root)
        {
            Disable("Ogre Root unavailable");
            return;
        }
        if (root != g_listenerRoot)
        {
            g_listenerRoot = root;
            g_addFrameListener(root, &g_listener);
            LogShimA(LogLevel::Info, kComponent, "[PAINT] frame listener installed");
        }
    }
}
