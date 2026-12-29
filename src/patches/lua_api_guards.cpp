// lua_api_guards.cpp -- stops stock Lua functions from passing bad script
// arguments to native code that does not check them. Rules: lua_api_guards.h.
//
// Nine independent parts:
//   1. Argument guards. The Lua registration table ({ name, lua_CFunction }
//      rows) has the function pointer of each guarded row swapped for a wrapper
//      that checks the arguments and then calls the stock binding, as the
//      Formation and GetIndependence fixes do. No code byte is rewritten.
//      A call that fails a check raises a Lua error through the game's own
//      luaL_error, so it shows like a stock "bad argument" error.
//   2. OpenODF: the ".odf" strncat bound is one too large for its 16-byte stack
//      buffer, so a 12+ character name without a dot overwrites the stack cookie.
//   3. UpdateObjective / RemoveObjective compare 16 characters of a name the
//      list stores cut to 15, so longer names never matched.
//   4. Send: a value the receiver cannot read raises a Lua error; nothing is
//      sent.
//   5. The multiplayer match clock no longer overwrites a script's cockpit timer.
//   6. SetAIP: the plan name copy stops at its 16-byte field.
//   7. AudioMessage: the queue keeps the name pointer and reads it on a later
//      update, when Lua may have freed the string. It gets a lasting copy.
//   8. Receive: a message from any sender, patched or not, can no longer crash
//      the receiver with a value it cannot read, a table key whose object does
//      not exist here, or more values than the Lua stack has room for. A message
//      whose lengths do not fit its size is dropped whole.
//   9. DeleteObject ([Fixes] LuaDeleteObjectInfo): stock hides an object from
//      every getter once it is marked destroyed, though it still exists while
//      the callback runs. The read-only getters work on that one object.
//  10. DeletePlayer on kick ([Fixes] LuaKickDeletePlayer): leaving normally
//      fires the mission's DeletePlayer event, but the four kick paths (host
//      kick, host auto-kick, and the two messages they send) delete the
//      NetPlayer without it. Those delete calls fire the event first.
//  11. Fixed-size save strings (BznInString / BznOutString): stock ASCII load
//      uses unbounded sscanf into fixed stack buffers (overwriting the /GS
//      cookie on a 32-byte object name), binary load leaves full fields
//      unterminated, and save writes all N bytes with no NUL room. Fixed-size
//      callers are redirected through UTF-8-safe bounded wrappers; dynamic
//      length-prefixed callers (AiPath, LuaMission) stay stock.

#include "lua_api_guards.h"
#include "lua_api_guards_install.h"

#include "bzr_options_ui.h"
#include "env_switch_table.h"
#include "hook_engine.h"
#include "lua_api_fixes.h"
#include "shim_log.h"

#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <unordered_set>
#include <utility>

namespace BZROpenShim
{
    namespace LuaApiGuards
    {
        namespace
        {
            constexpr const char* kComponent = "LUAGUARD";
            constexpr std::size_t kMaxTableRows = 512;
            constexpr std::size_t kObjectInterfaceOffset = 0x18; // vtable whose slot 0 returns the class
            constexpr std::size_t kClassSigOffset = 0x14;
            constexpr std::size_t kClassKindOffset = 0x1C;
            constexpr int32_t kKindPowerup = 3;
            constexpr std::size_t kObjectObjOffset = 0xF4; // OBJ, whose flags are at +0x14
            constexpr std::size_t kObjFlagsOffset = 0x14;
            constexpr uint32_t kObjDestroyed = 0x200;
            constexpr long kRejectLogsPerFunction = 3;

            using LuaCFunction = int(__cdecl*)(void* L);

            std::atomic<bool> g_Done{ false };
            LuaCFunction g_Stock[kGuardCount] = {};
            volatile long g_RejectLogs[kGuardCount] = {};

            int(__cdecl* g_Type)(void* L, int index) = nullptr;
            int(__cdecl* g_ToInteger)(void* L, int index) = nullptr;
            const char*(__cdecl* g_ToLString)(void* L, int index, std::size_t* length) = nullptr;
            void(__cdecl* g_PushNil)(void* L) = nullptr;
            int(__cdecl* g_Error)(void* L, const char* format, ...) = nullptr; // luaL_error; never returns
            void(__cdecl* g_PushLString)(void* L, const char* text, std::size_t length) = nullptr;
            void(__cdecl* g_Replace)(void* L, int index) = nullptr;
            int(__cdecl* g_GetHandle)(void* L, int index) = nullptr;
            void*(__cdecl* g_GetObject)(int handle) = nullptr;
            void*(__cdecl* g_GetUser)() = nullptr;
            void*(__cdecl* g_FindPath)(const char* name) = nullptr;
            CockpitTimerOwner g_TimerOwner; // game thread only
            void(__cdecl* g_UnpackValue)(char** cursor, void* L) = nullptr;
            void(__cdecl* g_RawSet)(void* L, int index) = nullptr;
            int(__cdecl* g_CheckStack)(void* L, int extra) = nullptr;
            int(__cdecl* g_GetTop)(void* L) = nullptr;
            void(__cdecl* g_SetTop)(void* L, int index) = nullptr;
            int(__cdecl* g_ReceiveType)(void* L, int index) = nullptr;
            void(__cdecl* g_ReceivePushBoolean)(void* L, int value) = nullptr;
            int(__cdecl* g_PCall)(void* L, int args, int results, int handler) = nullptr;
            void*(__cdecl* g_GetObjectRaw)(int handle) = nullptr; // also finds a destroyed object
            int g_DeletingHandle = 0; // game thread only
            volatile long g_ReceiveLogs[3] = {}; // dropped message, unreadable value, missing key
            int g_MaxExtension = 127;
            InlineDetour32 g_ReceiveDetour = {};
            void* volatile g_ReceiveStock = nullptr;
            void*(__thiscall* g_DeletingDtor)(void* player, int flags) = nullptr;
            void*(__cdecl* g_MissionGetCurrent)() = nullptr;
            void(__thiscall* g_TimerStartUp)(void* timer, int start, int warn, int alert) = nullptr;
            void(__thiscall* g_ScriptSetup)(void* mission) = nullptr;
            int(__cdecl* g_AudioMessage)(const char* name) = nullptr;
            uint32_t(__cdecl* g_PackValue)(char** cursor, char* end, void* L, int index) = nullptr;
            uint32_t(__cdecl* g_BznInString)(void* file, char* dst, uint32_t size) = nullptr;
            uint32_t(__cdecl* g_BznOutString)(void* file, const char* src, uint32_t size, const char* key) = nullptr;
            const uint8_t* g_BznBinaryFlag = nullptr;
            char* const* g_BznAsciiCursor = nullptr;
            char* const* g_BznAsciiEnd = nullptr;
            volatile long g_SaveStringLogs[2] = {}; // 0: load truncated, 1: save truncated

