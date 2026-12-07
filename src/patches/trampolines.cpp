// trampolines.cpp
// BZR Open Shim - clean-room replacement trampolines
//
// Copyright (C) 2025 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Reconstructed from analysis of the GOG v2.2.301 executable.
// All logic is described in terms of the purpose of each operation, not
// copied bytes.

#include "trampolines.h"
#include "patches.h"
#include "patcher.h"
#include "scroll_helper.h"
#include "bzr_hooks.h"
#include <Windows.h>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <string>

// We compile this as 32-bit (/arch:IA32) -- same as BZR.exe

namespace BZROpenShim
{

namespace
{
    enum MapRefreshTraceSite : int
    {
        kTraceHopFix1 = 1,
        kTraceHopFix3 = 2,
        kTraceMapListFixSupport1 = 3,
        kTraceMapSorting = 4,
    };

    static void __cdecl TraceMapRefreshSiteFrame(int site, void* frame_ebp)
    {
        switch (site)
        {
        case kTraceHopFix1: TraceMapRefreshFrame(L"HopFix1", frame_ebp); break;
        case kTraceHopFix3: TraceMapRefreshFrame(L"HopFix3", frame_ebp); break;
        case kTraceMapListFixSupport1: TraceMapRefreshFrame(L"MapListFixSupport1", frame_ebp); break;
        case kTraceMapSorting: TraceMapRefreshFrame(L"MapSorting", frame_ebp); break;
        default: break;
        }
    }

    template <typename T>
    static T ResolveOgreExport(const char* name)
    {
        HMODULE ogre = GetModuleHandleA("OgreMain.dll");
        if (!ogre)
            return nullptr;
        return reinterpret_cast<T>(GetProcAddress(ogre, name));
    }

    struct OgreDataStreamPtrStub
    {
        void* pRep = nullptr;
        void* pInfo = nullptr;
        OgreDataStreamPtrStub() = default;
        ~OgreDataStreamPtrStub() {}
    };

    // A GPU program declared by a Modable script whose source file lives in
    // another group (CR's CR_static_ibl.program -> openshim_enhanced_base-sm4.hlsl
    // in OpenShimEnhanced) is moved into that group the first time it loads:
    // Ogre's openResource(searchGroupsIfNotFound) calls changeGroupOwnership.
    // clearResourceGroup("Modable") then no longer drops it, so the next parse
    // of the same script collides with it. With no listener resolving that
    // collision Ogre keeps the old program and never registers the new one,
    // but the script translator still loads the new copy (to build its
    // parameters), which moves it into OpenShimEnhanced's load list too. No
    // manager entry ever points at it again: every parse orphans one more
    // compiled copy of each loaded program for the rest of the process
    // (~10 MB a mission load on CR, two parses a load).
    //
    // Resolve it as "latest definition wins", like materials: move the old
    // program's load-list entry into the incoming definition's group, then
    // remove it from the manager. During initialiseResourceGroup Ogre leaves a
    // removed resource's list entry in place; it now sits in the group being
    // rebuilt, so that group's next clear frees it. The incoming copy then
    // registers normally, so at most one stale generation is ever alive.
    // Returns false (stock handling) for anything that is not a cross-group
    // high-level program collision.
    static bool ResolveCrossGroupProgramCollision(void* resource, void* resourceManager)
    {
        struct ResourcePtrStub
        {
            void* rep = nullptr;
            void* info = nullptr;
        };
        using FnGetSingletonPtr = void*(__cdecl*)();
        using FnResourceGetString = const std::string&(__thiscall*)(void*);
        using FnResourceGetHandle = unsigned long long(__thiscall*)(void*);
        using FnGetResourceByName = ResourcePtrStub*(__thiscall*)(
            void*, ResourcePtrStub*, const std::string&, const std::string&);
        using FnChangeGroupOwnership = void(__thiscall*)(void*, const std::string&);
        using FnRemoveByHandle = void(__thiscall*)(void*, unsigned long long);
        constexpr size_t kSharedPtrUseCountOffset = 0x14;

        static const auto getProgramManager = ResolveOgreExport<FnGetSingletonPtr>(
            "?getSingletonPtr@HighLevelGpuProgramManager@Ogre@@SAPAV12@XZ");
        static const auto getName = ResolveOgreExport<FnResourceGetString>(
            "?getName@Resource@Ogre@@UBEABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ");
        static const auto getGroup = ResolveOgreExport<FnResourceGetString>(
            "?getGroup@Resource@Ogre@@UBEABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ");
        static const auto getHandle = ResolveOgreExport<FnResourceGetHandle>(
            "?getHandle@Resource@Ogre@@UBE_KXZ");
        static const auto getResourceByName = ResolveOgreExport<FnGetResourceByName>(
            "?getResourceByName@ResourceManager@Ogre@@UAE?AV?$SharedPtr@VResource@Ogre@@@2@ABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@0@Z");
        static const auto changeGroupOwnership = ResolveOgreExport<FnChangeGroupOwnership>(
            "?changeGroupOwnership@Resource@Ogre@@UAEXABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z");
        static const auto removeByHandle = ResolveOgreExport<FnRemoveByHandle>(
            "?remove@ResourceManager@Ogre@@UAEX_K@Z");
        static const auto getOrigin = ResolveOgreExport<FnResourceGetString>(
            "?getOrigin@Resource@Ogre@@UBEABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ");
        using FnIsGroupInGlobalPool = bool(__thiscall*)(void*, const std::string&);
        static const auto getGroupManager = ResolveOgreExport<FnGetSingletonPtr>(
            "?getSingletonPtr@ResourceGroupManager@Ogre@@SAPAV12@XZ");
        static const auto isGroupInGlobalPool = ResolveOgreExport<FnIsGroupInGlobalPool>(
            "?isResourceGroupInGlobalPool@ResourceGroupManager@Ogre@@QAE_NABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z");
        using FnGroupResourceExists = bool(__thiscall*)(void*, const std::string&, const std::string&);
        static const auto groupResourceExists = ResolveOgreExport<FnGroupResourceExists>(
            "?resourceExists@ResourceGroupManager@Ogre@@QAE_NABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@0@Z");
        if (!getProgramManager || !getName || !getGroup || !getHandle || !getResourceByName ||
            !changeGroupOwnership || !removeByHandle || !getOrigin || !getGroupManager ||
            !isGroupInGlobalPool || !groupResourceExists)
        {
            static volatile long s_warned = 0;
            if (InterlockedExchange(&s_warned, 1) == 0)
                Log(L"[OgreProgramCollision] Ogre exports missing; program collisions keep stock handling\n");
            return false;
        }
        if (!resource || !resourceManager || resourceManager != getProgramManager())
            return false;

        try
        {
            const std::string name = getName(resource);
            const std::string incomingGroup = getGroup(resource);
            // Looked up under the incoming group: that is the key the collision
            // was raised on, so this returns exactly the colliding program even
            // though its own group field already names another group.
            ResourcePtrStub existing;
            getResourceByName(resourceManager, &existing, name, incomingGroup);
            void* const old = existing.rep;
            // Drop our by-value reference straight away: the manager's maps
            // and a group load list still hold the program, so the count is
            // above one and this never frees. Nothing below keeps a reference
            // that the removal could strand.
            if (old && existing.info)
            {
                auto* count = reinterpret_cast<volatile LONG*>(
                    static_cast<uint8_t*>(existing.info) + kSharedPtrUseCountOffset);
                if (InterlockedCompareExchange(count, 0, 0) > 1)
                    InterlockedDecrement(count);
            }
            if (!old || old == resource)
                return false;
            const std::string oldGroup = getGroup(old);
            if (oldGroup == incomingGroup)
                return false;
            // Only a re-parse of the same group's script: the old program's
            // origin script must ship in the incoming group (the incoming
            // copy's own origin is set only after createProgram returns), so a
            // mod shadowing a General or OpenShim program keeps stock handling.
            // And only in the global pool: in a per-group pool, removeImpl
            // erases a group map it empties and addImpl's retry then
            // dereferences the missing map.
            void* const groupManager = getGroupManager();
            const std::string oldOrigin = getOrigin(old);
            const bool globalPool = groupManager && isGroupInGlobalPool(groupManager, incomingGroup);
            const bool sameGroupScript = groupManager && !oldOrigin.empty() &&
                                         groupResourceExists(groupManager, incomingGroup, oldOrigin);
            if (!globalPool || !sameGroupScript)
            {
                static volatile long s_rejectLog = 4;
                if (InterlockedDecrement(&s_rejectLog) >= 0)
                    Log(L"[OgreProgramCollision] '%hs' (%hs vs %hs) kept stock handling: globalPool=%d originInGroup=%d origin='%hs'\n",
                        name.c_str(), incomingGroup.c_str(), oldGroup.c_str(), globalPool ? 1 : 0,
                        sameGroupScript ? 1 : 0, oldOrigin.c_str());
                return false;
            }

            const unsigned long long handle = getHandle(old);
            changeGroupOwnership(old, incomingGroup);
            static volatile long s_logBudget = 16;
            if (InterlockedDecrement(&s_logBudget) >= 0)
                Log(L"[OgreProgramCollision] '%hs' redefined in %hs; old copy (loaded into %hs) moved and replaced so the group clear frees it\n",
                    name.c_str(), incomingGroup.c_str(), oldGroup.c_str());
            // Last call: outside a group batch this can free the old program.
            removeByHandle(resourceManager, handle);
            return true;
        }
        catch (...)
        {
            Log(L"[OgreProgramCollision] failed to replace duplicate program; keeping stock handling\n");
            return false;
        }
    }

