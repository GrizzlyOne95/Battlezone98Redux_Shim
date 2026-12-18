// script_crash_guards.cpp
// BZR Open Shim - stock null reads that a mission script or a bad ODF can
// reach. Guards 1 and 2 change only the case that would have crashed. Guard 3
// also changes a late "off" in single player; see below. Rules: script_crash_guard_policy.h.
//
//   1. Patrol on a team with no strategic AI (#1587).
//   2. An Armory holding a powerup whose weapon class is unknown (#1589). The
//      load-time half of that bug is the BYTES patch "Unknown Weapon Powerup
//      Name Guard" in patches.h.
//   3. SetAIControl switching a team on after the mission has started (#1591).
//      In single player the call is made to work instead: it is queued, and the
//      next AI tick builds the team's record or starts and stops its planning.
//      Stock's late "off" also stops the team's bookkeeping, which leaves
//      freed units in its lists; here only the planning stops.
#include "script_crash_guards.h"
#include "script_crash_guard_policy.h"
#include "bzr_hooks_internal.h"
#include "hook_engine.h"
#include "patcher.h"
#include "shim_log.h"
#include <Windows.h>
#include <cstring>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            constexpr char kPatrolName[] = "Patrol Missing AI Guard";
            constexpr char kArmoryName[] = "Unknown Weapon Armory Guard";
            constexpr char kSetAiName[] = "Late SetAIControl Guard";
            constexpr char kTickName[] = "AI Control Toggle Tick";
            constexpr char kQueryLuaName[] = "AI Control Toggle Query Lua";
            constexpr char kQueryRemovalName[] = "AI Control Toggle Query Removal";
            constexpr char kResetName[] = "AI Control Toggle Mission Reset";
            constexpr long kMaxLogs = 8;

            using FnPatrolNewSpot = int(__thiscall*)(void* task);
            using FnSetAiControl = void(__cdecl*)(int team, int enable);
            using FnGetTeam = int(__thiscall*)(void* self);

            FnPatrolNewSpot g_PatrolNewSpot = nullptr;
            FnSetAiControl g_SetAiControl = nullptr;
            void* g_ArmoryGetCarrier = nullptr;

            using FnAiTick = void(__cdecl*)();
            using FnGetAiControl = bool(__cdecl*)(int team);
            using FnTeamCall = void(__cdecl*)(int team);
            using FnIterBegin = void(__cdecl*)(void* iter, int team);
            using FnIterNext = void*(__cdecl*)(void* iter);
            using FnGetScrap = int(__thiscall*)(void* team);
            using FnAipGet = void*(__thiscall*)(void* registry, int index);
            using FnSetPlan = void(__cdecl*)(int team, void* plan);
            using FnSetRelation = void(__cdecl*)(int team, int other, int relation);

            FnAiTick g_AiTick = nullptr;
            FnGetAiControl g_GetAiControl = nullptr;
            FnSetAiControl g_ResetSetAiControl = nullptr;
            unsigned g_ToggleHooks = 0; // one bit per toggle hook written into the game
            constexpr unsigned kAllToggleHooks = 0xF;

            struct ToggleRows
            {
                uint32_t flag, planning, credits, relations, allocated, teams, aipIndex, aipRegistry;
                uint32_t createTeam, enableTeam, iterBegin, iterNext, getScrap, aipGet, setPlan, setRelation;
            } g_Rows = {};
            constexpr int kTeamStride = 0x1E0;

            enum class Want : uint8_t { Nothing, Off, On };
            Want g_Want[ScriptCrashGuardPolicy::kTeamCount] = {};
            bool g_Paused[ScriptCrashGuardPolicy::kTeamCount] = {};  // switched off by a script, record kept
            uint32_t g_AiTeamTable = 0; // address of the pointer to the 16 team records
            uint32_t g_AiRunning = 0;   // address of the "strategic AI is running" int
            volatile long g_PatrolLogs = 0;
            volatile long g_SetAiLogs = 0;  // refusals
            volatile long g_ToggleLogs = 0; // changes made

            template <typename T>
            T& Field(void* base, size_t offset)
            {
                return *reinterpret_cast<T*>(static_cast<uint8_t*>(base) + offset);
            }

            // Null outside a running mission. The engine frees the records when a
            // mission ends but leaves the pointer behind.
            void** TeamRecords()
            {
                if (*reinterpret_cast<const int*>(static_cast<uintptr_t>(g_AiRunning)) == 0)
                    return nullptr;
                return *reinterpret_cast<void***>(static_cast<uintptr_t>(g_AiTeamTable));
            }

            bool TeamHasAi(int team)
            {
                void** records = TeamRecords();
                return records && team >= 0 && team < ScriptCrashGuardPolicy::kTeamCount && records[team];
            }

            int TaskTeam(void* task)
            {
                // The same virtual call the stock patrol code makes.
                void* craft = Field<void*>(task, 0x150);
                void* self = static_cast<uint8_t*>(craft) + 0x18;
                return (*static_cast<FnGetTeam**>(self))[1](self);
            }

            // Replaces PatrolTask's "pick a new spot" call, made when the path
            // has been driven. 1 = carry on, 0 = stock drops the order.
            int __fastcall PatrolNewSpotGuard(void* task, void*)
            {
                const int team = TaskTeam(task);
                if (TeamHasAi(team))
                    return g_PatrolNewSpot(task);

                void* path = Field<void*>(task, 0x134);
                const int count = path ? Field<int>(path, 4) : 0;
                const float* points = path ? Field<const float*>(path, 8) : nullptr;
                const bool restart = ScriptCrashGuardPolicy::PatrolPathCanRestart(points, count);
                if (InterlockedIncrement(&g_PatrolLogs) <= kMaxLogs)
                    Log(L"[PATROLGUARD] team %d has no strategic AI; %s (path points=%d)\n", team,
                        restart ? L"the patrol drives its own path again" : L"the patrol order ends",
                        count);
                if (!restart)
                    return 0;

                // What stock does at the end of a looping path: aim at point 0.
                // State 2 (drive), not 1, which would pick the nearest point,
                // the one just reached.
                Field<int>(task, 0x138) = 0;
                Field<float>(task, 0x28) = points[0];
                Field<float>(task, 0x2C) = 0.0f;
                Field<float>(task, 0x30) = points[1];
                Field<int>(task, 0x0C) = 2;
                Field<int>(task, 0x08) = 1;
                return 1;
            }

            // Replaces the Armory target check's first GetCarrier(target) call
            // (thiscall, so ecx is kept). The caller's [ebp-4] is the selected powerup's class and
            // +0x170 its weapon class, which the caller reads unchecked a few
            // instructions later. "No carrier" makes it answer "not a target".
            __declspec(naked) void ArmoryCarrierGuard()
            {
                __asm
                {
                    mov eax, [ebp - 4]
                    test eax, eax
                    jz stock
                    cmp dword ptr [eax + 0x170], 0
                    jne stock
                    xor eax, eax
                    ret
                stock:
                    jmp dword ptr [g_ArmoryGetCarrier]
                }
            }

            template <typename T>
            T* At(uint32_t address, size_t offset = 0)
            {
                return reinterpret_cast<T*>(static_cast<uintptr_t>(address) + offset);
            }

            template <typename Fn>
            Fn Call(uint32_t address)
            {
                return reinterpret_cast<Fn>(static_cast<uintptr_t>(address));
            }

            bool BindToggleRows()
            {
                static const bool bound = [] {
                    const HookEngine::EngineRow rows[] = {
                        { "AiTeamData", &g_Rows.flag },
                        { "AiTeamPlanning", &g_Rows.planning },
                        { "AiTeamCredits", &g_Rows.credits },
                        { "AiTeamRelations", &g_Rows.relations },
                        { "AiConstructionAllocated", &g_Rows.allocated },
                        { "TeamPointerTable", &g_Rows.teams },
                        { "AipIndexByTeam", &g_Rows.aipIndex },
                        { "AipRegistry", &g_Rows.aipRegistry },
                        { "AiCreateTeam", &g_Rows.createTeam },
                        { "AiEnableTeam", &g_Rows.enableTeam },
                        { "AiAttachmentIterBegin", &g_Rows.iterBegin },
                        { "AiAttachmentIterNext", &g_Rows.iterNext },
                        { "TeamGetScrap", &g_Rows.getScrap },
                        { "AipRegistryGet", &g_Rows.aipGet },
                        { "AiSetPlan", &g_Rows.setPlan },
                        { "AiSetRelation", &g_Rows.setRelation },
                    };
                    return HookEngine::BindEngineRows("SetAIControl toggle", rows);
                }();
                return bound;
            }

            // Builds the strategic AI of a team that started without one.
            // Returns null, or why not.
            const wchar_t* CreateTeamAi(int team)
            {
                const size_t row = static_cast<size_t>(team) * kTeamStride;
                void* teamObject = At<void*>(g_Rows.teams)[team];
                if (!teamObject)
                    return L"the team does not exist in this mission";
                if (At<int>(g_Rows.allocated)[team] != 0)
                    return L"its build table is already in use";

                // The engine files each unit under the team it was made for. One
                // that changed sides since would be added to its old team twice.
                alignas(8) uint8_t iter[0x80] = {}; // the engine's is 0x50 bytes
                int units = 0;
                Call<FnIterBegin>(g_Rows.iterBegin)(iter, team);
                while (void* unit = Call<FnIterNext>(g_Rows.iterNext)(iter))
                {
                    if (Field<signed char>(unit, 0x10) != team)
                        return L"one of its units was made for another team";
                    ++units;
                }

                int* relations = At<int>(g_Rows.relations, row);
                int savedRelations[ScriptCrashGuardPolicy::kTeamCount];
                std::memcpy(savedRelations, relations, sizeof(savedRelations));
                *At<int>(g_Rows.credits, row) = Call<FnGetScrap>(g_Rows.getScrap)(teamObject);
                *At<uint8_t>(g_Rows.flag, row) = 1;
                Call<FnTeamCall>(g_Rows.createTeam)(team);
                for (int other = 0; other < ScriptCrashGuardPolicy::kTeamCount; ++other)
                    if (relations[other] != savedRelations[other])
                        Call<FnSetRelation>(g_Rows.setRelation)(team, other, savedRelations[other]);
                if (!TeamHasAi(team))
                {
                    *At<uint8_t>(g_Rows.flag, row) = 0;
                    return L"the engine made no record";
                }
                Call<FnTeamCall>(g_Rows.enableTeam)(team);

                // SetAIP on a team with no record only notes the plan.
                const int aip = At<int>(g_Rows.aipIndex)[team];
                void* entry = aip >= 0 ? Call<FnAipGet>(g_Rows.aipGet)(At<void>(g_Rows.aipRegistry), aip) : nullptr;
                void* plan = entry ? Field<void*>(entry, 0x10) : nullptr;
                if (plan)
                    Call<FnSetPlan>(g_Rows.setPlan)(team, plan);
                Log(L"[SETAICONTROL] team %d: strategic AI started mid-mission (units=%d, plan=%hs)\n",
                    team, units, plan ? "set" : "none yet");
                return nullptr;
            }

            void ApplyToggle(int team, bool on)
            {
                using namespace ScriptCrashGuardPolicy;
                const bool flag = *At<uint8_t>(g_Rows.flag, static_cast<size_t>(team) * kTeamStride) != 0;
                const wchar_t* refused = nullptr;
                switch (JudgeToggle(on, TeamHasAi(team), flag))
                {
                case ToggleAction::None:
                    return;
                case ToggleAction::StopPlanning:
                    At<int>(g_Rows.planning)[team] = 0;
                    g_Paused[team] = true;
                    break;
                case ToggleAction::StartPlanning:
                    Call<FnTeamCall>(g_Rows.enableTeam)(team);
                    g_Paused[team] = false;
                    break;
                case ToggleAction::CreateTeam:
                    refused = CreateTeamAi(team);
                    break;
                case ToggleAction::RefuseStaleRecord:
                    refused = L"its AI was switched off by something else and is out of date";
                    break;
                }
                if (InterlockedIncrement(refused ? &g_SetAiLogs : &g_ToggleLogs) > kMaxLogs)
                    return;
                if (refused)
                    Log(L"[SETAICONTROL] SetAIControl(%d, true) ignored: %ls\n", team, refused);
                else
                    Log(L"[SETAICONTROL] team %d: AI %hs\n", team, on ? "on" : "off");
            }

            // Runs the queued changes just before the engine's own AI step, when
            // every unit has its AI attachment. Only single player queues; a
            // change still queued when a session turns networked is dropped.
            void __cdecl AiTickHook()
            {
                if (TeamRecords())
                {
                    const bool single = IsSinglePlayerSession();
                    for (int team = 0; team < ScriptCrashGuardPolicy::kTeamCount; ++team)
                    {
                        const Want want = g_Want[team];
                        g_Want[team] = Want::Nothing;
                        if (want != Want::Nothing && single)
                            ApplyToggle(team, want == Want::On);
                    }
                }
                g_AiTick();
            }

            // GetAIControl reports what the script asked for, and never "on"
            // for a team the AI has no record of.
            bool __cdecl GetAiControlHook(int team)
            {
                const bool stock = g_GetAiControl(team);
                if (team < 0 || team >= ScriptCrashGuardPolicy::kTeamCount || (!stock && g_Want[team] == Want::Nothing))
                    return stock;
                const int want = g_Want[team] == Want::Nothing ? -1 : g_Want[team] == Want::On ? 1 : 0;
                return ScriptCrashGuardPolicy::ReportAiControl(IsSinglePlayerSession(), want, g_Paused[team],
                                                               TeamRecords() != nullptr, TeamHasAi(team), stock);
            }

            // The mission constructor's own SetAIControl(2, true), made before
            // the script loads: forget the last mission's changes. This runs for
            // every mission, network ones and save loads included: every mission
            // class in the exe derives from AiMission (RTTI; LuaMissionMP and
            // MultDM/MultST too), the save loader builds the mission through
            // the same constructor (0x005D7370), and just before this call the
            // constructor zeroes all 16 AI team blocks, flag bytes included
            // (0x006A3170 -> 0x006A1A30). Nothing from an earlier mission's
            // toggles survives into the next one.
            //
            // Save/load: the engine saves neither the flag bytes nor this
            // state; DR_AI_Init rebuilds the AI from whatever the mission sets
            // while it loads. A script that switched a team mid-mission must
            // call SetAIControl again from Load(), as stock already requires.
            void __cdecl MissionResetHook(int team, int enable)
            {
                for (int i = 0; i < ScriptCrashGuardPolicy::kTeamCount; ++i)
                {
                    g_Paused[i] = false;
                    g_Want[i] = Want::Nothing;
                }
                InterlockedExchange(&g_SetAiLogs, 0);
                InterlockedExchange(&g_ToggleLogs, 0);
                g_ResetSetAiControl(team, enable);
            }

            // Replaces the call inside the Lua binding only; the engine's own
            // calls and OpenShim's skirmish code do not pass through here.
            void __cdecl SetAiControlGuard(int team, int enable)
            {
                using namespace ScriptCrashGuardPolicy;
                const bool on = (enable & 0xFF) != 0;
                const bool canToggle = g_ToggleHooks == kAllToggleHooks && IsSinglePlayerSession();
                const AiControlCall verdict =
                    JudgeSetAiControl(team, on, TeamRecords() != nullptr, TeamHasAi(team), canToggle);
                if (verdict == AiControlCall::Queue)
                {
                    g_Want[team] = on ? Want::On : Want::Off;
                    return;
                }
                if (verdict == AiControlCall::Pass)
                {
                    g_SetAiControl(team, enable);
                    return;
                }
                if (InterlockedIncrement(&g_SetAiLogs) <= kMaxLogs)
                    Log(verdict == AiControlCall::RefuseTeam
                            ? L"[SETAICONTROL] ignored: team %d does not exist\n"
                            : L"[SETAICONTROL] ignored: SetAIControl(%d, true) after the mission started; "
                              L"call it while the script loads\n",
                        team);
            }
        }

        bool IsScriptCrashGuardPatchName(const char* name)
        {
            return std::strcmp(name, kPatrolName) == 0 || std::strcmp(name, kArmoryName) == 0 ||
                   std::strcmp(name, kSetAiName) == 0 || std::strcmp(name, kTickName) == 0 ||
                   std::strcmp(name, kQueryLuaName) == 0 || std::strcmp(name, kQueryRemovalName) == 0 ||
                   std::strcmp(name, kResetName) == 0;
        }

        void NoteScriptCrashGuardInstalled(const char* name)
        {
            const char* const hooks[] = { kTickName, kQueryLuaName, kQueryRemovalName, kResetName };
            for (unsigned i = 0; i < 4; ++i)
                if (std::strcmp(name, hooks[i]) == 0)
                    g_ToggleHooks |= 1u << i;
        }

        uint32_t PrepareScriptCrashGuard(const char* name, uint32_t site, void* originalTarget)
        {
            const bool armory = std::strcmp(name, kArmoryName) == 0;
            const bool patrol = std::strcmp(name, kPatrolName) == 0;
            if (!armory)
            {
                g_AiTeamTable = HookEngine::EngineAddress("AiTeamTable");
                g_AiRunning = HookEngine::EngineAddress("AiGameInitialised");
            }
            if (!originalTarget || (!armory && (g_AiTeamTable == 0 || g_AiRunning == 0)))
            {
                Log(L"[CRASHGUARD] %hs not installed site=0x%08X original=%p aiTeamTable=0x%08X; leaving stock call\n",
                    name, site, originalTarget, g_AiTeamTable);
                return 0;
            }
            void* detour = nullptr;
            const auto toggle = [&](void* hook) {
                if (BindToggleRows()) // it logs a row that does not match
                    detour = hook;
            };
            if (std::strcmp(name, kTickName) == 0)
            {
                g_AiTick = reinterpret_cast<FnAiTick>(originalTarget);
                toggle(reinterpret_cast<void*>(AiTickHook));
            }
            else if (std::strcmp(name, kQueryLuaName) == 0 || std::strcmp(name, kQueryRemovalName) == 0)
            {
                g_GetAiControl = reinterpret_cast<FnGetAiControl>(originalTarget);
                toggle(reinterpret_cast<void*>(GetAiControlHook));
            }
            else if (std::strcmp(name, kResetName) == 0)
            {
                g_ResetSetAiControl = reinterpret_cast<FnSetAiControl>(originalTarget);
                toggle(reinterpret_cast<void*>(MissionResetHook));
            }
            else if (armory)
            {
                g_ArmoryGetCarrier = originalTarget;
                detour = reinterpret_cast<void*>(ArmoryCarrierGuard);
            }
            else if (patrol)
            {
                g_PatrolNewSpot = reinterpret_cast<FnPatrolNewSpot>(originalTarget);
                detour = reinterpret_cast<void*>(PatrolNewSpotGuard);
            }
            else
            {
                g_SetAiControl = reinterpret_cast<FnSetAiControl>(originalTarget);
                detour = reinterpret_cast<void*>(SetAiControlGuard);
            }
            return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(detour));
        }
    }
}