            const uint8_t* ArgClass(void* L, int index)
            {
                auto* object = static_cast<uint8_t*>(g_GetObject(g_GetHandle(L, index)));
                if (!object)
                    return nullptr;
                // The same virtual call HasCargo makes for its own class test.
                void* self = object + kObjectInterfaceOffset;
                using FnGetClass = const uint8_t*(__thiscall*)(void* self);
                const uint8_t* cls = (**reinterpret_cast<FnGetClass**>(self))(self);
                return cls;
            }

            uint32_t ArgClassSig(void* L, int index)
            {
                const uint8_t* cls = ArgClass(L, index);
                return cls ? *reinterpret_cast<const uint32_t*>(cls + kClassSigOffset) : 0;
            }

            bool ArgIsPowerup(void* L, int index)
            {
                const uint8_t* cls = g_Type(L, index) == kLuaLightUserdata ? ArgClass(L, index) : nullptr;
                return cls && *reinterpret_cast<const int32_t*>(cls + kClassKindOffset) == kKindPowerup;
            }

            const Engine kEngine = {
                [](void* L, int i) { return g_Type(L, i); },
                [](void* L, int i) { return g_ToInteger(L, i); },
                [](void* L, int i) { return g_ToLString(L, i, nullptr); },
                [](const char* name) { return g_FindPath(name) != nullptr; },
                ArgClassSig,
                []() { return g_GetUser() != nullptr; },
                ArgIsPowerup,
            };

            void PadExplosionName(void* L)
            {
                const char* name = g_ToLString(L, 1, nullptr);
                if (!name || std::strlen(name) >= kExplosionNameLength)
                    return;
                char padded[kExplosionNameLength] = {};
                std::memcpy(padded, name, std::strlen(name));
                g_PushLString(L, padded, sizeof(padded));
                g_Replace(L, 1);
            }

            void CutText(std::size_t index, void* L)
            {
                const Extra extra = kGuards[index].extra;
                const std::size_t limit = MaxTextLength(extra);
                const int arg = TextArgIndex(extra);
                if (limit == 0 || g_Type(L, arg) != kLuaString)
                    return;
                const char* text = g_ToLString(L, arg, nullptr);
                const std::size_t length = std::strlen(text);
                if (length <= limit)
                    return;
                const std::size_t fit = Utf8FitLength(text, length, limit);
                if (InterlockedIncrement(&g_RejectLogs[index]) <= kRejectLogsPerFunction)
                    LogShimA(LogLevel::Warn, kComponent, "%s: \"%.60s\" is over %u bytes; cut to %u%s",
                             kGuards[index].name, text, static_cast<unsigned>(limit), static_cast<unsigned>(fit),
                             extra == Extra::CutSound ? ", so no sound will be found" : "");
                g_PushLString(L, text, fit);
                g_Replace(L, arg);
            }

            // The flags of the object being deleted, if argument 1 is that object and
            // it is marked destroyed.
            uint32_t* DeletedObjectFlags(void* L)
            {
                if (g_DeletingHandle == 0 || g_Type(L, 1) != kLuaLightUserdata || g_GetHandle(L, 1) != g_DeletingHandle)
                    return nullptr;
                auto* object = static_cast<uint8_t*>(g_GetObjectRaw(g_DeletingHandle));
                auto* obj = object ? *reinterpret_cast<uint8_t**>(object + kObjectObjOffset) : nullptr;
                auto* flags = obj ? reinterpret_cast<uint32_t*>(obj + kObjFlagsOffset) : nullptr;
                return flags && (*flags & kObjDestroyed) ? flags : nullptr;
            }

            // Stands in for the lua_pcall that runs the script's DeleteObject(handle).
            // A callback that removes another object nests.
            int __cdecl DeleteObjectPCallHook(void* L, int args, int results, int handler)
            {
                const int outer = g_DeletingHandle;
                g_DeletingHandle = g_Type(L, -1) == kLuaLightUserdata ? g_GetHandle(L, -1) : 0;
                const int status = g_PCall(L, args, results, handler);
                g_DeletingHandle = outer;
                return status;
            }