    class OgreMaterialCollisionListener
    {
    public:
        virtual ~OgreMaterialCollisionListener() {}
        virtual OgreDataStreamPtrStub resourceLoading(const std::string& name, const std::string& group, void* resource)
        {
            if (previous)
                return previous->resourceLoading(name, group, resource);
            return OgreDataStreamPtrStub();
        }
        virtual void resourceStreamOpened(const std::string& name, const std::string& group, void* resource, OgreDataStreamPtrStub& dataStream)
        {
            if (previous)
                previous->resourceStreamOpened(name, group, resource, dataStream);
        }
        virtual bool resourceCollision(void* resource, void* resourceManager)
        {
            using FnResourceGetName = const std::string&(__thiscall*)(void*);
            using FnResourceManagerRemove = void(__thiscall*)(void*, const std::string&);
            using FnMaterialManagerGetSingletonPtr = void*(__cdecl*)();

            // Preserve any listener installed by the game or another extension.
            // A listener is allowed to resolve the collision itself; only apply
            // OpenShim's policies when it declines or throws.
            if (previous)
            {
                try
                {
                    if (previous->resourceCollision(resource, resourceManager))
                        return true;
                }
                catch (...)
                {
                    Log(L"[OgreMaterialCollision] previous listener threw; applying material fallback\n");
                }
            }

            if (ResolveCrossGroupProgramCollision(resource, resourceManager))
                return true;

            FnMaterialManagerGetSingletonPtr getMaterialManager =
                ResolveOgreExport<FnMaterialManagerGetSingletonPtr>("?getSingletonPtr@MaterialManager@Ogre@@SAPAV12@XZ");
            FnResourceGetName getName =
                ResolveOgreExport<FnResourceGetName>("?getName@Resource@Ogre@@UBEABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ");
            FnResourceManagerRemove removeByName =
                ResolveOgreExport<FnResourceManagerRemove>("?remove@ResourceManager@Ogre@@UAEXABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z");

            if (!resource || !resourceManager || !getMaterialManager || !getName || !removeByName)
                return false;

            void* materialManager = getMaterialManager();
            if (resourceManager != materialManager)
                return false;

            try
            {
                const std::string& name = getName(resource);
                static volatile long s_logBudget = 32;
                if (InterlockedDecrement(&s_logBudget) >= 0)
                    Log(L"[OgreMaterialCollision] duplicate material '%hs'; latest definition wins\n", name.c_str());

                // Ogre's default resource groups use the global pool. Removing
                // the manager entry does not invalidate SharedPtrs already held
                // by live entities; it only lets Ogre's one permitted retry add
                // the incoming definition for future lookups.
                removeByName(resourceManager, name);
                return true;
            }
            catch (...)
            {
                Log(L"[OgreMaterialCollision] failed to replace duplicate material safely\n");
                return false;
            }
        }

        OgreMaterialCollisionListener* previous = nullptr;
    };

    static OgreMaterialCollisionListener g_OgreMaterialCollisionListener;
    static volatile long g_OgreMaterialCollisionInstallerStarted = 0;

    constexpr const char* kBriefingOverrideDirectoryName = "OpenShimBriefingAssets";
    constexpr const char* kBriefingOverrideResourceGroup = "General";
    constexpr const char* kBriefingOverrideLocationType = "FileSystem";
    static std::filesystem::path g_BriefingOverrideDirectory;
    static volatile long g_BriefingOverrideInstallerStarted = 0;
    static volatile long g_BriefingOverrideMounted = 0;

