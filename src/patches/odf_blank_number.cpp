// odf_blank_number.cpp -- a numeric ODF key that is present but blank
// (`renderCount =`) gives the caller's default instead of uninitialized memory.
//
// ParameterDB::GetInt, GetLong and GetFloat write the default only when the key
// is missing. When it is present they hand the text to sscanf and ignore the
// result, so a blank or non-numeric value leaves the output as it was. The bool,
// vector and colour readers already write a default first; these three now do too,
// then run the stock reader unchanged. A value that parses overwrites it.

#include "odf_blank_number.h"

#include "bzr_options_ui.h"
#include "env_switch_table.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <Windows.h>
#include <cstdint>

namespace BZROpenShim
{
    namespace OdfBlankNumber
    {
        namespace
        {
            constexpr const char* kComponent = "ODFNUM";

            // Stock: bool __thiscall(scope, section, key, out, default), ret 0x10.
            // __fastcall with an unused edx has the same layout. Every value is
            // passed as raw 32 bits so a float default never goes through x87.
            using FnRead = bool(__fastcall*)(void* scope, void* edx, uint32_t section, uint32_t key, uint32_t* out,
                                             uint32_t def);
            using FnRawGet = const char*(__fastcall*)(void* scope, void* edx, uint32_t section, uint32_t key);

            enum Reader { kInt, kLong, kFloat, kReaderCount };
            constexpr const char* kNames[kReaderCount] = { "int", "long", "float" };

            FnRead g_Stock[kReaderCount] = {};
            InlineDetour32 g_Detours[kReaderCount];
            FnRawGet g_RawGet = nullptr;
            volatile LONG g_LogBudget = 64;

            template <Reader R>
            bool __fastcall ReadHook(void* scope, void* edx, uint32_t section, uint32_t key, uint32_t* out,
                                     uint32_t def)
            {
                if (out)
                    *out = def;
                const bool found = g_Stock[R](scope, edx, section, key, out, def);
                if (found && out && g_RawGet && g_LogBudget > 0)
                {
                    const char* text = g_RawGet(scope, nullptr, section, key);
                    if (text && !HasNumber(text, R == kFloat) && InterlockedDecrement(&g_LogBudget) >= 0)
                        LogShimA(LogLevel::Warn, kComponent,
                                 "ODF %s value \"%.32s\" is not a number; using the default 0x%08X "
                                 "(section hash 0x%08X, key hash 0x%08X)",
                                 kNames[R], text, def, section, key);
                }
                return found;
            }

            bool IsEnabled()
            {
                bool enabled = true;
                const EnvSwitches::EnvSwitch rows[] = {
                    { &enabled, EnvSwitches::Kind::KillSwitch,
                      "OPENSHIM_DISABLE_ODF_BLANK_NUMBER_DEFAULTS", "BZR_DISABLE_ODF_BLANK_NUMBER_DEFAULTS" },
                };
                EnvSwitches::Apply(rows, EnvFlagEnabled);
                return enabled;
            }
        }

        void InstallOdfBlankNumberDefaults()
        {
            static bool done = false;
            if (done)
                return;
            done = true;
            if (!IsEnabled())
            {
                LogShimA(LogLevel::Info, kComponent, "disabled ([Fixes] OdfBlankNumberDefaults = 0)");
                return;
            }

            uint32_t sites[kReaderCount] = {};
            const HookEngine::EngineRow rows[] = {
                { "OdfReadInt", &sites[kInt] },
                { "OdfReadLong", &sites[kLong] },
                { "OdfReadFloat", &sites[kFloat] },
            };
            if (!HookEngine::BindEngineRows("ODF blank number defaults", rows))
            {
                LogShimA(LogLevel::Warn, kComponent, "a byte guard did not match; leaving the stock readers");
                return;
            }
            // Logging only: without it the default is still applied.
            g_RawGet = reinterpret_cast<FnRawGet>(
                static_cast<uintptr_t>(HookEngine::ResolveNamedAddress("WeaponPresentation::RawGet")));

            // Whole instructions at entry, none of them position dependent:
            // push ebp / mov ebp,esp / sub esp,N. The rows above checked the
            // bytes, so the detour only has to see them unchanged.
            const struct
            {
                void* hook;
                size_t len;
            } specs[kReaderCount] = {
                { reinterpret_cast<void*>(&ReadHook<kInt>), 6 },
                { reinterpret_cast<void*>(&ReadHook<kLong>), 6 },
                { reinterpret_cast<void*>(&ReadHook<kFloat>), 9 },
            };
            int installed = 0;
            for (int i = 0; i < kReaderCount; ++i)
            {
                if (InstallInlineDetour32(g_Detours[i], sites[i], specs[i].hook, specs[i].len,
                                          reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(sites[i])),
                                          specs[i].len, PublishTrampolineSlot(g_Stock[i])))
                    ++installed;
                else
                    LogShimA(LogLevel::Warn, kComponent, "%s reader at 0x%08X not hooked; it stays stock", kNames[i],
                             sites[i]);
            }
            LogShimA(LogLevel::Info, kComponent, "installed: %d of %d numeric ODF readers default blank values",
                     installed, static_cast<int>(kReaderCount));
        }
    }
}