            // Lua errors longjmp out of the stock calls made here, so this frame
            // must hold nothing that needs unwinding.
            int RunGuarded(std::size_t index, void* L)
            {
                const GuardRow& row = kGuards[index];
                if (const ArgCheck* bad = FirstFailedCheck(row, L, kEngine))
                {
                    if (!RaisesError(bad->check))
                    {
                        g_PushNil(L);
                        return 1;
                    }
                    const char* reason = RejectReason(*bad);
                    if (InterlockedIncrement(&g_RejectLogs[index]) <= kRejectLogsPerFunction)
                        LogShimA(LogLevel::Warn, kComponent, "%s: bad argument #%d (%s); Lua error raised", row.name,
                                 bad->arg, reason);
                    return g_Error(L, "bad argument #%d to '%s' (%s)", bad->arg, row.name, reason);
                }
                // Read before the stock call, which may change the stack.
                const int timerSeconds = row.extra == Extra::TimerCountdown ? g_ToInteger(L, 1) : 0;
                if (row.extra == Extra::PadName)
                    PadExplosionName(L);
                CutText(index, L);
                // These getters raise no error once argument 1 is a handle. If Lua ran
                // out of memory in one, the engine sets the mark again after the callback.
                uint32_t* const flags = row.extra == Extra::ReadDeleted ? DeletedObjectFlags(L) : nullptr;
                if (flags)
                    *flags &= ~kObjDestroyed;
                const int results = g_Stock[index](L);
                if (flags)
                    *flags |= kObjDestroyed;
                g_TimerOwner.Apply(row.extra, timerSeconds);
                return results;
            }

            // A lua_CFunction has no context argument, so each row gets its own.
            template <std::size_t Index>
            int __cdecl GuardedBinding(void* L)
            {
                return RunGuarded(Index, L);
            }

            template <std::size_t... Index>
            void FillBindings(LuaCFunction (&out)[kGuardCount], std::index_sequence<Index...>)
            {
                const LuaCFunction all[] = { &GuardedBinding<Index>... };
                std::memcpy(out, all, sizeof(out));
            }

            // Send packs into a stack buffer and sends after the loop, so an error
            // here sends nothing and leaves nothing to clean up.
            uint32_t __cdecl PackValueHook(char** cursor, char* end, void* L, int index)
            {
                char* const start = *cursor;
                const uint32_t packed = g_PackValue(cursor, end, L, index);
                if ((packed & 0xFFu) != 0 &&
                    IsUnreadablePackedValue(static_cast<uint8_t>(*start), static_cast<std::size_t>(*cursor - start)))
                {
                    if (index > 0)
                        return g_Error(L, "bad argument #%d to 'Send' (a function or this userdata cannot be sent)",
                                       index);
                    return g_Error(L, "Send: a table holds a function or userdata, which cannot be sent");
                }
                return packed;
            }

            void LogReceive(int kind, const char* what)
            {
                if (InterlockedIncrement(&g_ReceiveLogs[kind]) <= kRejectLogsPerFunction)
                    LogShimA(LogLevel::Warn, kComponent, "Receive: %s", what);
            }

            // __thiscall in stock; edx is unused.
            void __fastcall ReceiveHook(void* self, void*, void* net, uint32_t from, const uint8_t* message,
                                        uint32_t length)
            {
                if (!IsWellFormedMessage(message, length, g_MaxExtension))
                {
                    LogReceive(0, "a malformed message; dropped");
                    return;
                }
                using FnReceive = void(__thiscall*)(void*, void*, uint32_t, const uint8_t*, uint32_t);
                reinterpret_cast<FnReceive>(g_ReceiveStock)(self, net, from, message, length);
            }

            // LuaSendLengthUnsigned, installed earlier, turns both movsx into movzx.
            bool ReadsExtensionUnsigned(uint32_t address)
            {
                uint8_t code[3] = {};
                return address && HookEngine::ReadMemory(address, code, sizeof(code)) && code[0] == 0x0F &&
                       code[1] == 0xB6 && code[2] == 0x11;
            }

            void __cdecl UnpackValueHook(char** cursor, void* L)
            {
                g_CheckStack(L, 4); // the value, plus a nested table's first key and value
                const int top = g_GetTop(L);
                g_UnpackValue(cursor, L);
                if (g_GetTop(L) != top)
                    return;
                g_ReceivePushBoolean(L, 0); // what a patched sender sends in its place
                LogReceive(1, "a value of a type that cannot be received; read as false");
            }

            void __cdecl UnpackRawSetHook(void* L, int index)
            {
                if (g_ReceiveType(L, -2) != kLuaNil)
                {
                    g_RawSet(L, index);
                    return;
                }
                g_SetTop(L, -3); // drop the key and value
                LogReceive(2, "a table key names an object that does not exist here; entry dropped");
            }

            // Replaces the missions' __thiscall clock calls; edx is unused.
            void __fastcall MatchClockHook(void* timer, void*, int start, int warn, int alert)
            {
                if (g_TimerOwner.ClockMayWrite())
                    g_TimerStartUp(timer, start, warn, alert);
            }