    static std::string TrimAscii(std::string value)
    {
        const auto isSpace = [](unsigned char ch) { return std::isspace(ch) != 0; };
        value.erase(value.begin(), std::find_if(value.begin(), value.end(),
            [&](char ch) { return !isSpace(static_cast<unsigned char>(ch)); }));
        value.erase(std::find_if(value.rbegin(), value.rend(),
            [&](char ch) { return !isSpace(static_cast<unsigned char>(ch)); }).base(), value.end());

        if (value.size() >= 2 &&
            ((value.front() == '"' && value.back() == '"') ||
             (value.front() == '\'' && value.back() == '\'')))
        {
            value = value.substr(1, value.size() - 2);
        }
        return value;
    }

    static std::filesystem::path GetGameDirectory()
    {
        char modulePath[MAX_PATH] = {};
        const DWORD length = GetModuleFileNameA(nullptr, modulePath, MAX_PATH);
        if (length == 0 || length >= MAX_PATH)
            return {};
        return std::filesystem::path(modulePath).parent_path();
    }

    static std::filesystem::path FindBriefingOverrideDirectory()
    {
        const std::filesystem::path gameDirectory = GetGameDirectory();
        if (gameDirectory.empty())
            return {};

        std::ifstream enabledModFile(gameDirectory / "modEnabled.dat");
        std::string enabledModPath;
        if (!enabledModFile.is_open() || !std::getline(enabledModFile, enabledModPath))
            return {};

        enabledModPath = TrimAscii(enabledModPath);
        if (enabledModPath.empty())
            return {};

        std::filesystem::path modRoot(enabledModPath);
        if (modRoot.is_relative())
            modRoot = gameDirectory / modRoot;

        const std::filesystem::path overrideDirectory =
            modRoot.lexically_normal() / kBriefingOverrideDirectoryName;
        std::error_code ec;
        if (!std::filesystem::is_directory(overrideDirectory, ec) || ec)
            return {};
        return overrideDirectory;
    }

    static bool TryMountBriefingAssetOverrides()
    {
        if (InterlockedCompareExchange(&g_BriefingOverrideMounted, 0, 0) != 0)
            return true;
        if (g_BriefingOverrideDirectory.empty())
            return false;

        using FnResourceGroupManagerGetSingletonPtr = void*(__cdecl*)();
        using FnResourceGroupExists = bool(__thiscall*)(void*, const std::string&);
        using FnAddResourceLocation = void(__thiscall*)(
            void*, const std::string&, const std::string&, const std::string&, bool, bool);

        FnResourceGroupManagerGetSingletonPtr getResourceGroupManager =
            ResolveOgreExport<FnResourceGroupManagerGetSingletonPtr>(
                "?getSingletonPtr@ResourceGroupManager@Ogre@@SAPAV12@XZ");
        FnResourceGroupExists resourceGroupExists =
            ResolveOgreExport<FnResourceGroupExists>(
                "?resourceGroupExists@ResourceGroupManager@Ogre@@QAE_NABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z");
        FnAddResourceLocation addResourceLocation =
            ResolveOgreExport<FnAddResourceLocation>(
                "?addResourceLocation@ResourceGroupManager@Ogre@@QAEXABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@00_N1@Z");

        if (!getResourceGroupManager || !resourceGroupExists || !addResourceLocation)
            return false;

        void* resourceGroupManager = getResourceGroupManager();
        const std::string groupName = kBriefingOverrideResourceGroup;
        if (!resourceGroupManager || !resourceGroupExists(resourceGroupManager, groupName))
            return false;

        try
        {
            const std::string directory = g_BriefingOverrideDirectory.string();
            const std::string locationType = kBriefingOverrideLocationType;
            addResourceLocation(
                resourceGroupManager,
                directory,
                locationType,
                groupName,
                true,
                true);
            InterlockedExchange(&g_BriefingOverrideMounted, 1);
            Log(L"[BRIEFING] Mounted enabled-mod overrides group=%hs path=%hs\n",
                groupName.c_str(), directory.c_str());
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    static DWORD WINAPI BriefingAssetOverrideInstallerThread(LPVOID)
    {
        for (int i = 0; i < 2400; ++i)
        {
            if (TryMountBriefingAssetOverrides())
                return 0;
            Sleep(50);
        }

        Log(L"[BRIEFING] Timed out waiting to mount enabled-mod overrides path=%hs\n",
            g_BriefingOverrideDirectory.string().c_str());
        return 0;
    }

    static bool TryInstallOgreMaterialCollisionGuard()
    {
        using FnResourceGroupManagerGetSingletonPtr = void*(__cdecl*)();
        using FnMaterialManagerGetSingletonPtr = void*(__cdecl*)();
        using FnGetLoadingListener = OgreMaterialCollisionListener*(__thiscall*)(void*);
        using FnSetLoadingListener = void(__thiscall*)(void*, OgreMaterialCollisionListener*);

        FnResourceGroupManagerGetSingletonPtr getResourceGroupManager =
            ResolveOgreExport<FnResourceGroupManagerGetSingletonPtr>("?getSingletonPtr@ResourceGroupManager@Ogre@@SAPAV12@XZ");
        FnMaterialManagerGetSingletonPtr getMaterialManager =
            ResolveOgreExport<FnMaterialManagerGetSingletonPtr>("?getSingletonPtr@MaterialManager@Ogre@@SAPAV12@XZ");
        FnGetLoadingListener getLoadingListener =
            ResolveOgreExport<FnGetLoadingListener>("?getLoadingListener@ResourceGroupManager@Ogre@@QAEPAVResourceLoadingListener@2@XZ");
        FnSetLoadingListener setLoadingListener =
            ResolveOgreExport<FnSetLoadingListener>("?setLoadingListener@ResourceGroupManager@Ogre@@QAEXPAVResourceLoadingListener@2@@Z");

        if (!getResourceGroupManager || !getMaterialManager || !getLoadingListener || !setLoadingListener)
            return false;

        void* resourceGroupManager = getResourceGroupManager();
        void* materialManager = getMaterialManager();
        if (!resourceGroupManager || !materialManager)
            return false;

        OgreMaterialCollisionListener* current = getLoadingListener(resourceGroupManager);
        if (current == &g_OgreMaterialCollisionListener)
            return true;

        g_OgreMaterialCollisionListener.previous = current;
        setLoadingListener(resourceGroupManager, &g_OgreMaterialCollisionListener);
        if (getLoadingListener(resourceGroupManager) == &g_OgreMaterialCollisionListener)
        {
            Log(L"[OgreMaterialCollision] installed material-only collision guard (latest definition wins)\n");
            return true;
        }

        return false;
    }

    static DWORD WINAPI OgreMaterialCollisionGuardInstallerThread(LPVOID)
    {
        for (int i = 0; i < 2400; ++i)
        {
            if (TryInstallOgreMaterialCollisionGuard())
                return 0;
            Sleep(50);
        }

        Log(L"[OgreMaterialCollision] timed out waiting for Ogre material manager\n");
        return 0;
    }

    enum ManualRefreshSupportPhase : int
    {
        kRefreshSupportEnter = 1,
        kRefreshSupportHandled = 2,
        kRefreshSupportFallback = 3,
    };

    static const wchar_t* ManualRefreshSupportPhaseName(int phase)
    {
        switch (phase)
        {
        case kRefreshSupportEnter: return L"enter";
        case kRefreshSupportHandled: return L"handled";
        case kRefreshSupportFallback: return L"fallback";
        default: return L"unknown";
        }
    }

    static void __cdecl TraceManualRefreshSupport(
        int phase,
        void* frame_ebp,
        void* ctx,
        int32_t delta,
        int32_t helperResult)
    {
        static long s_budget = 160;
        const long remaining = InterlockedDecrement(&s_budget);
        if (remaining < 0)
            return;

        auto* base = reinterpret_cast<uint8_t*>(frame_ebp);
        void* parent = nullptr;
        void* arg8 = nullptr;
        void* localMinus4 = nullptr;
        void* localMinus44 = nullptr;
        void* localMinusA4 = nullptr;
        void* mapObj = nullptr;
        int32_t d94 = 0;
        int32_t d98 = 0;

        if (base)
        {
            TryReadPtr(base + 0x00, parent);
            TryReadPtr(base + 0x08, arg8);
            TryReadPtr(base - 0x04, localMinus4);
            TryReadPtr(base - 0x44, localMinus44);
            TryReadPtr(base - 0xA4, localMinusA4);
            TryReadI32(base - 0x94, d94);
            TryReadI32(base - 0x98, d98);
        }

        __try
        {
            if (g_MapListObject)
                mapObj = *g_MapListObject;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            mapObj = nullptr;
        }

        Log(L"[REFRESHDBG] phase=%ls frame=0x%08X ctx=0x%08X arg8=0x%08X parent=0x%08X m4=0x%08X m44=0x%08X ma4=0x%08X d94=%d d98=%d delta=%d helper=%d hopCtx=0x%08X mapObj=0x%08X savedIdx=%d savedState=%d haveSaved=%d\n",
            ManualRefreshSupportPhaseName(phase),
            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(frame_ebp)),
            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(ctx)),
            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(arg8)),
            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(parent)),
            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(localMinus4)),
            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(localMinus44)),
            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(localMinusA4)),
            d94,
            d98,
            delta,
            helperResult,
            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_HopFix3Context)),
            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(mapObj)),
            g_SavedMapIndex,
            g_SavedScrollState,
            g_HaveSavedScrollState ? 1 : 0);

        TraceMapRefreshFrame(L"ManualRefreshSupport", frame_ebp);
        if (ctx)
            TraceMapRefreshContext(L"ManualRefreshSupport", ctx);
    }
}

