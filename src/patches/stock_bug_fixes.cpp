// stock_bug_fixes.cpp
// BZR Open Shim - small fixes for confirmed stock defects that need code. Those
// that fit in place are byte rows in scripts/patches.json.
//
//   1. Inst4XMission after a load (#1821): the constructor leaves the win and
//      lose settings as leftover memory, and only the new-map branch fills
//      them. They get the new-map defaults, which also makes the mission read
//      its ODF again on the first tick.
//   2. Music with the volume at 0 (#1825): each start opened another of the two
//      streams and never closed one, so music stopped until a restart. A stream
//      that is already open is kept.
//   3. Five debriefings that were never shipped (#1832) showed as
//      "NO DESCRIPTION". A shipped text that says the same is shown, unless a
//      mod provides the file.
//   4. [NormalView] Time with a leading zero (#1836) was read as octal, so 0900
//      gave a night sun.
//   5. An .aip file that ends inside a comment (#1840) froze the game.
//
// Offsets and entry contracts were read on exact GOG Redux 2.2.301.
#include "stock_bug_fixes.h"

#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "patcher.h"
#include "stock_bug_fix_policy.h"

#include <Windows.h>
#include <cstddef>
#include <cstring>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            constexpr char kInst4XNewName[] = "Inst4X Mission Defaults Default Build";
            constexpr char kInst4XNamedName[] = "Inst4X Mission Defaults Named Build";
            constexpr char kMusicName[] = "Music Stream Reuse";
            constexpr char kDebriefingName[] = "Missing Debriefing Text";
            constexpr char kMapTimeName[] = "Map Time Decimal";

            constexpr long kMaxLogs = 8;

            using FnConstruct = void*(__thiscall*)(void* self);
            using FnUseItem = void*(__cdecl*)(const char* name);
            using FnGetMusicVolume = uint32_t(__cdecl*)();
            using FnSetMusicVolume = void(__cdecl*)(int volume);
            using FnLoadDescription = void(__cdecl*)(const char* name, char* text);
            using FnIniInt = int(__cdecl*)(const char* section, const char* key, int fallback, const char* file);
            using FnIniText = int(__cdecl*)(const char* section, const char* key, char* text, int size);

            FnConstruct g_Inst4XConstruct = nullptr;
            FnUseItem g_MusicUseItem = nullptr;
            FnGetMusicVolume g_GetMusicVolume = nullptr;
            FnSetMusicVolume g_SetMusicVolume = nullptr;
            const int* g_MusicStream = nullptr;
            FnLoadDescription g_LoadDescription = nullptr;
            FnIniInt g_IniInt = nullptr;
            FnIniText g_IniText = nullptr;
            uint32_t g_AipResume = 0;

            volatile long g_DebriefingLogs = 0;
            volatile long g_AipLogs = 0;

            template <typename T>
            T& Field(void* base, size_t offset)
            {
                return *reinterpret_cast<T*>(static_cast<uint8_t*>(base) + offset);
            }

            // Thiscall, no arguments, the object in eax. The new-map branch of
            // Load fills the same fields with the same values.
            void* __fastcall Inst4XConstructDetour(void* self, void*)
            {
                void* const object = g_Inst4XConstruct(self);
                if (object)
                {
                    for (const size_t offset : { size_t{ 0x84 }, size_t{ 0x88 }, size_t{ 0x8C }, size_t{ 0x90 } })
                        Field<const char*>(object, offset) = "";
                    for (const size_t offset : { size_t{ 0x94 }, size_t{ 0x98 }, size_t{ 0x9C } })
                        Field<uint32_t>(object, offset) = 0;
                    Field<uint8_t>(object, 0xA0) = 1; // read the mission ODF
                }
                return object;
            }

            // The "lock the track in memory" call of the music start, reached
            // only when no music is marked as playing. Null makes the start
            // return without opening a stream. A stream that is open here is
            // the selected track: choosing another one closes it first. The
            // volume setter starts it when the volume is above 0.
            void* __cdecl MusicUseItemDetour(const char* name)
            {
                if (*g_MusicStream == -1)
                    return g_MusicUseItem(name);
                g_SetMusicVolume(static_cast<int>(g_GetMusicVolume() & 0xFF));
                return nullptr;
            }

            void __cdecl DebriefingDetour(const char* name, char* text)
            {
                g_LoadDescription(name, text);
                if (!text || std::strcmp(text, "NO DESCRIPTION") != 0)
                    return;
                const char* const shipped = StockBugFix::SubstituteDebriefing(name);
                if (!shipped)
                    return;
                g_LoadDescription(shipped, text);
                if (InterlockedIncrement(&g_DebriefingLogs) <= kMaxLogs)
                    Log(L"[STOCKFIX] debriefing %hs is not in the game; showing %hs\n", name, shipped);
            }

            // The .trn loader's read of [NormalView] Time. The first call has
            // opened the file, which the text read then uses.
            int __cdecl MapTimeDetour(const char* section, const char* key, int fallback, const char* file)
            {
                const int stock = g_IniInt(section, key, fallback, file);
                // [Fixes] MapTimeDecimal, default off: it relights existing maps.
                if (!EnvFlagEnabled("OPENSHIM_MAP_TIME_DECIMAL"))
                    return stock;
                char text[16] = {};
                if (g_IniText(section, key, text, static_cast<int>(sizeof(text))) < 0)
                    return stock;
                text[sizeof(text) - 1] = '\0';
                const int value = StockBugFix::DecimalMapTime(text, stock);
                if (value != stock)
                    Log(L"[STOCKFIX] map Time=%hs read as %d (stock read it as octal: %d)\n", text, value, stock);
                return value;
            }

            void __cdecl LogAipComment(const char* file)
            {
                if (InterlockedIncrement(&g_AipLogs) <= kMaxLogs)
                    Log(L"[STOCKFIX] %hs ends inside a comment; the comment ends with the file\n",
                        file ? file : "an .aip file");
            }

            // Entry contract (0x0069C26C, the comment stripper's "no more
            // characters" branch; the only way in is the jae at 0x0069C256):
            //   ebp     the stripper's frame; ebp-0x20 = the character read,
            //           ebp-0x0C = inside a // comment, ebp-0x14 = inside a /*
            //   [ebp]   the frame of its only caller, whose first argument is
            //           the file name
            //   eax, ecx, edx and the flags are not live: 0x0069C273 loads dl.
            // The loop ends at the end of the file only outside a comment, so
            // both states are cleared here.
            __declspec(naked) void AipCommentEndDetour()
            {
                __asm
                {
                    mov dword ptr [ebp - 0x20], -1
                    mov eax, dword ptr [ebp - 0x0C]
                    or eax, dword ptr [ebp - 0x14]
                    jz done
                    mov dword ptr [ebp - 0x0C], 0
                    mov dword ptr [ebp - 0x14], 0
                    mov eax, dword ptr [ebp]
                    push dword ptr [eax + 8]
                    call LogAipComment
                    add esp, 4
                done:
                    jmp dword ptr [g_AipResume]
                }
            }

            struct Fix
            {
                const char* name;
                void* detour;
                void** original;
            };

            const Fix kFixes[] = {
                { kInst4XNewName, reinterpret_cast<void*>(Inst4XConstructDetour), reinterpret_cast<void**>(&g_Inst4XConstruct) },
                { kInst4XNamedName, reinterpret_cast<void*>(Inst4XConstructDetour), reinterpret_cast<void**>(&g_Inst4XConstruct) },
                { kMusicName, reinterpret_cast<void*>(MusicUseItemDetour), reinterpret_cast<void**>(&g_MusicUseItem) },
                { kDebriefingName, reinterpret_cast<void*>(DebriefingDetour), reinterpret_cast<void**>(&g_LoadDescription) },
                { kMapTimeName, reinterpret_cast<void*>(MapTimeDetour), reinterpret_cast<void**>(&g_IniInt) },
            };

            const Fix* FindFix(const char* name)
            {
                for (const Fix& fix : kFixes)
                    if (std::strcmp(name, fix.name) == 0)
                        return &fix;
                return nullptr;
            }

            bool BindMusic()
            {
                uint32_t stream = 0, getVolume = 0, setVolume = 0;
                const HookEngine::EngineRow rows[] = {
                    { "MusicStreamIndex", &stream },
                    { "GetMusicVolume", &getVolume },
                    { "SetMusicVolume", &setVolume },
                };
                if (!HookEngine::BindEngineRows(kMusicName, rows))
                    return false;
                g_MusicStream = reinterpret_cast<const int*>(static_cast<uintptr_t>(stream));
                g_GetMusicVolume = reinterpret_cast<FnGetMusicVolume>(static_cast<uintptr_t>(getVolume));
                g_SetMusicVolume = reinterpret_cast<FnSetMusicVolume>(static_cast<uintptr_t>(setVolume));
                return true;
            }

            bool BindMapTime()
            {
                g_IniText = reinterpret_cast<FnIniText>(
                    static_cast<uintptr_t>(HookEngine::EngineAddress("IniReadText")));
                return g_IniText != nullptr;
            }
        }

        bool IsStockBugFixPatchName(const char* name)
        {
            return FindFix(name) != nullptr;
        }

        uint32_t PrepareStockBugFix(const char* name, uint32_t site, void* originalTarget)
        {
            const Fix* fix = FindFix(name);
            if (fix && fix->name == kMusicName && !BindMusic())
                fix = nullptr;
            if (fix && fix->name == kMapTimeName && !BindMapTime())
                fix = nullptr;
            if (!fix || !originalTarget)
            {
                Log(L"[STOCKFIX] %hs not installed site=0x%08X original=%p; leaving stock call\n",
                    name, site, originalTarget);
                return 0;
            }
            *fix->original = originalTarget;
            return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(fix->detour));
        }

        uint32_t PrepareAipCommentEndHook(uint32_t site)
        {
            g_AipResume = site + 7;
            return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(AipCommentEndDetour));
        }
    }
}