            // Replaces a __thiscall with no stack arguments; edx is unused.
            void __fastcall ScriptSetupHook(void* mission, void*)
            {
                g_TimerOwner.OnMissionStart();
                g_ScriptSetup(mission);
            }

            int __cdecl AudioMessageHook(const char* name)
            {
                // AudioMessage() / AudioMessage(nil) / non-string argument:
                // lua_tolstring yields nullptr and stock LuaAudioMessageCall
                // forwards it here. std::string(nullptr) inside emplace was
                // an immediate AV (#1402); forward the null to the stock
                // AudioMessagePlay exactly as stock would, without copying.
                if (!name)
                    return g_AudioMessage(nullptr);
                // One copy per distinct name, never freed: the queue can outlive the script.
                static auto* names = new std::unordered_set<std::string>();
                return g_AudioMessage(names->emplace(name).first->c_str());
            }

            bool IsEnabled()
            {
                bool enabled = true;
                static const EnvSwitches::EnvSwitch rows[] = {
                    { &enabled, EnvSwitches::Kind::KillSwitch,
                      "OPENSHIM_DISABLE_LUA_API_GUARDS", "BZR_DISABLE_LUA_API_GUARDS" },
                };
                EnvSwitches::Apply(rows, EnvFlagEnabled);
                return enabled;
            }

            template <typename Fn>
            void Assign(Fn& out, uint32_t address)
            {
                out = reinterpret_cast<Fn>(static_cast<uintptr_t>(address));
            }

            void InstallArgumentGuards()
            {
                uint32_t table = 0, type = 0, toInteger = 0, toLString = 0, pushNil = 0, pushLString = 0, replace = 0,
                         getHandle = 0, getObject = 0, getUser = 0, error = 0;
                const HookEngine::EngineRow rows[] = {
                    { "LuaGlobalRegistrationTable", &table }, { "LuaType", &type },
                    { "LuaToInteger", &toInteger },           { "LuaToLString", &toLString },
                    { "LuaPushNil", &pushNil },               { "LuaPushLString", &pushLString },
                    { "LuaReplace", &replace },               { "LuaGetHandle", &getHandle },
                    { "GameObjectHandleGetObj", &getObject }, { "HudFadeGetPlayer", &getUser },
                    { "LuaLError", &error },
                };
                if (!HookEngine::BindEngineRows("LuaApiGuards", rows))
                    return;
                const uint32_t findPath = HookEngine::ResolveNamedAddress("AiPath::Find");
                if (findPath == 0)
                {
                    LogShimA(LogLevel::Warn, kComponent, "AiPath::Find did not resolve; argument guards not installed");
                    return;
                }
                Assign(g_Type, type);
                Assign(g_ToInteger, toInteger);
                Assign(g_ToLString, toLString);
                Assign(g_PushNil, pushNil);
                Assign(g_PushLString, pushLString);
                Assign(g_Replace, replace);
                Assign(g_GetHandle, getHandle);
                Assign(g_GetObject, getObject);
                Assign(g_GetUser, getUser);
                Assign(g_FindPath, findPath);
                Assign(g_Error, error);

                LuaCFunction bindings[kGuardCount] = {};
                FillBindings(bindings, std::make_index_sequence<kGuardCount>{});

                std::size_t installed = 0;
                for (std::size_t r = 0; r < kMaxTableRows; ++r)
                {
                    const uint32_t rowAddress = table + static_cast<uint32_t>(r * 8);
                    uint32_t row[2] = {};
                    char name[32] = {};
                    if (!HookEngine::ReadMemory(rowAddress, row, sizeof(row)) || row[0] == 0 ||
                        !HookEngine::ReadMemory(row[0], name, sizeof(name) - 1))
                        break;
                    if (r == 0 && std::strcmp(name, "RepeatAudioMessage") != 0)
                        break;
                    for (std::size_t i = 0; i < kGuardCount; ++i)
                    {
                        if (std::strcmp(name, kGuards[i].name) != 0)
                            continue;
                        static constexpr uint8_t kPrologue[3] = { 0x55, 0x8B, 0xEC };
                        uint8_t code[3] = {};
                        if (g_Stock[i] || !HookEngine::ReadMemory(row[1], code, sizeof(code)) ||
                            std::memcmp(code, kPrologue, sizeof(code)) != 0)
                            break;
                        Assign(g_Stock[i], row[1]);
                        const uint32_t replacement =
                            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(bindings[i]));
                        if (HookEngine::WriteMemory(rowAddress + 4, &replacement, sizeof(replacement)))
                            ++installed;
                        break;
                    }
                }
                LogShimA(installed == kGuardCount ? LogLevel::Info : LogLevel::Warn, kComponent,
                         "argument guards installed on %u of %u Lua functions (table 0x%08X)",
                         static_cast<unsigned>(installed), static_cast<unsigned>(kGuardCount), table);
            }

            // Rewrites one byte inside an already byte-guarded row.
            bool PatchByte(uint32_t address, uint8_t value)
            {
                return HookEngine::WriteMemory(address, &value, sizeof(value));
            }

            void InstallOpenOdfBound()
            {
                uint32_t site = 0;
                const HookEngine::EngineRow rows[] = { { "LuaOpenODFExtensionBound", &site } };
                if (!HookEngine::BindEngineRows("LuaApiGuards OpenODF", rows))
                    return;
                const bool ok = PatchByte(site + 10, 0x0F); // mov eax, 10h -> 0Fh
                LogShimA(ok ? LogLevel::Info : LogLevel::Warn, kComponent, "OpenODF name bound %s",
                         ok ? "installed" : "write failed");
            }