// -----------------------------------------------------------------------
// Hop-Fix 1/3
// Purpose: Save the selected entry and visible row before the list rebuild.
// This workshop map-list jump fix was inspired by the logic of earlier
// closed-source patches we reverse-engineered, but the implementation here is
// a clean-room reconstruction.
// Reverse-engineering-confirmed reference pipeline:
//   Hook 1 -> FUN_1000CAF0 -> original call at 0x005D4260
// The JMP overwrites:
//   MOV EAX,[EBP-4]
//   MOV ECX,[EAX+0x138] (partially)
// We execute the save helper first, then replay the original call setup.
// -----------------------------------------------------------------------
void __declspec(naked) __cdecl Trampoline_HopFix1()
{
    static const char* name = "Trampoline_HopFix1";
    __asm
    {
        pushfd
        pushad
        push name
        call LogHit
        add  esp, 4
        popad
        popfd

        pushad
        push ebp
        push kTraceHopFix1
        call TraceMapRefreshSiteFrame
        add  esp, 8
        popad

        mov  eax, [ebp - 4]          // 8B 45 FC
        mov  [ebp - 4], eax          // 89 45 FC
        mov  ecx, [ebp - 4]
        call SaveMapListSelection
        mov  eax, [ebp - 4]
        mov  ecx, [eax + 0x138]
        call [g_BZRFnPtr_HopFix1]
        jmp  [g_RetAddr_HopFix1]
    }
}

// -----------------------------------------------------------------------
// Hop-Fix 2/3
// Site: 0x00799279 (multiplayer create-room screen builder)
// Original bytes:
//   6A 00                   push 0
//   8B 85 5C FF FF FF       mov eax, [ebp-0xA4]   ; screen object
//   8B 88 7C 01 00 00       mov ecx, [eax+0x17C]  ; filter list widget
//   E8 ..                   call SetSelectedIndex (0x007CAFA0)
// Purpose: Reselect the saved entry after the list rebuild completes.
// The helper MUST end with the equivalent of the original select-by-index
// call in every path it can: the engine reads the selected entry's name
// right after this site and passes it to a std::string ctor with no null
// check, so leaving the fresh list at index -1 crashes the game (seen on
// Steam 2026-07-19 in the "rebuilding_room" pass when hosting).
// The screen object comes from the frame local [ebp-0xA4], exactly like the
// original instructions; the old global 0x0094555C double-deref handed the
// helper the screen's vtable pointer, so the helper always bailed out and
// the select(0) we overwrote never ran.
// -----------------------------------------------------------------------
void __declspec(naked) __cdecl Trampoline_HopFix2()
{
    static const char* name = "Trampoline_HopFix2";
    __asm
    {
        pushfd
        pushad
        push name
        call LogHit
        add  esp, 4
        popad
        popfd

        // eax/ecx are clobbered by the original instructions we replaced,
        // so they are free here.
        mov  ecx, [ebp - 0xA4]
        test ecx, ecx
        jz   hop2_done
        call RestoreMapListSelection
hop2_done:
        jmp  [g_RetAddr_HopFix2]
    }
}

// -----------------------------------------------------------------------
// Hop-Fix 3/3
// Purpose: Restore the visible row after the selection has been restored.
// Reverse-engineering-confirmed helper replays the native list-step
// function once per saved visible row and then returns to the original flow.
// -----------------------------------------------------------------------
void __declspec(naked) __cdecl Trampoline_HopFix3()
{
    static const char* name = "Trampoline_HopFix3";
    __asm
    {
        pushfd
        pushad
        push name
        call LogHit
        add  esp, 4
        popad
        popfd

        pushad
        push ebp
        push kTraceHopFix3
        call TraceMapRefreshSiteFrame
        add  esp, 8
        popad

        call edx
        mov  eax, [ebp - 0xA4]
        mov  [ebp - 4], eax
        mov  ecx, [ebp - 4]
        call RestoreMapListVisibleIndex
        push 0x930                     // 68 30 09 00 00
        jmp  [g_RetAddr_HopFix3]
    }
}

