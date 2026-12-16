// Restores TRO 1.3's [CraftClass] cloakOnSound and cloakOffSound ODF keys.
//
// Stock Redux 2.2.301 ignores both keys in CraftClass::Init (0x004AF360) and
// hard-codes "cloakon.wav" in Craft::Cloak (0x004AE9DC) and "cloakoff.wav" in
// Craft::Decloak (0x004AEACC). Both call PlaySound3D(wav, pos, 0) (0x004376C0)
// with Craft* this stored in [ebp - 4].
#include "cloak_sound.h"
#include "bzr_hooks_internal.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <Windows.h>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace BZROpenShim
{
    namespace
    {
        using PlaySound3DFn = void(__cdecl*)(const char* wavName, const void* pos, void* ctrl);

        PlaySound3DFn g_PlaySound3D = nullptr;
        bool g_Resolved = false;

        std::mutex g_CacheMutex;
        std::unordered_map<std::string, CloakSoundOverrides> g_Cache;
        long g_CacheGeneration = 0; // OdfIndexGeneration() the entries belong to
        std::unordered_set<std::string> g_InternedNames; // never cleared: node-stable c_str()

        bool ResolvePlaySound3DOnce()
        {
            if (g_Resolved)
                return g_PlaySound3D != nullptr;
            g_Resolved = true;
            const uint32_t addr = HookEngine::ResolveNamedAddress("PlaySound3D");
            if (!addr)
            {
                LogShimA(LogLevel::Warn, "CloakSound",
                    "PlaySound3D resolve failed; cloakOnSound/cloakOffSound stay stock");
                return false;
            }
            g_PlaySound3D = reinterpret_cast<PlaySound3DFn>(static_cast<uintptr_t>(addr));
            return true;
        }

        std::string LowerAsciiCopy(const char* s)
        {
            std::string out;
            if (!s) return out;
            for (; *s; ++s)
                out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(*s))));
            return out;
        }

        CloakSoundOverrides LookupCloakSounds(const char* odfName)
        {
            const std::string key = LowerAsciiCopy(odfName);
            if (key.empty())
                return {};

            {
                std::lock_guard<std::mutex> lock(g_CacheMutex);
                // The next mission may load this ODF from another mod.
                const long generation = Hooks::OdfIndexGeneration();
                if (g_CacheGeneration != generation)
                {
                    g_CacheGeneration = generation;
                    g_Cache.clear();
                }
                const auto it = g_Cache.find(key);
                if (it != g_Cache.end())
                    return it->second;
            }

            CloakSoundOverrides parsed;
            std::string text;
            if (Hooks::ReadOdfTextForToken(key.c_str(), text))
                parsed = ParseCloakSoundsFromOdfText(text);

            {
                std::lock_guard<std::mutex> lock(g_CacheMutex);
                g_Cache[key] = parsed;
            }
            return parsed;
        }

        void InvokePlaySound3D(const char* wavName, const void* pos, void* ctrl)
        {
            if (!g_PlaySound3D)
                return;
            __try
            {
                g_PlaySound3D(wavName, pos, ctrl);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                LogShimA(LogLevel::Warn, "CloakSound",
                    "PlaySound3D faulted for '%s'", wavName ? wavName : "<null>");
            }
        }

        void __cdecl PlayCraftCloakSound(void* craft, const char* defaultWav,
                                         const void* pos, void* ctrl, int isCloakOn)
        {
            const char* chosen = defaultWav;

            if (craft)
            {
                char odfName[32] = {};
                if (Hooks::TryGetCraftOdfName(craft, odfName, sizeof(odfName)) && odfName[0] != '\0')
                {
                    const CloakSoundOverrides overrides = LookupCloakSounds(odfName);
                    const std::string& wanted = isCloakOn ? overrides.onSound : overrides.offSound;
                    if (!wanted.empty())
                    {
                        // Stock passes a string literal; keep override names alive
                        // for the process in case the engine holds the pointer.
                        std::lock_guard<std::mutex> lock(g_CacheMutex);
                        chosen = g_InternedNames.insert(wanted).first->c_str();
                    }
                }
            }

            InvokePlaySound3D(chosen, pos, ctrl);
        }

        // Entry contract at 0x004AE9DC (Craft::Cloak) and 0x004AEACC (Craft::Decloak):
        //   Verified against GOG 2.2.301 bytes:
        //   Prologue: 55 8B EC 83 EC 0C 89 4D FC  (stores Craft* this at [ebp - 4], never overwritten)
        //   Call setup: 6A 00 ... FF D2 50 68 <wav> E8 <PlaySound3D> 83 C4 0C
        //   [esp + 0]  = return address
        //   [esp + 4]  = const char* defaultWav ("cloakon.wav" / "cloakoff.wav")
        //   [esp + 8]  = const VECTOR_3D* pos
        //   [esp + 12] = GAS_CTRL* ctrl (0)
        __declspec(naked) void CraftCloakPlaySoundThunk()
        {
            __asm
            {
                push 1
                push dword ptr [esp + 16]   // ctrl
                push dword ptr [esp + 16]   // pos
                push dword ptr [esp + 16]   // defaultWav
                push dword ptr [ebp - 4]    // Craft* this
                call PlayCraftCloakSound
                add esp, 20
                ret
            }
        }

        __declspec(naked) void CraftDecloakPlaySoundThunk()
        {
            __asm
            {
                push 0
                push dword ptr [esp + 16]   // ctrl
                push dword ptr [esp + 16]   // pos
                push dword ptr [esp + 16]   // defaultWav
                push dword ptr [ebp - 4]    // Craft* this
                call PlayCraftCloakSound
                add esp, 20
                ret
            }
        }
    }

    void* PrepareCloakSoundHook(uint32_t callAddress, bool isCloakOn)
    {
        if (!ResolvePlaySound3DOnce())
            return nullptr;
        void* original = HookEngine::ResolveRelCallTarget(callAddress);
        if (reinterpret_cast<uintptr_t>(original) != reinterpret_cast<uintptr_t>(g_PlaySound3D))
        {
            LogShimA(LogLevel::Warn, "CloakSound",
                "call 0x%08X reaches %p, not PlaySound3D %p; leaving stock cloak sound",
                callAddress, original, reinterpret_cast<void*>(g_PlaySound3D));
            return nullptr;
        }
        return isCloakOn
            ? reinterpret_cast<void*>(&CraftCloakPlaySoundThunk)
            : reinterpret_cast<void*>(&CraftDecloakPlaySoundThunk);
    }

    void ClearCloakSoundCache()
    {
        std::lock_guard<std::mutex> lock(g_CacheMutex);
        g_Cache.clear();
    }
}