            void InstallAipNameCopy()
            {
                uint32_t site = 0;
                const HookEngine::EngineRow rows[] = { { "AipNameCopy", &site } };
                if (!HookEngine::BindEngineRows("LuaApiGuards SetAIP", rows))
                    return;
                const bool ok = HookEngine::WriteMemory(site, kAipNameCopy, sizeof(kAipNameCopy));
                LogShimA(ok ? LogLevel::Info : LogLevel::Warn, kComponent, "SetAIP name copy %s",
                         ok ? "installed" : "write failed");
            }

            void InstallObjectiveNameCompare()
            {
                uint32_t update = 0, remove = 0;
                const HookEngine::EngineRow rows[] = {
                    { "ObjectiveUpdateNameCompare", &update },
                    { "ObjectiveRemoveNameCompare", &remove },
                };
                if (!HookEngine::BindEngineRows("LuaApiGuards objectives", rows))
                    return;
                const bool ok = PatchByte(update + 4, 0x0F) && PatchByte(remove + 4, 0x0F); // push 10h -> 0Fh
                LogShimA(ok ? LogLevel::Info : LogLevel::Warn, kComponent, "objective name compare %s",
                         ok ? "installed" : "write failed");
            }

            // True when every site is a rel32 call to `target`.
            bool AllCall(const uint32_t* sites, std::size_t count, uint32_t target)
            {
                for (std::size_t i = 0; i < count; ++i)
                {
                    uint8_t call[5] = {};
                    uint32_t found = 0;
                    if (!HookEngine::ReadMemory(sites[i], call, sizeof(call)) ||
                        !LuaApiFixes::DecodeRel32CallTarget(sites[i], call, found) || found != target)
                    {
                        LogShimA(LogLevel::Warn, kComponent, "0x%08X does not call 0x%08X", sites[i], target);
                        return false;
                    }
                }
                return true;
            }

            template <typename Fn>
            bool Redirect(uint32_t site, Fn* hook)
            {
                uint8_t call[5] = {};
                LuaApiFixes::EncodeRel32Call(site, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(hook)), call);
                return HookEngine::WriteMemory(site, call, sizeof(call));
            }

            void InstallSendValueGuard()
            {
                uint32_t pack = 0, error = 0, sites[3] = {};
                const HookEngine::EngineRow rows[] = {
                    { "LuaPackValue", &pack },
                    { "LuaLError", &error },
                    { "LuaPackTableKeyCall", &sites[0] },
                    { "LuaPackTableValueCall", &sites[1] },
                    { "LuaSendPackValueCall", &sites[2] },
                };
                if (!HookEngine::BindEngineRows("LuaApiGuards Send", rows))
                    return;
                if (!AllCall(sites, 3, pack))
                    return;
                Assign(g_PackValue, pack);
                Assign(g_Error, error);
                bool ok = true;
                for (const uint32_t site : sites)
                    ok = Redirect(site, &PackValueHook) && ok;
                LogShimA(ok ? LogLevel::Info : LogLevel::Warn, kComponent, "Send value guard %s",
                         ok ? "installed" : "write failed");
            }

            void InstallReceiveGuard()
            {
                uint32_t receive = 0, unpack = 0, rawSet = 0, rawSetCall = 0, checkStack = 0, getTop = 0, setTop = 0, type = 0,
                         pushBoolean = 0, sites[3] = {};
                const HookEngine::EngineRow rows[] = {
                    { "LuaMissionReceive", &receive },
                    { "LuaUnpackValue", &unpack },
                    { "LuaUnpackTableKeyCall", &sites[0] },
                    { "LuaUnpackTableValueCall", &sites[1] },
                    { "LuaReceiveUnpackCall", &sites[2] },
                    { "LuaRawSet", &rawSet },
                    { "LuaUnpackTableRawSetCall", &rawSetCall },
                    { "LuaCheckStack", &checkStack },
                    { "LuaGetTop", &getTop },
                    { "LuaSetTop", &setTop },
                    { "LuaType", &type },
                    { "LuaPushBoolean", &pushBoolean },
                };
                if (!HookEngine::BindEngineRows("LuaApiGuards Receive", rows) || !AllCall(sites, 3, unpack) ||
                    !AllCall(&rawSetCall, 1, rawSet))
                    return;
                Assign(g_UnpackValue, unpack);
                Assign(g_RawSet, rawSet);
                Assign(g_CheckStack, checkStack);
                Assign(g_GetTop, getTop);
                Assign(g_SetTop, setTop);
                Assign(g_ReceiveType, type);
                Assign(g_ReceivePushBoolean, pushBoolean);
                bool ok = Redirect(rawSetCall, &UnpackRawSetHook);
                for (const uint32_t site : sites)
                    ok = Redirect(site, &UnpackValueHook) && ok;
                if (ReadsExtensionUnsigned(HookEngine::ResolveNamedAddress("Lua::UnpackString length extension load")) &&
                    ReadsExtensionUnsigned(HookEngine::ResolveNamedAddress("Lua::UnpackTable count extension load")))
                    g_MaxExtension = 255;
                static constexpr uint8_t kPrologue[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x14 };
                ok = InstallInlineDetour32(g_ReceiveDetour, receive, reinterpret_cast<void*>(&ReceiveHook),
                                           sizeof(kPrologue), kPrologue, sizeof(kPrologue), &g_ReceiveStock) && ok;
                LogShimA(ok ? LogLevel::Info : LogLevel::Warn, kComponent, "Receive guard %s",
                         ok ? "installed" : "write failed");
            }