// -----------------------------------------------------------------------
// Map List Fix Support 1/3
// Site: 0x00799774 inside FUN_00799770
//
// Stock is a thiscall wrapper:
//   mov [ebp-4], ecx          ; list widget
//   mov eax, [ebp+8]          ; signed wheel/key delta
//   push eax
//   mov ecx, [ebp-4]
//   call FUN_007a3bd0         ; thiscall (ecx=list, stack=delta)
//   return 1
//
// FUN_007a3bd0 steps the list by 120-unit notches via ScrollUp 0x007CB500
// / ScrollDown 0x007CB540, both thiscalls that read [this+0x150].
//
// The previous reconstruction called ScrollUpdateHelper after overwriting
// [ebp-4] with the delta, then invoked ScrollUp as a cdecl with leftover
// ecx. That first-chance AV'd (esi=0) on every wheel tick and the fallback
// used [[ebp]+0x1C8] (a stack frame, not the widget). Replay stock.
// Hop-Fix 1/2/3 still save/restore the selection across list rebuilds.
// -----------------------------------------------------------------------
void __declspec(naked) __cdecl Trampoline_MapListFixSupport1()
{
    static const char* name = "Trampoline_MapListFixSupport1";
    __asm
    {
        pushfd
        pushad
        push name
        call LogHit
        add  esp, 4
        popad
        popfd

        pushad
        push ebp
        push kTraceMapListFixSupport1
        call TraceMapRefreshSiteFrame
        add  esp, 8
        popad

        pushad
        push 1
        push dword ptr [ebp + 8]
        push ecx
        push ebp
        push kRefreshSupportEnter
        call TraceManualRefreshSupport
        add  esp, 20
        popad

        mov  [ebp - 4], ecx
        mov  eax, [ebp + 8]
        push eax
        mov  ecx, [ebp - 4]
        call [g_BZRFn_MapListFixSupport1]

        pushad
        push eax
        push dword ptr [ebp + 8]
        push dword ptr [ebp - 4]
        push ebp
        push kRefreshSupportHandled
        call TraceManualRefreshSupport
        add  esp, 20
        popad

        jmp  [g_RetAddr_MapListFixSupport1]
    }
}

// -----------------------------------------------------------------------
// Map Sorting
// Site: 0x007680D6
// Original bytes:
//   89 4D F8          mov [ebp-0x08], ecx
//   0F B6 45 FF       movzx eax, byte ptr [ebp-0x01]
// We overwrite first 5 bytes, so replay both instructions and return to +7.
//
// NOTE: The scroll-state capture previously read [ebp-0xA4] / [eax+0x17C]
// which are GOG-specific stack frame offsets.  On Steam builds the layout
// differs, so dereferencing them crashed (0xc0000005).
// We now attempt the capture in a SEH-protected helper; if the offsets are
// wrong the capture is silently skipped Ã¢â‚¬â€ the hop-fix still works, it just
// won't know the pre-refresh scroll position for this path.
// -----------------------------------------------------------------------

// Safe helper called from asm Ã¢â‚¬â€ SEH-protected so we never crash
static void __cdecl SafeCapture_MapSorting(void* frame_ebp)
{
    // The frame walk below is validated only for GOG.  Steam publishes
    // g_EnableScrollRestore=false during pointer resolution; return before
    // dereferencing any GOG stack-frame candidates so even a handled
    // first-chance access violation cannot perturb frontend startup.
    if (!g_EnableScrollRestore)
        return;

    __try
    {
        auto base = reinterpret_cast<uint8_t*>(frame_ebp);
        // Try reading the map list context the same way HopFix3 does
        void* ctx_outer = *reinterpret_cast<void**>(base - 0xA4);
        if (!ctx_outer) return;
        void* ctx_inner = *reinterpret_cast<void**>(
            reinterpret_cast<uint8_t*>(ctx_outer) + 0x17C);
        if (!ctx_inner) return;
        CaptureScrollStateFromContext(ctx_inner);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        // Offsets don't match this build Ã¢â‚¬â€ silently skip
    }
}

void __declspec(naked) __cdecl Trampoline_Probe_MapSorting()
{
    static const char* name = "Trampoline_Probe_MapSorting";
    __asm
    {
        pushfd
        pushad
        push name
        call LogHit
        add  esp, 4
        popad
        popfd

        // Try to capture scroll state via SEH-protected helper
        pushad
        push ebp
        push kTraceMapSorting
        call TraceMapRefreshSiteFrame
        add  esp, 8
        push ebp
        call SafeCapture_MapSorting
        add  esp, 4
        popad

        // Replay the original instructions we overwrote
        mov  [ebp - 8], ecx
        movzx eax, byte ptr [ebp - 1]
        jmp  [g_RetAddr_Probe_MapSorting]
    }
}

// -----------------------------------------------------------------------
// Vehicle List Mod Fix 1/4 (Force Mod-Scoped Assets 1/3)
// Site: 0x00766C4A (CALL 0x00481AF0)
// Stub calls 0x481EA0, then the original 0x481AF0, then jumps to the return
// address after the original stack cleanup.
// -----------------------------------------------------------------------
void __declspec(naked) __cdecl Trampoline_VehicleListModFix1()
{
    static const char* name = "Trampoline_VehicleListModFix1";
    __asm
    {
        pushfd
        pushad
        push name
        call LogHit
        add  esp, 4
        popad
        popfd

        pop  dword ptr [ebp - 4]
        push dword ptr [ebp - 4]
        call dword ptr [g_BzrFn_VehicleFixPre]
        push dword ptr [ebp - 4]
        call dword ptr [g_BzrFn_VehicleFixOrig]
        add  esp, 4
        jmp  [g_RetAddr_VehicleListModFix1]
    }
}

// -----------------------------------------------------------------------
// Vehicle List Mod Fix 4/4 (Force Mod-Scoped Assets 3/3)
// Site: 0x00798BD9 (PUSH ECX)
// -----------------------------------------------------------------------
void __declspec(naked) __cdecl Trampoline_VehicleListModFix4()
{
    static const char* name = "Trampoline_VehicleListModFix4";
    __asm
    {
        pushfd
        pushad
        push name
        call LogHit
        add  esp, 4
        popad
        popfd

        mov  [g_VehicleListParam], ecx
        call VehicleListModFix4Helper
        jmp  [g_RetAddr_VehicleListModFix4]
    }
}

