// lua_api_fixes.cpp -- stock BZR Lua API bug fixes:
//   1. Bounded C-string push for GetWeaponClass / GetBase / GetPilotClass
//   2. HoppedOutOf(h) return count 0 -> 1
//   3. MAT_3D.__newindex whole-vector setters (right/up/front/posit) stack idx 2 -> 3
//   4. GetPlayerHandle(team) local + remote player lookup via GameObject::objectList
//
// Each fix validates its own resolved sites and fails closed independently if
// bytes do not match. See include/lua_api_fixes.h for the exact byte contracts.

#include "lua_api_fixes.h"
#include "lua_api_fixes_install.h"

#include "bzr_object_layout.h"
#include "bzr_options_ui.h"
#include "env_switch_table.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <Windows.h>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace BZROpenShim
{
    namespace LuaApiFixes
    {
        namespace
        {
            constexpr const char* kComponent = "LUAFIX";
            constexpr std::size_t kMaxObjectListEntries = 65536;

            using FnLuaPushLString = void(__cdecl*)(void* L, const char* s, std::size_t len);
            using FnGetPlayerHandleLocal = int(__cdecl*)();
            using FnGetPlayerHandleTeam = int(__cdecl*)(int team);
            using FnGetTeamNum = int(__cdecl*)(int handle);
            using FnGameObjectGetHandle = uint32_t(__thiscall*)(void* obj);

            std::atomic<bool> g_Done{ false };
            std::atomic<bool> g_AnyActive{ false };

            FnLuaPushLString g_StockLuaPushLString = nullptr;
            FnGetPlayerHandleLocal g_StockGetPlayerHandleLocal = nullptr;
            FnGetPlayerHandleTeam g_StockGetPlayerHandleTeam = nullptr;
            FnGetTeamNum g_GetTeamNum = nullptr;
            FnGameObjectGetHandle g_GameObjectGetHandle = nullptr;
            uint32_t g_ObjectListGlobal = 0;

            bool IsEnabled()
            {
                bool enabled = true;
                static const EnvSwitches::EnvSwitch rows[] = {
                    { &enabled, EnvSwitches::Kind::KillSwitch,
                      "OPENSHIM_DISABLE_LUA_API_FIXES", "BZR_DISABLE_LUA_API_FIXES" },
                };
                EnvSwitches::Apply(rows, EnvFlagEnabled);
                return enabled;
            }

            // Replacement target for lua_pushlstring(L, buf, 8) in
            // GetWeaponClass, GetBase, and GetPilotClass.
            void __cdecl PushBoundedCString(void* L, const char* s, std::size_t maxLen)
            {
                const std::size_t len = BoundedCStringLength(s, maxLen);
                g_StockLuaPushLString(L, s, len);
            }

            // Scans GameObject::objectList for a live object on `team` whose
            // replicated `isUser` (+0x78) flag is set.
            int FindPlayerHandleOnTeamFromObjectList(int team)
            {
                if (team < 0 || !g_ObjectListGlobal || !g_GameObjectGetHandle)
                    return 0;

                __try
                {
                    const uint8_t* vec = *reinterpret_cast<uint8_t* const*>(
                        static_cast<uintptr_t>(g_ObjectListGlobal));
                    if (!vec)
                        return 0;

                    void* const* first = *reinterpret_cast<void* const* const*>(vec);
                    void* const* last = *reinterpret_cast<void* const* const*>(vec + 4);
                    if (!first || last < first)
                        return 0;

                    const std::size_t count = static_cast<std::size_t>(last - first);
                    if (count > kMaxObjectListEntries)
                        return 0;

                    for (std::size_t i = 0; i < count; ++i)
                    {
                        void* obj = first[i];
                        if (reinterpret_cast<uintptr_t>(obj) < 0x10000u)
                            continue;

                        const auto* bytes = static_cast<const uint8_t*>(obj);
                        if (bytes[kGameObjectIsUserOffset] == 0)
                            continue;

                        const int objTeam = *reinterpret_cast<const int*>(
                            bytes + ObjectLayout::kGameObjectActualTeam);
                        if (objTeam != team)
                            continue;

                        const auto* obj76 = *reinterpret_cast<const uint8_t* const*>(
                            bytes + ObjectLayout::kGameObjectObj76);
                        if (reinterpret_cast<uintptr_t>(obj76) < 0x10000u)
                            continue;

                        const uint32_t flags = *reinterpret_cast<const uint32_t*>(
                            obj76 + kObj76FlagsOffset);
                        if ((flags & kObj76RemovedFlag) != 0)
                            continue;

                        const int handle = static_cast<int>(g_GameObjectGetHandle(obj));
                        if (handle != 0)
                            return handle;
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return 0;
                }
                return 0;
            }

            // Replacement for stock GetPlayerHandle(int team), which reads
            // Team::slots[0] (never populated by the engine).
            int __cdecl GetPlayerHandleForTeamHook(int team)
            {
                // Fast path: check the local player first.
                if (g_StockGetPlayerHandleLocal && g_GetTeamNum)
                {
                    const int localHandle = g_StockGetPlayerHandleLocal();
                    if (localHandle != 0 && g_GetTeamNum(localHandle) == team)
                        return localHandle;
                }

                // Remote (or fallback local) player lookup via live object list.
                const int found = FindPlayerHandleOnTeamFromObjectList(team);
                if (found != 0)
                    return found;

                // Fall back to stock GetPlayerHandle(team) in case Team::slots[0]
                // was explicitly populated.
                return g_StockGetPlayerHandleTeam ? g_StockGetPlayerHandleTeam(team) : 0;
            }

            // Fix 1: GetWeaponClass, GetBase, GetPilotClass null-padded strings.
            bool InstallBoundedStringFix()
            {
                struct CallSite
                {
                    const char* resolveName;
                    uint32_t addr = 0;
                    uint8_t stock[5] = {};
                    uint32_t target = 0;
                };

                CallSite sites[3] = {
                    { "Lua::GetWeaponClassPushCall",
                      HookEngine::ResolveNamedAddress("Lua::GetWeaponClassPushCall") },
                    { "Lua::GetBasePushCall",
                      HookEngine::ResolveNamedAddress("Lua::GetBasePushCall") },
                    { "Lua::GetPilotClassPushCall",
                      HookEngine::ResolveNamedAddress("Lua::GetPilotClassPushCall") },
                };

                uint32_t commonTarget = 0;
                const uint32_t hookAddr = static_cast<uint32_t>(
                    reinterpret_cast<uintptr_t>(&PushBoundedCString));

                for (auto& s : sites)
                {
                    if (!s.addr || !HookEngine::ReadMemory(s.addr, s.stock, sizeof(s.stock)))
                    {
                        LogShimA(LogLevel::Warn, kComponent,
                                 "%s did not resolve; bounded string fix not installed", s.resolveName);
                        return false;
                    }
                    if (!DecodeRel32CallTarget(s.addr, s.stock, s.target))
                    {
                        LogShimA(LogLevel::Warn, kComponent,
                                 "%s at 0x%08X is not a rel32 call; bounded string fix not installed",
                                 s.resolveName, s.addr);
                        return false;
                    }
                    if (s.target == hookAddr)
                    {
                        LogShimA(LogLevel::Info, kComponent,
                                 "%s at 0x%08X already patched", s.resolveName, s.addr);
                        return true;
                    }
                    if (commonTarget == 0)
                        commonTarget = s.target;
                    else if (commonTarget != s.target)
                    {
                        LogShimA(LogLevel::Warn, kComponent,
                                 "%s target 0x%08X disagrees with lua_pushlstring 0x%08X; standing down",
                                 s.resolveName, s.target, commonTarget);
                        return false;
                    }
                }

                g_StockLuaPushLString = reinterpret_cast<FnLuaPushLString>(
                    static_cast<uintptr_t>(commonTarget));

                std::vector<HookEngine::PatchDef> patches;
                patches.reserve(3);
                for (const auto& s : sites)
                {
                    HookEngine::PatchDef def;
                    def.address = s.addr;
                    def.type = HookEngine::PatchType::BYTES;
                    def.payload.resize(5);
                    EncodeRel32Call(s.addr, hookAddr, def.payload.data());
                    def.name = s.resolveName;
                    def.verified = true;
                    def.expected_original.assign(s.stock, s.stock + 5);
                    patches.push_back(std::move(def));
                }

                const std::vector<bool> applied = HookEngine::ApplyPatches(patches);
                if (applied.size() != patches.size() || !applied[0] || !applied[1] || !applied[2])
                {
                    LogShimA(LogLevel::Warn, kComponent, "bounded string fix write failed");
                    return false;
                }

                LogShimA(LogLevel::Info, kComponent,
                         "installed: bounded C-string push for GetWeaponClass/GetBase/GetPilotClass (lua_pushlstring=0x%08X)",
                         commonTarget);
                return true;
            }

            // Fix 2: HoppedOutOf return count 0 -> 1.
            bool InstallHoppedOutOfFix()
            {
                const uint32_t addr = HookEngine::ResolveNamedAddress("Lua::HoppedOutOfReturn");
                uint8_t window[kHoppedOutOfWindowLen] = {};
                if (!addr || !HookEngine::ReadMemory(addr, window, sizeof(window)))
                {
                    LogShimA(LogLevel::Warn, kComponent, "Lua::HoppedOutOfReturn did not resolve; fix not installed");
                    return false;
                }

                switch (ClassifyHoppedOutOfReturn(window))
                {
                case SiteState::Patched:
                    LogShimA(LogLevel::Info, kComponent, "HoppedOutOf at 0x%08X already patched", addr);
                    return true;
                case SiteState::Unknown:
                    LogShimA(LogLevel::Warn, kComponent,
                             "HoppedOutOf at 0x%08X does not hold stock epilogue; fix not installed", addr);
                    return false;
                case SiteState::Stock:
                    break;
                }

                HookEngine::PatchDef def;
                def.address = addr;
                def.type = HookEngine::PatchType::BYTES;
                def.payload.assign(kHoppedOutOfPatched, kHoppedOutOfPatched + kHoppedOutOfPatchLen);
                def.name = "Lua::HoppedOutOfReturn";
                def.verified = true;
                def.expected_original.assign(kHoppedOutOfStock, kHoppedOutOfStock + kHoppedOutOfPatchLen);

                std::vector<HookEngine::PatchDef> patches{ def };
                const std::vector<bool> applied = HookEngine::ApplyPatches(patches);
                if (applied.size() != 1 || !applied[0])
                {
                    LogShimA(LogLevel::Warn, kComponent, "HoppedOutOf write at 0x%08X failed", addr);
                    return false;
                }

                LogShimA(LogLevel::Info, kComponent, "installed: HoppedOutOf returns 1 handle (0x%08X)", addr);
                return true;
            }

            // Fix 3: MAT_3D.__newindex whole-vector setters stack index 2 -> 3.
            bool InstallMatrixNewIndexFix()
            {
                struct VecSite
                {
                    const char* resolveName;
                    uint32_t addr = 0;
                    uint8_t window[kMatrixVecArgWindowLen] = {};
                    SiteState state = SiteState::Unknown;
                };

                VecSite sites[4] = {
                    { "Lua::MatrixNewIndexRightArg",
                      HookEngine::ResolveNamedAddress("Lua::MatrixNewIndexRightArg") },
                    { "Lua::MatrixNewIndexUpArg",
                      HookEngine::ResolveNamedAddress("Lua::MatrixNewIndexUpArg") },
                    { "Lua::MatrixNewIndexFrontArg",
                      HookEngine::ResolveNamedAddress("Lua::MatrixNewIndexFrontArg") },
                    { "Lua::MatrixNewIndexPositArg",
                      HookEngine::ResolveNamedAddress("Lua::MatrixNewIndexPositArg") },
                };

                bool allPatched = true;
                for (auto& s : sites)
                {
                    if (!s.addr || !HookEngine::ReadMemory(s.addr, s.window, sizeof(s.window)))
                    {
                        LogShimA(LogLevel::Warn, kComponent,
                                 "%s did not resolve; MAT_3D.__newindex fix not installed", s.resolveName);
                        return false;
                    }
                    s.state = ClassifyMatrixVecArgSite(s.window);
                    if (s.state == SiteState::Unknown)
                    {
                        LogShimA(LogLevel::Warn, kComponent,
                                 "%s at 0x%08X does not hold stock bytes; MAT_3D.__newindex fix not installed",
                                 s.resolveName, s.addr);
                        return false;
                    }
                    if (s.state != SiteState::Patched)
                        allPatched = false;
                }

                if (allPatched)
                {
                    LogShimA(LogLevel::Info, kComponent, "MAT_3D.__newindex vector setters already patched");
                    return true;
                }

                std::vector<HookEngine::PatchDef> patches;
                patches.reserve(4);
                for (const auto& s : sites)
                {
                    if (s.state == SiteState::Patched)
                        continue;
                    HookEngine::PatchDef def;
                    def.address = s.addr;
                    def.type = HookEngine::PatchType::BYTES;
                    def.payload.assign(kMatrixVecArgPatched, kMatrixVecArgPatched + kMatrixVecArgPatchLen);
                    def.name = s.resolveName;
                    def.verified = true;
                    def.expected_original.assign(kMatrixVecArgStock, kMatrixVecArgStock + kMatrixVecArgPatchLen);
                    patches.push_back(std::move(def));
                }

                const std::vector<bool> applied = HookEngine::ApplyPatches(patches);
                if (applied.size() != patches.size())
                    return false;
                for (bool ok : applied)
                {
                    if (!ok)
                    {
                        LogShimA(LogLevel::Warn, kComponent, "MAT_3D.__newindex write failed");
                        return false;
                    }
                }

                LogShimA(LogLevel::Info, kComponent,
                         "installed: MAT_3D.__newindex reads stack index 3 for right/up/front/posit");
                return true;
            }

            // Fix 4: GetPlayerHandle(team) local + remote lookup.
            bool InstallGetPlayerHandleTeamFix()
            {
                const uint32_t teamCallAddr = HookEngine::ResolveNamedAddress("Lua::GetPlayerHandleTeamCall");
                // Guard window covers `E8 rel32 ; add esp,4 ; mov [ebp-4],eax ; jmp +8 ; E8 rel32` (19 bytes).
                uint8_t window[19] = {};
                if (!teamCallAddr || !HookEngine::ReadMemory(teamCallAddr, window, sizeof(window)))
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "Lua::GetPlayerHandleTeamCall did not resolve; GetPlayerHandle(team) fix not installed");
                    return false;
                }

                // Verify the trailing layout between the team call and the local call:
                // +5: 83 C4 04 (add esp, 4)
                // +8: 89 45 FC (mov [ebp-4], eax)
                // +11: EB 08   (jmp +8)
                // +13: E8 rel32 (call GetPlayerHandle()) -> Wait: verify exact offset!
                static constexpr uint8_t kBetween[8] = { 0x83, 0xC4, 0x04, 0x89, 0x45, 0xFC, 0xEB, 0x08 };
                if (std::memcmp(window + 5, kBetween, sizeof(kBetween)) != 0)
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "Lua::GetPlayerHandleTeamCall at 0x%08X has unexpected layout; standing down",
                             teamCallAddr);
                    return false;
                }

                uint32_t stockTeamFn = 0;
                uint32_t stockLocalFn = 0;
                if (!DecodeRel32CallTarget(teamCallAddr, window, stockTeamFn) ||
                    !DecodeRel32CallTarget(teamCallAddr + 13u, window + 13, stockLocalFn))
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "Lua::GetPlayerHandleTeamCall at 0x%08X call targets failed to decode; standing down",
                             teamCallAddr);
                    return false;
                }

                const uint32_t hookAddr = static_cast<uint32_t>(
                    reinterpret_cast<uintptr_t>(&GetPlayerHandleForTeamHook));
                if (stockTeamFn == hookAddr)
                {
                    LogShimA(LogLevel::Info, kComponent, "GetPlayerHandle(team) at 0x%08X already patched", teamCallAddr);
                    return true;
                }

                const uint32_t getTeamNumAddr = HookEngine::ResolveNamedAddress("GetTeamNum");
                const uint32_t getHandleAddr = HookEngine::ResolveNamedAddress("GameObject::GetHandle");
                const uint32_t objectListAddr = HookEngine::ResolveNamedAddress("GameObject::objectList");
                if (!getTeamNumAddr || !getHandleAddr || !objectListAddr)
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "GetPlayerHandle(team) dependencies missing (GetTeamNum=0x%08X GetHandle=0x%08X objectList=0x%08X)",
                             getTeamNumAddr, getHandleAddr, objectListAddr);
                    return false;
                }

                g_StockGetPlayerHandleTeam = reinterpret_cast<FnGetPlayerHandleTeam>(
                    static_cast<uintptr_t>(stockTeamFn));
                g_StockGetPlayerHandleLocal = reinterpret_cast<FnGetPlayerHandleLocal>(
                    static_cast<uintptr_t>(stockLocalFn));
                g_GetTeamNum = reinterpret_cast<FnGetTeamNum>(static_cast<uintptr_t>(getTeamNumAddr));
                g_GameObjectGetHandle = reinterpret_cast<FnGameObjectGetHandle>(
                    static_cast<uintptr_t>(getHandleAddr));
                g_ObjectListGlobal = objectListAddr;

                HookEngine::PatchDef def;
                def.address = teamCallAddr;
                def.type = HookEngine::PatchType::BYTES;
                def.payload.resize(5);
                EncodeRel32Call(teamCallAddr, hookAddr, def.payload.data());
                def.name = "Lua::GetPlayerHandleTeamCall";
                def.verified = true;
                def.expected_original.assign(window, window + 5);

                std::vector<HookEngine::PatchDef> patches{ def };
                const std::vector<bool> applied = HookEngine::ApplyPatches(patches);
                if (applied.size() != 1 || !applied[0])
                {
                    LogShimA(LogLevel::Warn, kComponent, "GetPlayerHandle(team) write at 0x%08X failed", teamCallAddr);
                    return false;
                }

                LogShimA(LogLevel::Info, kComponent,
                         "installed: GetPlayerHandle(team) resolves local & remote players (site=0x%08X local=0x%08X stockTeam=0x%08X)",
                         teamCallAddr, stockLocalFn, stockTeamFn);
                return true;
            }
        }

        void InstallLuaApiFixesIfPossible()
        {
            if (g_Done.exchange(true))
                return;
            if (!IsEnabled())
            {
                LogShimA(LogLevel::Info, kComponent, "disabled ([Fixes] LuaApiStockFixes = 0)");
                return;
            }

            const bool f1 = InstallBoundedStringFix();
            const bool f2 = InstallHoppedOutOfFix();
            const bool f3 = InstallMatrixNewIndexFix();
            const bool f4 = InstallGetPlayerHandleTeamFix();
            g_AnyActive.store(f1 || f2 || f3 || f4);
        }

        bool IsActive()
        {
            return g_AnyActive.load();
        }
    }
}