            void InstallAudioMessageName()
            {
                uint32_t play = 0, site = 0;
                const HookEngine::EngineRow rows[] = {
                    { "AudioMessagePlay", &play },
                    { "LuaAudioMessageCall", &site },
                };
                if (!HookEngine::BindEngineRows("LuaApiGuards AudioMessage", rows) || !AllCall(&site, 1, play))
                    return;
                Assign(g_AudioMessage, play);
                const bool ok = Redirect(site, &AudioMessageHook);
                LogShimA(ok ? LogLevel::Info : LogLevel::Warn, kComponent, "AudioMessage name copy %s",
                         ok ? "installed" : "write failed");
            }

            void InstallDeleteObjectInfo()
            {
                bool enabled = true;
                static const EnvSwitches::EnvSwitch switches[] = {
                    { &enabled, EnvSwitches::Kind::KillSwitch,
                      "OPENSHIM_DISABLE_LUA_DELETE_OBJECT_INFO", "BZR_DISABLE_LUA_DELETE_OBJECT_INFO" },
                };
                EnvSwitches::Apply(switches, EnvFlagEnabled);
                if (!enabled)
                {
                    LogShimA(LogLevel::Info, kComponent, "DeleteObject info disabled ([Fixes] LuaDeleteObjectInfo = 0)");
                    return;
                }
                uint32_t pcall = 0, site = 0, getObject = 0;
                const HookEngine::EngineRow rows[] = {
                    { "LuaPCall", &pcall },
                    { "LuaDeleteObjectPCallCall", &site },
                    { "GameObjectHandleGetObjRaw", &getObject },
                };
                // g_GetHandle is bound with the argument guards, which hold the getters.
                if (!g_GetHandle || !HookEngine::BindEngineRows("LuaApiGuards DeleteObject", rows) ||
                    !AllCall(&site, 1, pcall))
                    return;
                Assign(g_PCall, pcall);
                Assign(g_GetObjectRaw, getObject);
                const bool ok = Redirect(site, &DeleteObjectPCallHook);
                LogShimA(ok ? LogLevel::Info : LogLevel::Warn, kComponent, "DeleteObject info %s",
                         ok ? "installed" : "write failed");
            }

            // Fires the mission's DeletePlayer (vtable slot +0x2C) for a player
            // about to be deleted, exactly as the leave path at 0x0057676F does:
            // get the current mission, skip the call when there is none. The
            // dispatch itself (0x0050B0B0) checks the Lua state and pcalls, so a
            // script error cannot longjmp out of the delete.
            void FireKickDeletePlayer(void* player)
            {
                void* const mission = g_MissionGetCurrent();
                if (!mission || !player)
                    return;
                using FnDeletePlayer = void(__thiscall*)(void* mission, void* player);
                const FnDeletePlayer fn = (*reinterpret_cast<FnDeletePlayer**>(mission))[0x2C / sizeof(void*)];
                if (fn)
                    fn(mission, player);
            }

            // Entry contract, verified at the four sites in patches.json
            // (LuaKickDeletePlayer*Call): push 1; mov ecx, <NetPlayer*>; call
            // 0x005715A0. __thiscall(player, flags), ret 4, returns the player.
            // __thiscall in stock; edx is unused.
            void* __fastcall KickDeleteHook(void* player, void*, int flags)
            {
                FireKickDeletePlayer(player);
                return g_DeletingDtor(player, flags);
            }

            void InstallKickDeletePlayer()
            {
                bool enabled = true;
                static const EnvSwitches::EnvSwitch switches[] = {
                    { &enabled, EnvSwitches::Kind::KillSwitch,
                      "OPENSHIM_DISABLE_LUA_KICK_DELETE_PLAYER", "BZR_DISABLE_LUA_KICK_DELETE_PLAYER" },
                };
                EnvSwitches::Apply(switches, EnvFlagEnabled);
                if (!enabled)
                {
                    LogShimA(LogLevel::Info, kComponent, "kick DeletePlayer events disabled ([Fixes] LuaKickDeletePlayer = 0)");
                    return;
                }
                uint32_t dtor = 0, missionGet = 0, sites[4] = {};
                const HookEngine::EngineRow rows[] = {
                    { "NetPlayerDeletingDtor", &dtor },
                    { "LuaKickDeletePlayerHostCall", &sites[0] },
                    { "LuaKickDeletePlayerAutoHostCall", &sites[1] },
                    { "LuaKickDeletePlayerMessageCall", &sites[2] },
                    { "LuaKickDeletePlayerAutoMessageCall", &sites[3] },
                    { "AiMissionGetCurrent", &missionGet },
                };
                if (!HookEngine::BindEngineRows("LuaApiGuards kick DeletePlayer", rows) ||
                    !AllCall(sites, 4, dtor))
                    return;
                Assign(g_DeletingDtor, dtor);
                Assign(g_MissionGetCurrent, missionGet);
                bool ok = true;
                for (const uint32_t site : sites)
                    ok = Redirect(site, &KickDeleteHook) && ok;
                LogShimA(ok ? LogLevel::Info : LogLevel::Warn, kComponent, "kick DeletePlayer events %s",
                         ok ? "installed" : "write failed");
            }