void InstallOgreMaterialCollisionGuard()
{
    if (InterlockedCompareExchange(&g_OgreMaterialCollisionInstallerStarted, 1, 0) != 0)
        return;

    if (TryInstallOgreMaterialCollisionGuard())
        return;

    HANDLE thread = CreateThread(nullptr, 0, OgreMaterialCollisionGuardInstallerThread, nullptr, 0, nullptr);
    if (thread)
    {
        CloseHandle(thread);
        return;
    }

    g_OgreMaterialCollisionInstallerStarted = 0;
    Log(L"[OgreMaterialCollision] failed to start installer thread\n");
}

void InstallBriefingAssetOverrides()
{
    if (InterlockedCompareExchange(&g_BriefingOverrideInstallerStarted, 1, 0) != 0)
        return;

    g_BriefingOverrideDirectory = FindBriefingOverrideDirectory();
    if (g_BriefingOverrideDirectory.empty())
    {
        Log(L"[BRIEFING] No enabled-mod %hs directory; stock briefing assets remain active\n",
            kBriefingOverrideDirectoryName);
        return;
    }

    if (TryMountBriefingAssetOverrides())
        return;

    HANDLE thread = CreateThread(nullptr, 0, BriefingAssetOverrideInstallerThread, nullptr, 0, nullptr);
    if (thread)
    {
        CloseHandle(thread);
        return;
    }

    Log(L"[BRIEFING] Failed to start override installer thread path=%hs\n",
        g_BriefingOverrideDirectory.string().c_str());
}

// -----------------------------------------------------------------------
// BZRNET Integration Host
// Site: 0x00743C05
// -----------------------------------------------------------------------
void __declspec(naked) __cdecl Trampoline_BzrnetHost()
{
    static const char* name = "Trampoline_BzrnetHost";
    __asm
    {
        pushfd
        pushad
        push name
        call LogHit
        add  esp, 4
        popad
        popfd

        mov  byte ptr [ebp - 4], 0x0C
        lea  eax, [ebp - 0x100]
        push eax
        lea  ecx, [ebp - 0xB8]
        push ecx
        mov  edx, [ebp - 0x26C]
        mov  [g_BzrnetHostObj], edx
        add  edx, 0x28
        push edx
        mov  eax, [ebp - 0x26C]
        mov  edx, [eax]
        mov  ecx, [ebp - 0x26C]
        mov  eax, [edx + 0x1C]
        call eax

    host_done:
        jmp  [g_RetAddr_BzrnetHost]
    }
}

// -----------------------------------------------------------------------
// BZRNET Integration Client
// Site: 0x0073E71C
// -----------------------------------------------------------------------
void __declspec(naked) __cdecl Trampoline_BzrnetClient()
{
    static const char* name = "Trampoline_BzrnetClient";
    __asm
    {
        pushfd
        pushad
        push name
        call LogHit
        add  esp, 4
        popad
        popfd

        mov  byte ptr [ebp - 4], 0x07
        lea  ecx, [ebp - 0x40]
        push ecx
        lea  edx, [ebp - 0xA0]
        push edx
        mov  eax, [ebp - 0xBC]
        mov  [g_BzrnetClientObj], eax
        add  eax, 0x28
        push eax
        mov  ecx, [ebp - 0xBC]
        mov  edx, [ecx]
        mov  ecx, [ebp - 0xBC]
        mov  eax, [edx + 0x1C]
        call eax

    client_done:
        jmp  [g_RetAddr_BzrnetClient]
    }
}

// -----------------------------------------------------------------------
// Custom /help + /ban command handler
// Site: 0x0062480B
// -----------------------------------------------------------------------
void __declspec(naked) __cdecl Trampoline_CommandHelp()
{
    static const char* name = "Trampoline_CommandHelp";
    __asm
    {
        pushfd
        pushad
        push name
        call LogHit
        add  esp, 4
        popad
        popfd

        mov  edx, [ebp + 0x0C]
        movzx eax, byte ptr [ebp + 0x08]
        push edx
        push eax
        call HandleCommandHelpBan
        add  esp, 8
        test al, al
        jnz  cmd_handled
        jmp  [g_RetAddr_CommandHelpFallback]
    cmd_handled:
        jmp  [g_RetAddr_CommandHelpHandled]
    }
}

// -----------------------------------------------------------------------
// Joiner Event Hook
// Site: 0x0073F430
// Original: CALL 0x00742560
// -----------------------------------------------------------------------
void __declspec(naked) __cdecl Trampoline_JoinerEventHook()
{
    static const char* name = "Trampoline_JoinerEventHook";
    __asm
    {
        pushfd
        pushad
        push name
        call LogHit
        add  esp, 4
        popad
        popfd

        call dword ptr [g_BZRFnPtr_JoinerEventOriginal]

        mov  eax, [ebp + 0x10]
        push eax
        mov  eax, [ebp + 0x0C]
        push eax
        mov  eax, [ebp + 0x08]
        push eax
        call HandleJoinerEvent
        add  esp, 12
        jmp  [g_RetAddr_JoinerEventHook]
    }
}

// -----------------------------------------------------------------------
// Ban Button Hook 1/2
// Site: 0x007D0A2F
// -----------------------------------------------------------------------
void __declspec(naked) __cdecl Trampoline_BanButtonHook1()
{
    static const char* name = "Trampoline_BanButtonHook1";
    __asm
    {
        pushfd
        pushad
        push name
        call LogHit
        add  esp, 4
        popad
        popfd

        movzx eax, byte ptr [ebp + 0x20]
        mov  [g_BanFlag], eax
        mov  ecx, [ebp + 8]
        mov  [g_BanParentHost], ecx
        movss xmm0, [ebp + 0x0C]
        movss [g_BanX], xmm0
        movss xmm0, [ebp + 0x10]
        movss [g_BanY], xmm0
        cmp  dword ptr [g_BanFlag], 0
        setne cl
        call BanButtonCreateHost
        mov  eax, [g_BanFlag]
        test eax, eax
        jmp  [g_RetAddr_BanHook1]
    }
}

// -----------------------------------------------------------------------
// Ban Button Hook 2/2
// Site: 0x007A6913
// -----------------------------------------------------------------------
void __declspec(naked) __cdecl Trampoline_BanButtonHook2()
{
    static const char* name = "Trampoline_BanButtonHook2";
    __asm
    {
        pushfd
        pushad
        push name
        call LogHit
        add  esp, 4
        popad
        popfd

        mov  ecx, [ebp - 0xD8]
        mov  [g_BanParentClient], ecx
        call BanButtonCreateClient
        // Displaced `mov dword ptr [ebp-4],-1` (C7 45 FC FF FF FF FF): the
        // whole EH state, not one byte of it.
        mov  dword ptr [ebp - 4], 0xFFFFFFFF
        jmp  [g_RetAddr_BanHook2]
    }
}

