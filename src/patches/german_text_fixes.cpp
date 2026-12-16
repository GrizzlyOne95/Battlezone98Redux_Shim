// german_text_fixes.cpp
//
// Corrects typos and untranslated names in the game's German menu text. The
// game looks every label up with Localize(section, key) (UiLocalize) and gets a
// pointer into its loaded table. The detour swaps that pointer for the
// corrected text when the game runs in German and the table still holds the
// stock wording. The game's files and its table are not changed.
// Objective, briefing and unit info files are corrected in odf_item_hooks.cpp.
#include "german_text_fixes.h"

#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "german_text_files_policy.h"
#include "german_text_fixes_policy.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <atomic>
#include <cstdint>

namespace BZROpenShim::Hooks
{
    namespace
    {
        namespace P = GermanTextFixes;

        using FnLocalize = const char*(__cdecl*)(const char* section, const char* key);
        using FnLanguage = int(__cdecl*)();

        // push ebp / mov ebp,esp / sub esp,0x44
        const uint8_t kPrologue[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x44 };

        InlineDetour32 g_Detour;
        FnLocalize volatile g_OrigLocalize = nullptr;
        FnLanguage g_Language = nullptr;

        // The table's own text pointers for the rows above, looked up once.
        enum State : int { kEmpty, kBuilding, kReady };
        std::atomic<int> g_State{ kEmpty };
        const char* g_Shown[P::kFixCount] = {};

        void BuildPointers()
        {
            int expected = kEmpty;
            if (!g_State.compare_exchange_strong(expected, kBuilding, std::memory_order_acq_rel))
                return;
            int matched = 0;
            for (size_t i = 0; i < P::kFixCount; ++i)
            {
                const char* const shown = g_OrigLocalize(P::kFixes[i].section, P::kFixes[i].key);
                if (P::Correct(i, shown))
                {
                    g_Shown[i] = shown;
                    ++matched;
                }
            }
            g_State.store(kReady, std::memory_order_release);
            LogShimA(LogLevel::Info, "l10n", "[GERMAN] %d of %d text corrections apply", matched,
                     static_cast<int>(P::kFixCount));
        }

        bool IsGerman()
        {
            return g_Language() == P::kGerman;
        }

        const char* __cdecl LocalizeHook(const char* section, const char* key)
        {
            const char* const shown = g_OrigLocalize(section, key);
            if (!shown || !IsGerman())
                return shown;
            if (g_State.load(std::memory_order_acquire) == kEmpty)
                BuildPointers();
            if (g_State.load(std::memory_order_acquire) != kReady)
                return shown;
            for (size_t i = 0; i < P::kFixCount; ++i)
            {
                if (g_Shown[i] == shown)
                {
                    const char* const text = P::Correct(i, shown);
                    return text ? text : shown;
                }
            }
            return shown;
        }
    }

    void InstallGermanTextFixes()
    {
#if defined(_M_IX86)
        static bool s_tried = false;
        if (s_tried)
            return;
        s_tried = true;
        uint32_t localize = 0, language = 0;
        const HookEngine::EngineRow rows[] = {
            { "UiLocalize", &localize },
            { "GameLanguageGet", &language },
        };
        if (!HookEngine::BindEngineRows("German text corrections", rows))
            return;
        g_Language = reinterpret_cast<FnLanguage>(static_cast<uintptr_t>(language));
        GermanTextFiles::g_IsGerman = &IsGerman;
        if (!InstallInlineDetour32(g_Detour, localize, reinterpret_cast<void*>(&LocalizeHook), sizeof(kPrologue),
                                   kPrologue, sizeof(kPrologue), reinterpret_cast<void* volatile*>(&g_OrigLocalize)))
            LogShimA(LogLevel::Warn, "l10n", "[GERMAN] the text lookup did not hook; German text stays stock");
#endif
    }
}