            // Fixed-size BZN string load wrapper. Stock ASCII mode uses unbounded
            // sscanf into dst (overwriting adjacent stack /GS cookies on full
            // fields); stock binary mode copies `size` raw bytes with no NUL
            // room. Dynamic length-prefixed callers (AiPath, LuaMission) stay
            // on stock BznInString directly.
            uint32_t __cdecl SafeInStringFixed(void* file, char* dst, uint32_t size)
            {
                if (!dst || size == 0)
                    return g_BznInString(file, dst, size);
                if (*g_BznBinaryFlag == 0)
                {
                    const char* const cursor = *g_BznAsciiCursor;
                    const char* const end = *g_BznAsciiEnd;
                    std::size_t lineLen = 0;
                    if (cursor && end && cursor <= end)
                    {
                        const char* p = cursor;
                        while (p < end && (*p == '\n' || *p == ' ' || *p == '\t'))
                            ++p;
                        while (p < end && *p != '\r' && *p != '\n' && *p != '\0')
                            ++p;
                        lineLen = static_cast<std::size_t>(p - cursor);
                    }
                    const std::size_t tmpSize = (std::max<std::size_t>)(lineLen, size) + 1;
                    std::unique_ptr<char[]> tmp(new (std::nothrow) char[tmpSize]);
                    if (!tmp)
                        return g_BznInString(file, dst, size);
                    tmp[0] = '\0';
                    const uint32_t ok = g_BznInString(file, tmp.get(), size);
                    if ((ok & 0xFFu) != 0)
                    {
                        const std::size_t len = ::strnlen(tmp.get(), tmpSize - 1);
                        const std::size_t fit = Utf8FitLength(tmp.get(), len, size - 1);
                        if (fit > 0)
                            std::memcpy(dst, tmp.get(), fit);
                        dst[fit] = '\0';
                        if (len >= size && InterlockedIncrement(&g_SaveStringLogs[0]) <= kRejectLogsPerFunction)
                            LogShimA(LogLevel::Warn, kComponent,
                                     "save load: ASCII string (%u bytes) cut to %u bytes for %u-byte field",
                                     static_cast<unsigned>(len), static_cast<unsigned>(fit),
                                     static_cast<unsigned>(size));
                    }
                    return ok;
                }
                const uint32_t ok = g_BznInString(file, dst, size);
                if ((ok & 0xFFu) != 0)
                {
                    const std::size_t len = ::strnlen(dst, size);
                    if (len == size)
                    {
                        const std::size_t fit = Utf8FitLength(dst, size, size - 1);
                        dst[fit] = '\0';
                        if (InterlockedIncrement(&g_SaveStringLogs[0]) <= kRejectLogsPerFunction)
                            LogShimA(LogLevel::Warn, kComponent,
                                     "save load: unterminated binary string cut to %u bytes for %u-byte field",
                                     static_cast<unsigned>(fit), static_cast<unsigned>(size));
                    }
                }
                return ok;
            }

            // Fixed-size BZN string save wrapper. Guarantees at most size - 1
            // bytes (without splitting a UTF-8 sequence) followed by NUL padding,
            // so both ASCII and binary saves leave room for the terminator.
            uint32_t __cdecl SafeOutStringFixed(void* file, const char* src, uint32_t size, const char* key)
            {
                if (!src || size == 0)
                    return g_BznOutString(file, src, size, key);
                const std::size_t len = ::strnlen(src, size);
                if (len < size)
                    return g_BznOutString(file, src, size, key);
                const std::size_t fit = Utf8FitLength(src, size, size - 1);
                std::unique_ptr<char[]> buf(new (std::nothrow) char[size]);
                if (!buf)
                    return g_BznOutString(file, src, size, key);
                std::memset(buf.get(), 0, size);
                if (fit > 0)
                    std::memcpy(buf.get(), src, fit);
                if (InterlockedIncrement(&g_SaveStringLogs[1]) <= kRejectLogsPerFunction)
                    LogShimA(LogLevel::Warn, kComponent,
                             "save write: full %u-byte field \"%s\" cut to %u bytes for NUL terminator",
                             static_cast<unsigned>(size), key ? key : "", static_cast<unsigned>(fit));
                return g_BznOutString(file, buf.get(), size, key);
            }