// -----------------------------------------------------------------------
// AutoSave Load Button Hook
// Site: 0x0078B45A
// Replays: mov eax, [0x0091830C], through g_AutoSaveLoadReplayGlobal (read
// from the site before patching, so a ported build replays its own global)
// -----------------------------------------------------------------------
void __declspec(naked) __cdecl Trampoline_AutoSaveLoadButtonHook()
{
    static const char* name = "Trampoline_AutoSaveLoadButtonHook";
    __asm
    {
        pushfd
        pushad
        push name
        call LogHit
        add  esp, 4
        popad
        popfd

        mov  eax, [g_AutoSaveLoadReplayGlobal]
        mov  eax, [eax]
        pushad
        push ebp
        call AutoSaveLoadButtonCreateFromFrame
        add  esp, 4
        popad
        jmp  [g_RetAddr_AutoSaveLoadHook]
    }
}

void __declspec(naked) __cdecl Trampoline_RestartMissionPauseHook()
{
    __asm
    {
        jmp RestartMissionPauseHook
    }
}

void __declspec(naked) __cdecl Trampoline_RestartMissionFailureHook()
{
    __asm
    {
        jmp RestartMissionFailureHook
    }
}

// -----------------------------------------------------------------------
// TurretCraft aim pitch multiplier
// Site: 0x005F1838
// Original bytes: movss xmm0, [0x008A2584]  (0.5f)
// -----------------------------------------------------------------------
void __declspec(naked) __cdecl Trampoline_TurretCraftAimPitchMultiplier()
{
    __asm
    {
        movss xmm0, dword ptr [g_TurretAimPitchMultiplier]
        jmp   [g_RetAddr_TurretCraftAimPitchMultiplier]
    }
}

// -----------------------------------------------------------------------
// TurretTank aim pitch multiplier
// Site: 0x005F561A
// Original bytes: movss xmm0, [0x008A2584]  (0.5f)
// -----------------------------------------------------------------------
void __declspec(naked) __cdecl Trampoline_TurretTankAimPitchMultiplier()
{
    __asm
    {
        movss xmm0, dword ptr [g_TurretAimPitchMultiplier]
        jmp   [g_RetAddr_TurretTankAimPitchMultiplier]
    }
}

// -----------------------------------------------------------------------
// Team under-attack alert hooks
// Sites:
//   0x00494D35
//   0x0050E6DD
// Original block:
//   compare against 0x009173D0, play "cgrowl.wav", then set next alert time.
// We replace the whole block so the shim can honor campaign persistent config.
// -----------------------------------------------------------------------
void __declspec(naked) __cdecl Trampoline_UnderAttackAlertHook1()
{
    __asm
    {
        pushfd
        pushad
        push dword ptr [ebp - 1B8h]
        call HandleUnderAttackAlert
        add  esp, 4
        popad
        popfd
        jmp  [g_RetAddr_UnderAttackAlertHook1]
    }
}

void __declspec(naked) __cdecl Trampoline_UnderAttackAlertHook2()
{
    __asm
    {
        pushfd
        pushad
        push dword ptr [ebp - 1D0h]
        call HandleUnderAttackAlert
        add  esp, 4
        popad
        popfd
        jmp  [g_RetAddr_UnderAttackAlertHook2]
    }
}

void __declspec(naked) __cdecl Trampoline_OffensiveAttackRevealHook()
{
    __asm
    {
        mov  ecx, [ebp - 8]
        mov  edx, [ebp - 8]
        mov  eax, [edx + 1Ch]
        mov  [ecx + 24h], eax

        pushfd
        pushad
        push dword ptr [ebp - 8]
        call RevealProcessOwnerPerceivedTeamOnAttackStateEntry
        add  esp, 4
        popad
        popfd

        jmp  [g_RetAddr_OffensiveAttackRevealHook]
    }
}

void __declspec(naked) __cdecl Trampoline_TurretTankAttackRevealHook()
{
    __asm
    {
        mov  edx, [ebp - 8]
        mov  eax, [ebp - 8]
        mov  ecx, [eax + 1Ch]
        mov  [edx + 24h], ecx

        pushfd
        pushad
        push dword ptr [ebp - 8]
        call RevealProcessOwnerPerceivedTeamOnAttackStateEntry
        add  esp, 4
        popad
        popfd

        jmp  [g_RetAddr_TurretTankAttackRevealHook]
    }
}

// -----------------------------------------------------------------------
// HoverCraft Engine Flame Emit Hook
// Sites:
//   0x004EAD77
//   0x004EAFDE
// Original target:
//   EngineFlame::AddFlame(this=ecx, transform, scale)
// -----------------------------------------------------------------------
void __declspec(naked) __cdecl Trampoline_EngineFlameHoverCraftEmit()
{
    __asm
    {
        mov  eax, [esp + 4]
        mov  edx, [esp + 8]
        push dword ptr [ebp - 0x698]
        push edx
        push eax
        push ecx
        call EngineFlameHoverCraftEmitHook
        add  esp, 16
        ret  8
    }
}

// ---------------------------------------------------------------------------
// AI weapon-mask hardpoint selection.
//
// Each of these replaces one `call rel32` to a __thiscall engine routine, so on
// entry ecx holds the object, [esp] is the return address, [esp+4] is the single
// stack argument, and the callee owns that argument (ret 4).
//
// ebp still belongs to the patched routine's own frame -- nothing here builds a
// frame -- which is how the owning craft is recovered. The C helpers verify the
// recovered craft actually owns the carrier before using it, so frame drift in a
// future build falls back to stock rather than reading arbitrary memory.
// ---------------------------------------------------------------------------

// ArtilleryProcess::DoAttack @ 0x00475B30; patch the GetWeapon call at
// 0x00475DDB. [ebp-0x250] is the ArtilleryProcess*, stored at 0x00475B45.
void __declspec(naked) __cdecl Trampoline_ArtilleryWeaponSelect()
{
    __asm
    {
        mov  eax, [ebp - 0x250]     // ArtilleryProcess*
        push eax                    // arg3: process
        push dword ptr [esp + 8]    // arg2: slot
        push ecx                    // arg1: carrier
        call OpenShimArtillerySelectWeapon
        add  esp, 12
        ret  4
    }
}

