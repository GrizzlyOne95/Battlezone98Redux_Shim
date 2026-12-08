// Per-frame cache for Ogre::MovableObject::getReceivesShadows.
//
// RenderQueue::processVisibleObject asks every visible object whether it
// receives shadows, once per traversal: each shadow cascade camera and the
// main and glow cameras. The answer is an OR of getReceiveShadows() over the
// materials of the object's renderables, reached through a visitor that calls
// getTechnique() (a material scheme lookup) on every renderable. The material
// does not depend on the camera or the active scheme, so within one frame
// every traversal computes the same answer; this caches it per object for
// the current Ogre frame number. The value only feeds the receiver bounds
// used to fit the shadow cameras.
//
// [Fixes] ReceiveShadowsCache = 0 (or OPENSHIM_DISABLE_RECEIVE_SHADOWS_CACHE=1)
// leaves the export unpatched.

#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "openshim_ini.h"
#include "patcher.h"
#include "shim_log.h"

#include <Windows.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            using FnGetReceivesShadows = bool(__fastcall*)(void* self, void* edx);
            using FnRootGetSingletonPtr = void*(__cdecl*)();
            using FnRootGetNextFrameNumber = unsigned long(__fastcall*)(void* self, void* edx);

            InlineDetour32 g_ReceiveShadowsDetour = {};
            FnGetReceivesShadows g_ReceiveShadowsOriginal = nullptr;
            FnRootGetSingletonPtr g_RootGetSingletonPtr = nullptr;
            FnRootGetNextFrameNumber g_RootGetNextFrameNumber = nullptr;
            bool g_ReceiveShadowsCacheInstalled = false;
            bool g_ReceiveShadowsCacheAttempted = false;
            volatile LONG g_ReceiveShadowsCacheThread = 0;

            // Direct-mapped: a collision only costs a recompute.
            constexpr uint32_t kCacheBits = 12;
            struct CacheEntry
            {
                const void* object;
                uint32_t frameTag; // Ogre frame number + 1; 0 = empty
                bool receives;
            };
            CacheEntry g_Cache[1u << kCacheBits] = {};

            // One-time census, 600 frames after the first cached call.
            uint32_t g_CensusStartTag = 0;
            uint32_t g_CensusHits = 0;
            uint32_t g_CensusMisses = 0;
            bool g_CensusLogged = false;

            void CountCensus(uint32_t tag, bool hit)
            {
                if (g_CensusLogged)
                    return;
                if (g_CensusStartTag == 0)
                    g_CensusStartTag = tag;
                ++(hit ? g_CensusHits : g_CensusMisses);
                if (tag - g_CensusStartTag >= 600)
                {
                    g_CensusLogged = true;
                    Log(L"[RECVSHADOWCACHE] 600 frames: %u cached answers, %u computed\n",
                        g_CensusHits, g_CensusMisses);
                }
            }

            inline uint32_t CacheIndex(const void* object)
            {
                const uint32_t key = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(object)) >> 3;
                return (key * 2654435761u) >> (32 - kCacheBits);
            }

            // Same OgreMain helper as ogre_entity_frustum_cull.cpp: the export
            // may be a bare E9 thunk, and the detour must patch the body.
            void* ResolveOgreBody(HMODULE ogre, const char* mangledName)
            {
                auto* address = reinterpret_cast<uint8_t*>(GetProcAddress(ogre, mangledName));
                if (!address)
                    return nullptr;
                if (address[0] == 0xE9)
                {
                    int32_t relative = 0;
                    std::memcpy(&relative, address + 1, sizeof(relative));
                    return address + 5 + relative;
                }
                return address;
            }

            bool __fastcall GetReceivesShadowsHook(void* self, void* /*edx*/)
            {
                // Ogre renders on one thread: the first caller claims the
                // table and any other thread passes through, so no lock.
                const LONG thread = static_cast<LONG>(GetCurrentThreadId());
                if (g_ReceiveShadowsCacheThread == 0)
                    InterlockedCompareExchange(&g_ReceiveShadowsCacheThread, thread, 0);
                if (g_ReceiveShadowsCacheThread == thread)
                {
                    void* const root = g_RootGetSingletonPtr();
                    if (root)
                    {
                        const uint32_t tag =
                            static_cast<uint32_t>(g_RootGetNextFrameNumber(root, nullptr)) + 1u;
                        CacheEntry& entry = g_Cache[CacheIndex(self)];
                        if (entry.object == self && entry.frameTag == tag)
                        {
                            CountCensus(tag, true);
                            return entry.receives;
                        }
                        CountCensus(tag, false);
                        const bool receives = g_ReceiveShadowsOriginal(self, nullptr);
                        entry.object = self;
                        entry.frameTag = tag;
                        entry.receives = receives;
                        return receives;
                    }
                }
                return g_ReceiveShadowsOriginal(self, nullptr);
            }
        }

        void InstallReceiveShadowsCacheIfEnabled()
        {
            if (g_ReceiveShadowsCacheInstalled || g_ReceiveShadowsCacheAttempted)
                return;
            HMODULE ogre = GetModuleHandleA("OgreMain.dll");
            if (!ogre)
                return; // retried once OgreMain is loaded
            g_ReceiveShadowsCacheAttempted = true;

            std::string text;
            if (TryGetUserConfigString("Fixes", "ReceiveShadowsCache", text) && std::atoi(text.c_str()) == 0)
            {
                Log(L"[RECVSHADOWCACHE] Disabled by [Fixes] ReceiveShadowsCache = 0\n");
                return;
            }
            if (EnvFlagEnabled("OPENSHIM_DISABLE_RECEIVE_SHADOWS_CACHE"))
            {
                Log(L"[RECVSHADOWCACHE] Disabled by environment\n");
                return;
            }

            void* const body = ResolveOgreBody(ogre, "?getReceivesShadows@MovableObject@Ogre@@QAE_NXZ");
            g_RootGetSingletonPtr = reinterpret_cast<FnRootGetSingletonPtr>(
                ResolveOgreBody(ogre, "?getSingletonPtr@Root@Ogre@@SAPAV12@XZ"));
            g_RootGetNextFrameNumber = reinterpret_cast<FnRootGetNextFrameNumber>(
                ResolveOgreBody(ogre, "?getNextFrameNumber@Root@Ogre@@QBEKXZ"));
            if (!body || !g_RootGetSingletonPtr || !g_RootGetNextFrameNumber)
            {
                Log(L"[RECVSHADOWCACHE] OgreMain exports missing; not installed\n");
                return;
            }

            // push ebp; mov ebp,esp; push -1  -- 5 bytes, no relative operands.
            static const uint8_t kExpected[] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF };
            if (!InstallInlineDetour32(
                    g_ReceiveShadowsDetour,
                    reinterpret_cast<uintptr_t>(body),
                    reinterpret_cast<void*>(GetReceivesShadowsHook),
                    sizeof(kExpected),
                    kExpected,
                    sizeof(kExpected),
                    reinterpret_cast<void* volatile*>(&g_ReceiveShadowsOriginal)))
            {
                Log(L"[RECVSHADOWCACHE] Prologue mismatch at 0x%08X; not installed\n",
                    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(body)));
                return;
            }
            g_ReceiveShadowsCacheInstalled = true;
            Log(L"[RECVSHADOWCACHE] Installed at 0x%08X\n",
                static_cast<uint32_t>(reinterpret_cast<uintptr_t>(body)));
        }
    }
}