            void InstallSaveStringGuards()
            {
                uint32_t inString = 0, outString = 0, linePrep = 0;
                uint32_t inSites[13] = {};
                uint32_t outSites[9] = {};
                const HookEngine::EngineRow rows[] = {
                    { "BznInString", &inString },
                    { "BznOutString", &outString },
                    { "BznAsciiLinePrepare", &linePrep },
                    { "BznInStringAiMissionResultCall", &inSites[0] },
                    { "BznInStringGameObjectLabelCall", &inSites[1] },
                    { "BznInStringGameObjectNameCall", &inSites[2] },
                    { "BznInStringObjectiveNameCall", &inSites[3] },
                    { "BznInStringMissionFile1Call", &inSites[4] },
                    { "BznInStringTerrainNameCall", &inSites[5] },
                    { "BznInStringPlayerSide1Call", &inSites[6] },
                    { "BznInStringMissionFile2Call", &inSites[7] },
                    { "BznInStringMissionFile3Call", &inSites[8] },
                    { "BznInStringPlayerSide2Call", &inSites[9] },
                    { "BznInStringAipName1Call", &inSites[10] },
                    { "BznInStringAipName2Call", &inSites[11] },
                    { "BznInStringMissionClassNameCall", &inSites[12] },
                    { "BznOutStringAiMissionResultCall", &outSites[0] },
                    { "BznOutStringGameObjectLabelCall", &outSites[1] },
                    { "BznOutStringGameObjectNameCall", &outSites[2] },
                    { "BznOutStringObjectiveNameCall", &outSites[3] },
                    { "BznOutStringMissionFileCall", &outSites[4] },
                    { "BznOutStringTerrainNameCall", &outSites[5] },
                    { "BznOutStringPlayerSideCall", &outSites[6] },
                    { "BznOutStringAipNameCall", &outSites[7] },
                    { "BznOutStringMissionClassNameCall", &outSites[8] },
                };
                if (!HookEngine::BindEngineRows("LuaApiGuards save strings", rows) ||
                    !AllCall(inSites, sizeof(inSites) / sizeof(inSites[0]), inString) ||
                    !AllCall(outSites, sizeof(outSites) / sizeof(outSites[0]), outString))
                    return;

                uint8_t opBinary[3] = {}, opCursor = 0, opEnd[2] = {};
                uint32_t binaryFlagAddr = 0, asciiCursorAddr = 0, asciiEndAddr = 0;
                if (!HookEngine::ReadMemory(inString + 6, opBinary, sizeof(opBinary)) ||
                    opBinary[0] != 0x0F || opBinary[1] != 0xB6 || opBinary[2] != 0x05 ||
                    !HookEngine::ReadMemory(linePrep + 3, &opCursor, sizeof(opCursor)) || opCursor != 0xA1 ||
                    !HookEngine::ReadMemory(linePrep + 28, opEnd, sizeof(opEnd)) ||
                    opEnd[0] != 0x3B || opEnd[1] != 0x15 ||
                    !HookEngine::ReadMemory(inString + 9, &binaryFlagAddr, sizeof(binaryFlagAddr)) ||
                    !HookEngine::ReadMemory(linePrep + 4, &asciiCursorAddr, sizeof(asciiCursorAddr)) ||
                    !HookEngine::ReadMemory(linePrep + 30, &asciiEndAddr, sizeof(asciiEndAddr)) ||
                    !binaryFlagAddr || !asciiCursorAddr || !asciiEndAddr)
                {
                    LogShimA(LogLevel::Warn, kComponent, "save string globals could not be read; guard not installed");
                    return;
                }

                Assign(g_BznInString, inString);
                Assign(g_BznOutString, outString);
                g_BznBinaryFlag = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(binaryFlagAddr));
                g_BznAsciiCursor = reinterpret_cast<char* const*>(static_cast<uintptr_t>(asciiCursorAddr));
                g_BznAsciiEnd = reinterpret_cast<char* const*>(static_cast<uintptr_t>(asciiEndAddr));

                bool ok = true;
                for (const uint32_t site : inSites)
                    ok = Redirect(site, &SafeInStringFixed) && ok;
                for (const uint32_t site : outSites)
                    ok = Redirect(site, &SafeOutStringFixed) && ok;
                LogShimA(ok ? LogLevel::Info : LogLevel::Warn, kComponent,
                         "fixed-size save string guards %s (13 load, 9 save sites)",
                         ok ? "installed" : "write failed");
            }

            void InstallTimerOwnership()
            {
                uint32_t startUp = 0, scriptSetup = 0, setupCall = 0, clocks[2] = {};
                const HookEngine::EngineRow rows[] = {
                    { "CockpitTimerStartUp", &startUp },
                    { "LuaMissionScriptSetup", &scriptSetup },
                    { "LuaMissionScriptSetupCall", &setupCall },
                    { "MultSTMissionClockCall", &clocks[0] },
                    { "MultDMEventClockCall", &clocks[1] },
                };
                if (!HookEngine::BindEngineRows("LuaApiGuards timer", rows) || !AllCall(clocks, 2, startUp) ||
                    !AllCall(&setupCall, 1, scriptSetup))
                    return;
                Assign(g_TimerStartUp, startUp);
                Assign(g_ScriptSetup, scriptSetup);
                // The reset goes in first: without it ownership could outlive its mission.
                const bool ok = Redirect(setupCall, &ScriptSetupHook) && Redirect(clocks[0], &MatchClockHook) &&
                                Redirect(clocks[1], &MatchClockHook);
                LogShimA(ok ? LogLevel::Info : LogLevel::Warn, kComponent, "script cockpit timer in multiplayer %s",
                         ok ? "installed" : "write failed");
            }
        }

        void InstallLuaApiGuardsIfPossible()
        {
            if (g_Done.exchange(true))
                return;
            if (!IsEnabled())
            {
                LogShimA(LogLevel::Info, kComponent, "disabled ([Fixes] LuaApiGuards = 0)");
                return;
            }
            InstallArgumentGuards();
            InstallOpenOdfBound();
            InstallAipNameCopy();
            InstallObjectiveNameCompare();
            InstallSendValueGuard();
            InstallReceiveGuard();
            InstallAudioMessageName();
            InstallDeleteObjectInfo();
            InstallKickDeletePlayer();
            InstallTimerOwnership();
            InstallSaveStringGuards();
        }
    }
}