// LayMinesTask::DoArrived @ 0x005128D0; patch the GetWeapon call at 0x005128F6,
// whose slot argument is the literal 0 pushed at 0x005128F1.
// [ebp-0x0C] is the LayMinesTask*, stored at 0x005128D6.
void __declspec(naked) __cdecl Trampoline_LayMinesWeaponSelect()
{
    __asm
    {
        mov  eax, [ebp - 0x0C]      // LayMinesTask*
        push eax                    // arg3: task
        push dword ptr [esp + 8]    // arg2: slot (stock literal 0)
        push ecx                    // arg1: carrier
        call OpenShimLayMinesGetWeapon
        add  esp, 12
        ret  4
    }
}

// LayMinesTask::DoArrived; patch the SetSelected call at 0x00512921, whose mask
// argument is the literal 1 pushed at 0x0051291C.
void __declspec(naked) __cdecl Trampoline_LayMinesSetSelected()
{
    __asm
    {
        mov  eax, [ebp - 0x0C]      // LayMinesTask*
        push eax                    // arg3: task
        push dword ptr [esp + 8]    // arg2: mask (stock literal 1)
        push ecx                    // arg1: carrier
        call OpenShimLayMinesSetSelected
        add  esp, 12
        ret  4
    }
}


// ArtilleryProcess::DoAttack synchronized volley.
//
// Unlike the three hooks above, this one does not replace a `call rel32` to a
// __thiscall routine. It replaces the five bytes of an indirect virtual call:
//
//     8B 42 08    mov  eax, [edx + 8]     ; Weapon::Trigger from the vtable
//     FF D0       call eax
//
// The four sites (0x00476AB5, 0x00476DAC, 0x00476F0B, 0x00476F74) all have that
// exact 5-byte shape with the weapon already loaded into ecx by the preceding
// instruction, so a CALL rel32 fits the window exactly and nothing straddles.
// Two of them spell it `8B 50 08 / FF D2` instead; the byte guards in
// scripts/patches.json pin each site's own encoding.
//
// eax, ecx and edx are all dead after the original sequence -- the site
// discards Trigger's return value -- so this clobbers nothing the caller reads.
// ebp still belongs to DoAttack's frame, which is how the ArtilleryProcess is
// recovered; the C helper refuses to extend the shot unless the weapon it was
// handed is actually found in that process's own carrier.
void __declspec(naked) __cdecl Trampoline_ArtilleryTriggerVolley()
{
    __asm
    {
        mov  eax, [ebp - 0x250]     // ArtilleryProcess*
        push eax                    // arg2: process
        push ecx                    // arg1: weapon
        call OpenShimArtilleryTriggerVolley
        add  esp, 8
        ret
    }
}

// ---------------------------------------------------------------------------
// LensFlare::~LensFlare singleton guards (atexit-time MaterialManager teardown).
//
// FUN_004F9250 is a destructor: it writes its own vtable pointers into this+0x00,
// this+0x28 and this+0x2C, then calls Ogre::RenderQueueListener's destructor at
// this+0x28. It is reached only from the atexit thunk 0x00866C60
// (`mov ecx,0x009B7C28; call 0x004F9250; pop ebp; ret`), i.e. during CRT exit.
//
// Twice it calls Ogre::MaterialManager::getSingleton through the IAT slot
// 0x00869EC0, keeps the result in a local, and dereferences it straight away to
// reach vtable +0x38. Static destruction order has already taken MaterialManager
// down, so the singleton is null and the dereference faults. Each site has the
// same shape, offset only by the stack displacement:
//
//     call dword ptr [00869ec0]   ; MaterialManager::getSingleton
//     mov  [ebp-0x4C], eax        ; ...and [ebp-0x50] at the second site
//     lea  ecx, [ebp-0x28h]       ; ...and [ebp-0x40h] at the second site
//     push ecx                     ; the local std::string, still on the stack
//     mov  edx, [ebp-0x4C]         ; <- 0x004F92F1, and 0x004F935C. 5 stolen bytes.
//     mov  eax, [edx]              //    faults here when the singleton is null
//     mov  ecx, [ebp-0x4C]
//     mov  edx, [eax+38h]
//     call edx                     ; callee-cleaned: no stack adjust follows it
//     mov  byte [ebp-0x4], 2       ; <- 0x004F92FE, and 0x004F9369
//
// Null path: pop the argument the stock code already pushed, then resume at the
// state byte, so the local std::string is still destroyed and the rest of the
// destructor runs untouched. Non-null path: replay both stolen instructions and
// resume at site+5, which is bit-identical to stock.
//
// ECX is the only scratch register used, and it is dead on both paths -- the
// resume block at site+5 loads it from [ebp-0x4C] and the skip target at site+13
// does not read it. EBX is callee-saved in the destructor's frame and is left
// alone.
//
// The two destinations are derived from the site's own address (site+5 and
// site+13) so no second build-specific address is baked into the guard; the
// site itself comes from the LensFlareMatMgrGuardSite1/2 static_pointers.
// ---------------------------------------------------------------------------
void __declspec(naked) __cdecl Trampoline_LensFlareMatMgrGuard1()
{
    static const char* name = "Trampoline_LensFlareMatMgrGuard1";
    __asm
    {
        pushfd
        pushad
        push name
        call LogHit
        add  esp, 4
        popad
        popfd

        mov  edx, [ebp - 0x4C]      // replay: MaterialManager* from getSingleton
        test edx, edx
        jz   null_site
        mov  eax, [edx]              // replay: vtable
        mov  ecx, [g_Site_LensFlareMatMgrGuard1]
        add  ecx, 5
        jmp  ecx                     // resume after the stolen instructions

    null_site:
        pop  ecx                     // balance the pushed std::string argument
        mov  ecx, [g_Site_LensFlareMatMgrGuard1]
        add  ecx, 0Dh
        jmp  ecx                     // resume past the virtual call
    }
}

void __declspec(naked) __cdecl Trampoline_LensFlareMatMgrGuard2()
{
    static const char* name = "Trampoline_LensFlareMatMgrGuard2";
    __asm
    {
        pushfd
        pushad
        push name
        call LogHit
        add  esp, 4
        popad
        popfd

        mov  edx, [ebp - 0x50]      // replay: MaterialManager* from getSingleton
        test edx, edx
        jz   null_site
        mov  eax, [edx]              // replay: vtable
        mov  ecx, [g_Site_LensFlareMatMgrGuard2]
        add  ecx, 5
        jmp  ecx                     // resume after the stolen instructions

    null_site:
        pop  ecx                     // balance the pushed std::string argument
        mov  ecx, [g_Site_LensFlareMatMgrGuard2]
        add  ecx, 0Dh
        jmp  ecx                     // resume past the virtual call
    }
}

} // namespace BZROpenShim
