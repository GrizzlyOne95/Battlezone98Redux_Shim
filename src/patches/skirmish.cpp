#include "skirmish.h"

#include "bzr_hooks_internal.h"
#include "diagnostic_switch.h"
#include "engine_globals.h"
#include "global_cr_assets.h"
#include "hook_engine.h"
#include "openshim_layout.h"
#include "scene_mutation_drain.h"
#include "shim_log.h"
#include "skirmish_policy.h"

#include <Windows.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>

// Native skirmish, phase 0 (issue #1227,
// reverse_engineering/notes/skirmish_phase0_re_20261207.md).
//
// A stock strategy map (multst*.bzn, class MultSTMission) runs offline: the
// stock mission already builds the player's craft at a spawn point. This
// adds what the stock networked Init would have added and what an AI
// opponent needs: a Recycler and scrap for team 1 and for the AI team (at
// the spawn point farthest from the player), the AI team's AIP, and the end
// of the mission when one side has lost every Recycler and Factory.
//
// Everything runs on the frame thread: object creation from the frameStarted
// drain (RunDeferred), or the world render tick when no drain is installed.
// [Skirmish] Enabled defaults to 1 (owner decision 2026-12-07); single player
// only. The pure rules (clamps, alliances, second AI spawn, won/lost) are in
// include/skirmish_policy.h.

namespace BZROpenShim
{
    namespace Skirmish
    {
        namespace
        {
            constexpr char kComponent[] = "SKIRMISH";
            constexpr char kKillSwitch[] = "OPENSHIM_DISABLE_SKIRMISH";

            // GameObject / GameObjectClass layout (mru_class.cpp has the evidence).
            constexpr size_t kObjObj76 = 0xF4;
            constexpr size_t kObjClass = 0xF8;
            constexpr size_t kObjTeam = 0x174;
            constexpr size_t kObj76Matrix = 0x20;
            constexpr size_t kMatrixBytes = 0x40;
            constexpr size_t kMatrixPosit = 0x28;   // doubles x, y, z
            constexpr size_t kClassOdfName = 0x30;  // char[8], may be unterminated
            // GameObjectClass sig, set by each class constructor (RecyclerClass
            // 'RCYC', FactoryClass 'FACT'; auto_group_policy.h IsProducerClassSig).
            constexpr size_t kClassSig = 0x14;
            constexpr uint32_t kSigRecycler = 0x52435943u;  // 'RCYC'
            constexpr uint32_t kSigFactory = 0x46414354u;   // 'FACT'
            constexpr uint32_t kSigScavenger = 0x53434156u; // 'SCAV'
            constexpr uint32_t kSigScrap = 0x53435250u;     // 'SCRP'
            // GameObject "seen" team mask (bit = team). RecycleTask's scrap scan
            // (0x005B6580, test at 0x005B6768) takes only scrap whose bit for the
            // scavenger's team is set; only the radar sweeps set it.
            constexpr size_t kObjSeenMask = 0x190;
            constexpr size_t kTeamCurScrap = 0x16C;         // xor 0x33333333
            constexpr uint32_t kTeamCurScrapXor = 0x33333333u;
            constexpr size_t kTeamMaxScrap = 0x170;
            constexpr size_t kOdfNameMax = 8;

            constexpr int kPlayerTeam = 1;
            constexpr ULONGLONG kTickMs = 500;
            // Seconds after the spawn before a side may lose (both producers
            // must have been seen first, or kNeverSeenMs must have passed).
            constexpr ULONGLONG kEndGraceMs = 10000;
            // A side with no producer this long after the spawn (its Recycler
            // failed to build) counts as having had one, so the game can end.
            constexpr ULONGLONG kNeverSeenMs = 60000;
            // Seconds between the last producer dying and the end screen, as
            // stock missions pass GetTime() + 5.
            constexpr float kEndDelaySeconds = 5.0f;

            using FnFindClassByName = void* (__cdecl*)(const char*);
            using FnBuild = void* (__thiscall*)(void*, const void*, int, int, int, void*);
            using FnAiMissionGetCurrent = void* (__cdecl*)();
            using FnAiMissionAdd = void (__thiscall*)(void*, void*);
            using FnSetScrap = void (__cdecl*)(int, int);
            using FnSetAip = void (__cdecl*)(const char*, int);
            using FnEndMission = void (__thiscall*)(void*, float, const char*);
            using FnGetGameTime = float (__cdecl*)();
            using FnAddObjective = void (__cdecl*)(const char*, uint32_t, float, const char*);
            // Terrain::FloorQuery: terrain plus object floors below y + 1, as
            // stock HoverCraft::Simulate and Lua GetFloorHeightAndNormal use it.
            struct FloorNormal { float x, y, z; };
            using FnFloorQuery = void (__cdecl*)(int ignore, double x, double y, double z, float* floorY,
                                                 FloorNormal* normal, int* floorObject);
            using FnSetAiControl = void (__cdecl*)(int, bool);
            using FnSetPilot = void (__cdecl*)(int, int);
            // PlayerShip swap: GameObject::SetAsUser (thiscall, no args) and
            // the native mission RemoveObject(Handle) stock Lua calls.
            using FnSetAsUser = void (__thiscall*)(void*);
            using FnRemoveObject = void (__cdecl*)(uint32_t);
            // MultSTMission vtable slot 1 (LuaMission Load 0x0050A060), thiscall
            // ret 4. Its EAX result is the load verdict: RtimeClass::Load quits
            // with "failed to load game files" when it is false.
            using FnMissionLoad = uint32_t (__thiscall*)(void*, void*);
            // AI class registry (RE note, Phase 0d). AddObjectClass(cls, maker):
            // registers a class and walks its build tree; maker 0 for a root;
            // a class already registered is a no-op.
            using FnAiAddObjectClass = void (__cdecl*)(void*, void*);
            // The tail of AI init that runs after the registry is built
            // (0x006A2500) and assigns type ids (Units_Init). cdecl void(void).
            using FnAiInitTail = void (__cdecl*)();

            struct Config
            {
                bool enabled = false;
                int aiTeam = 2;
                int startScrap = 40;
                char playerRecycler[16] = "avrecy";
                char aiRecycler[16] = "svrecy";
                char aiPlan[16] = "auto";
                // Empty: keep the craft the map gives the player.
                char playerShip[16] = "";
                // [Skirmish] AiMode: who runs the AI team. aip = native plan only;
                // units = plan builds, CR's aiCore manages the units; full = aiCore
                // does everything and no plan is set; strategy = full under the
                // player's rules (no scrap by difficulty, no scrap shown to it).
                // units/full/strategy need CR.
                enum class AiMode { Aip, Units, Full, Strategy } aiMode = AiMode::Units;
                // [Skirmish] AiDifficulty / Ai2Difficulty: 0..4, -1 = game
                // difficulty. CR's aiCore reads the same keys; here they scale
                // the AI's start scrap.
                int aiDifficulty = -1;
                // [Skirmish] Ai2: a second AI team. off, ally (with the player),
                // enemy (allied with the first AI, against the player) or ffa
                // (free-for-all: against the player and the first AI).
                SkirmishPolicy::Ai2Mode ai2 = SkirmishPolicy::Ai2Mode::Off;
                int ai2Team = 3;
                char ai2Recycler[16] = "cvrecy";
                int ai2Difficulty = -1;
            };

            enum class Phase { Idle, WaitWorld, Spawned, Ended, Off };

            bool g_Installed = false;
            bool g_Bound = false;
            Config g_Config;

            FnFindClassByName g_FindClass = nullptr;
            FnBuild g_Build = nullptr;
            FnAiMissionGetCurrent g_GetMission = nullptr;
            FnSetScrap g_SetScrap = nullptr;
            FnSetAip g_SetAip = nullptr;
            FnEndMission g_Succeed = nullptr;
            FnEndMission g_Fail = nullptr;
            // Optional: unbound, the end screen comes at once and the debrief
            // has no time played.
            FnGetGameTime g_GetGameTime = nullptr;
            // Optional: unbound, no objective is shown.
            FnAddObjective g_AddObjective = nullptr;
            // Optional: unbound, Recyclers go at the stock +20 m offset unchecked.
            FnFloorQuery g_FloorQuery = nullptr;
            FnSetAiControl g_SetAiControl = nullptr;
            FnSetPilot g_SetPilot = nullptr;
            FnMissionLoad g_OrigMissionLoad = nullptr;
            FnAiAddObjectClass g_AiAddObjectClass = nullptr;
            FnAiInitTail g_OrigAiInitTail = nullptr;
            // Test kill only (OPENSHIM_SKIRMISH_TEST_KILL); null leaves it off.
            using FnGetHandle = uint32_t (__thiscall*)(void*);
            // Lua Damage worker: the real damage path, which flags the object dead.
            using FnDamage = void (__cdecl*)(uint32_t, float);
            FnGetHandle g_GetHandle = nullptr;
            FnDamage g_Damage = nullptr;
            FnSetAsUser g_SetAsUser = nullptr;
            FnRemoveObject g_RemoveObject = nullptr;
            constexpr int kStartPilots = 10;
            uintptr_t g_ObjectList = 0;
            uintptr_t g_QueuedName = 0;
            uintptr_t g_AiTeamTable = 0;
            uintptr_t g_TeamPointers = 0;       // Team* [16]; 0 = no scrap scouting
            SkirmishPolicy::ScrapScout g_Scout, g_Scout2;
            SkirmishPolicy::BonusTimer g_Bonus, g_Bonus2;
            FnSetPilot g_AddPilot = nullptr;    // ScriptUtils AddPilot(team, n)
            // Producer deploy state (rts_build_queue.cpp kDeployStateOffset): 2 deployed.
            constexpr size_t kObjDeployState = 0x228;

            Phase g_Phase = Phase::Idle;
            void* g_Mission = nullptr;
            ULONGLONG g_LastTickMs = 0;
            ULONGLONG g_SpawnMs = 0;
            bool g_PlanSet = false;
            bool g_AiDeployHandled = false;
            // Second AI: spawned (or found in a loaded save) this mission.
            bool g_Ai2Active = false;
            bool g_Ai2DeployHandled = false;
            bool g_SeenAi2Producer = false;
            int g_PeakAi2 = 0;
            using FnAlly = void (__cdecl*)(int, int);
            FnAlly g_Ally = nullptr;
            // The objective is added once per fresh skirmish; a loaded game
            // restores its own from the save.
            bool g_ObjectiveDone = false;

            // ---- offline respawn ([Skirmish] Respawn, default 1) -------------
            // Offline, the mission tick (0x0045BF90) fails the mission once the
            // user has no UserProcess, unless IsNetGame says network; a network
            // strategy game respawns the player instead (MultSTMission::Respawn
            // 0x0056F180, which needs Net::theNet and so cannot run offline).
            // Skirmish answers that one IsNetGame call as "network" while the
            // player still owns a Recycler or Factory, and respawns the pilot
            // itself the way stock Respawn does.
            using FnIntVoid = int (__cdecl*)();
            using FnVoidVoid = void (__cdecl*)();
            using FnSetTeamIface = void (__thiscall*)(void*, int);
            bool g_RespawnEnabled = true;
            bool g_RespawnBound = false;
            FnIntVoid g_OrigLossIsNet = nullptr;
            FnIntVoid g_CameraPop = nullptr;
            FnVoidVoid g_EnableInputs = nullptr;
            void* g_SetView = nullptr;  // cdecl(view), called from the thunk
            uintptr_t g_LossCheckCall = 0;
            constexpr ULONGLONG kRespawnDelayMs = 2000;  // stock: now + 2 s
            constexpr unsigned kMaxRespawnFailures = 3;
            constexpr size_t kObjProcess = 0xFC;          // UserProcess / AiProcess
            constexpr uint32_t kSigPerson = 0x50455253u;  // 'PERS'
            constexpr size_t kClassPilotClass = 0xD4;     // vehicle class -> its user pilot class (*suser)
            constexpr size_t kClassPilotCost = 0x50;      // int; 0 = the craft carries no pilot
            constexpr size_t kObjCurPilot = 0xEC;         // craft -> the pilot class that ejects from it
            int g_PlayerProducersNow = 0;
            int g_AiProducersNow = 0;
            int g_Ai2ProducersNow = 0;
            uintptr_t g_GameDifficulty = 0;     // uint8, 0..4
            ULONGLONG g_RespawnDueMs = 0;
            unsigned g_Respawns = 0;
            unsigned g_RespawnFailures = 0;   // 3 in a row: give up, stock loss
            bool g_EndedWon = false;          // CheckEnd handed a win to the mission
            void* g_PilotClass = nullptr;
            double g_PlayerSpawn[3] = {};
            bool g_HasPlayerSpawn = false;
            uint8_t g_PlayerSpawnMatrix[kMatrixBytes] = {};
            bool g_HasSpawnMatrix = false;
            bool g_SeenPlayerProducer = false;
            bool g_SeenAiProducer = false;
            // Debrief numbers for this mission.
            char g_MapStem[17] = {};
            int g_PeakPlayer = 0;
            int g_PeakAi = 0;

            void ReadString(const char* ini, const char* key, const char* fallback, char (&out)[16])
            {
                char buf[64] = {};
                GetPrivateProfileStringA("Skirmish", key, fallback, buf, sizeof(buf), ini);
                // SetAIP copies the plan name into a 16-byte slot without a
                // length check (RE note Q2); ODF names are 8 chars at most.
                if (std::strlen(buf) >= sizeof(out))
                {
                    LogShimA(LogLevel::Warn, kComponent, "%s=%s is too long; using %s", key, buf, fallback);
                    strncpy_s(out, fallback, _TRUNCATE);
                    return;
                }
                strncpy_s(out, buf, _TRUNCATE);
            }

            void LoadConfig()
            {
                const std::string ini = Layout::OpenShimIniPathA();
                g_Config = {};
                // On by default: it only ever acts offline (IsSinglePlayerNow).
                g_Config.enabled = DiagnosticSwitch::IniBool("Skirmish", "Enabled", true, ini.c_str());
                g_Config.aiTeam = SkirmishPolicy::ClampAiTeam(
                    static_cast<int>(GetPrivateProfileIntA("Skirmish", "AiTeam", SkirmishPolicy::kDefaultAiTeam, ini.c_str())));
                g_Config.startScrap = SkirmishPolicy::ClampStartScrap(static_cast<int>(
                    GetPrivateProfileIntA("Skirmish", "StartScrap", SkirmishPolicy::kDefaultStartScrap, ini.c_str())));
                ReadString(ini.c_str(), "PlayerRecycler", "avrecy", g_Config.playerRecycler);
                // Offline respawn while the player still has a Recycler or
                // Factory (as a network strategy game does). Skirmish only.
                g_RespawnEnabled = DiagnosticSwitch::IniBool("Skirmish", "Respawn", true, ini.c_str());
                ReadString(ini.c_str(), "AiRecycler", "svrecy", g_Config.aiRecycler);
                ReadString(ini.c_str(), "AiPlan", "auto", g_Config.aiPlan);
                ReadString(ini.c_str(), "PlayerShip", "", g_Config.playerShip);
                char mode[16] = {};
                ReadString(ini.c_str(), "AiMode", "units", mode);
                if (_stricmp(mode, "aip") == 0)
                    g_Config.aiMode = Config::AiMode::Aip;
                else if (_stricmp(mode, "full") == 0)
                    g_Config.aiMode = Config::AiMode::Full;
                else if (_stricmp(mode, "strategy") == 0)
                    g_Config.aiMode = Config::AiMode::Strategy;
                else
                    g_Config.aiMode = Config::AiMode::Units;
                const auto difficulty = [&](const char* key) {
                    return SkirmishPolicy::ClampDifficulty(
                        static_cast<int>(GetPrivateProfileIntA("Skirmish", key, SkirmishPolicy::kGameDifficulty, ini.c_str())));
                };
                g_Config.aiDifficulty = difficulty("AiDifficulty");
                g_Config.ai2Difficulty = difficulty("Ai2Difficulty");
                char ai2[16] = {};
                ReadString(ini.c_str(), "Ai2", "off", ai2);
                g_Config.ai2 = SkirmishPolicy::ParseAi2(ai2);
                g_Config.ai2Team = SkirmishPolicy::ResolveAi2Team(
                    static_cast<int>(GetPrivateProfileIntA("Skirmish", "Ai2Team", SkirmishPolicy::kDefaultAi2Team, ini.c_str())),
                    g_Config.aiTeam);
                ReadString(ini.c_str(), "Ai2Recycler", "cvrecy", g_Config.ai2Recycler);
            }

            bool Ai2On() { return g_Config.ai2 != SkirmishPolicy::Ai2Mode::Off; }
            // The second AI fights the player (enemy or free-for-all).
            bool Ai2Enemy() { return SkirmishPolicy::Ai2AgainstPlayer(g_Config.ai2); }

            const char* Ai2Label()
            {
                switch (g_Config.ai2)
                {
                case SkirmishPolicy::Ai2Mode::Ally: return "ally";
                case SkirmishPolicy::Ai2Mode::Enemy: return "enemy";
                case SkirmishPolicy::Ai2Mode::Ffa: return "free-for-all";
                default: return "off";
                }
            }

            // Start scrap by difficulty (SkirmishPolicy::AiStartScrap).
            bool PlayerRules();

            // Strategy Simulator starts both sides with the same scrap.
            int AiStartScrap(int difficulty)
            {
                return PlayerRules() ? g_Config.startScrap : SkirmishPolicy::AiStartScrap(g_Config.startScrap, difficulty);
            }

            // Full mode leaves the team without a plan, so it needs aiCore:
            // without CR's scripts the native plan stays on. A CR that does not
            // know strategy runs it as units, which needs the plan too.
            bool UsePlan()
            {
                if (g_Config.aiMode == Config::AiMode::Strategy)
                    return !Hooks::IsSkirmishStrategyServed();
                if (g_Config.aiMode != Config::AiMode::Full)
                    return true;
                return !Hooks::AreSkirmishScriptsServed();
            }

            // Strategy Simulator is running (not its build plan fallback).
            bool PlayerRules() { return g_Config.aiMode == Config::AiMode::Strategy && !UsePlan(); }

            // A free-for-all second AI keeps its plan in full mode too:
            // CR's aiCore does not take that team (SkirmishPolicy::Ai2UsesPlan).
            bool UsePlan2() { return SkirmishPolicy::Ai2UsesPlan(UsePlan(), g_Config.ai2); }

            // AiPlan "auto" (or the old default inst01.aip, which builds CCA
            // units only): the AI Recycler's faction plan, skirm_<xx>.aip,
            // when this DLL serves them; inst01.aip otherwise. Any other
            // value is the player's own plan.
            const char* ResolvedPlanFor(const char* recycler, char (&plan)[16])
            {
                const char* configured = g_Config.aiPlan;
                if (configured[0] && _stricmp(configured, "auto") != 0 && _stricmp(configured, "inst01.aip") != 0)
                    return configured;
                const char a = static_cast<char>(std::tolower(static_cast<unsigned char>(recycler[0])));
                const char b = static_cast<char>(std::tolower(static_cast<unsigned char>(recycler[1])));
                const bool known = b == 'v' && (a == 'a' || a == 's' || a == 'c' || a == 'b');
                if (!known || !Hooks::AreSkirmishAipsServed())
                    return "inst01.aip";
                sprintf_s(plan, "skirm_%c%c.aip", a, b);
                return plan;
            }

            const char* ResolvedPlan()
            {
                static char plan[16];
                return ResolvedPlanFor(g_Config.aiRecycler, plan);
            }

            // The second AI's own faction plan (an explicit AiPlan applies to both).
            const char* ResolvedPlan2()
            {
                static char plan[16];
                return ResolvedPlanFor(g_Config.ai2Recycler, plan);
            }

            // The [Skirmish] AiMode value.
            const char* AiModeKey()
            {
                switch (g_Config.aiMode)
                {
                case Config::AiMode::Aip: return "aip";
                case Config::AiMode::Full: return "full";
                case Config::AiMode::Strategy: return "strategy";
                default: return "units";
                }
            }

            const char* AiModeName()
            {
                switch (g_Config.aiMode)
                {
                case Config::AiMode::Aip: return "aip";
                case Config::AiMode::Full: return UsePlan() ? "full (no CR: plan kept)" : "full";
                case Config::AiMode::Strategy: return UsePlan() ? "strategy (CR missing or too old: plan kept)" : "strategy";
                default: return "units";
                }
            }

            // ---- object reads -------------------------------------------------

            struct ObjectView
            {
                void* object = nullptr;
                int team = 0;
                uint32_t sig = 0;
                char odf[kOdfNameMax + 1] = {};
                double posit[3] = {};
            };

            bool ReadObject(void* object, ObjectView& view)
            {
                view = {};
                __try
                {
                    const auto* p = static_cast<const uint8_t*>(object);
                    const auto* cls = *reinterpret_cast<const uint8_t* const*>(p + kObjClass);
                    const auto* obj76 = *reinterpret_cast<const uint8_t* const*>(p + kObjObj76);
                    if (!cls || !obj76)
                        return false;
                    view.object = object;
                    std::memcpy(&view.team, p + kObjTeam, sizeof(view.team));
                    std::memcpy(&view.sig, cls + kClassSig, sizeof(view.sig));
                    std::memcpy(view.odf, cls + kClassOdfName, kOdfNameMax);
                    view.odf[kOdfNameMax] = '\0';
                    std::memcpy(view.posit, obj76 + kObj76Matrix + kMatrixPosit, sizeof(view.posit));
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            bool ReadMatrix(void* object, uint8_t (&matrix)[kMatrixBytes])
            {
                __try
                {
                    const auto* obj76 = *reinterpret_cast<const uint8_t* const*>(
                        static_cast<const uint8_t*>(object) + kObjObj76);
                    if (!obj76)
                        return false;
                    std::memcpy(matrix, obj76 + kObj76Matrix, kMatrixBytes);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            template <typename Fn>
            size_t ForEachObject(Fn&& fn)
            {
                constexpr size_t kMax = 4096;
                static void* s_Objects[kMax];
                size_t count = 0;
                __try
                {
                    const uint8_t* vec = *reinterpret_cast<uint8_t* const*>(g_ObjectList);
                    if (!vec)
                        return 0;
                    void* const* first = *reinterpret_cast<void* const* const*>(vec);
                    void* const* last = *reinterpret_cast<void* const* const*>(vec + 4);
                    if (!first || last < first || static_cast<size_t>(last - first) > kMax)
                        return 0;
                    for (void* const* it = first; it != last; ++it)
                        if (*it)
                            s_Objects[count++] = *it;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return 0;
                }
                for (size_t i = 0; i < count; ++i)
                {
                    ObjectView view;
                    if (ReadObject(s_Objects[i], view))
                        fn(view);
                }
                return count;
            }

            bool OdfIs(const char* odf, const char* name) { return _stricmp(odf, name) == 0; }

            // Recycler or Factory, by class (any ODF name, modded ones too).
            bool IsProducer(const ObjectView& v)
            {
                return v.sig == kSigRecycler || v.sig == kSigFactory;
            }

            double DistanceSq(const double (&a)[3], const double (&b)[3])
            {
                const double dx = a[0] - b[0], dz = a[2] - b[2];
                return dx * dx + dz * dz;
            }

            // ---- engine calls (SEH: a fault is logged, never propagated) ------

            void* SafeBuild(const char* odf, int team, uint8_t (&matrix)[kMatrixBytes])
            {
                __try
                {
                    void* cls = g_FindClass(odf);
                    if (!cls)
                        return nullptr;
                    void* obj = g_Build(cls, matrix, team, 0, -1, nullptr);
                    if (!obj)
                        return nullptr;
                    // As BuildObject and Dispenser do: hand it to the mission.
                    if (void* mission = g_GetMission())
                    {
                        const auto add = reinterpret_cast<FnAiMissionAdd>(
                            (*reinterpret_cast<void* const* const*>(mission))[7]);
                        add(mission, obj);
                    }
                    return obj;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return nullptr;
                }
            }

            bool IsUserObject(const void* object)
            {
                const uintptr_t slot = EngineGlobals::UserObjectSlot();
                if (!slot || !object)
                    return false;
                __try
                {
                    return *reinterpret_cast<void* const*>(slot) == object;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            bool IsSinglePlayerNow();

            // The user object, or null; alive = it still has its process
            // (the offline loss test in 0x0045BF90 reads the same field).
            void* ReadUser(bool& alive)
            {
                alive = false;
                const uintptr_t slot = EngineGlobals::UserObjectSlot();
                if (!slot)
                    return nullptr;
                __try
                {
                    void* user = *reinterpret_cast<void* const*>(slot);
                    if (user)
                        alive = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(user) + kObjProcess) != nullptr;
                    return user;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return nullptr;
                }
            }

            // While the user drives a craft, remember the pilot class that craft
            // carries (as stock Respawn builds Net::odfName's class +0xD4), so a
            // modded faction respawns its own pilot.
            void NotePilotClass(void* user)
            {
                __try
                {
                    const auto* cls = *reinterpret_cast<const uint8_t* const*>(static_cast<const uint8_t*>(user) + kObjClass);
                    if (!cls || *reinterpret_cast<const uint32_t*>(cls + kClassSig) == kSigPerson)
                        return;
                    void* pilot = *reinterpret_cast<void* const*>(cls + kClassPilotClass);
                    if (pilot && *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(pilot) + kClassSig) == kSigPerson)
                        g_PilotClass = pilot;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }

            const char* FactionPilotOdf()
            {
                switch (std::tolower(static_cast<unsigned char>(g_Config.playerRecycler[0])))
                {
                case 's': return "ssuser";
                case 'c': return "csuser";
                case 'b': return "bsuser";
                default: return "asuser";
                }
            }

            // Stock Respawn's tail (0x0056F2E5-0x0056F2FE): push 1, ecx = the
            // object's +0x18 interface, call its vtable +0x2C, push the result,
            // call Set_View 0x0061D120, then one add esp, 8 for both pushes.
            void __declspec(noinline) SetCockpitView(void* iface)
            {
                void* setView = g_SetView;
                __asm
                {
                    push 1
                    mov ecx, iface
                    mov eax, [ecx]
                    call dword ptr [eax + 0x2C]
                    push eax
                    call setView
                    add esp, 8
                }
            }

            // Builds the pilot at the player's spawn (stock: start location,
            // +/-20 m in x and z, +50 m up), makes it the user, and restores the
            // camera and inputs as stock Respawn does. No net id (FUN_004b8460).
            bool SafeRespawnPilot(void* pilotClass, uint8_t (&matrix)[kMatrixBytes])
            {
                __try
                {
                    void* obj = g_Build(pilotClass, matrix, kPlayerTeam, 0, -1, nullptr);
                    if (!obj)
                        return false;
                    if (void* mission = g_GetMission())
                    {
                        const auto add = reinterpret_cast<FnAiMissionAdd>(
                            (*reinterpret_cast<void* const* const*>(mission))[7]);
                        add(mission, obj);
                    }
                    const auto setAsUser = reinterpret_cast<FnSetAsUser>((*reinterpret_cast<void* const* const*>(obj))[3]);
                    setAsUser(obj);
                    void* iface = static_cast<uint8_t*>(obj) + 0x18;
                    const auto setTeam = reinterpret_cast<FnSetTeamIface>((*reinterpret_cast<void* const* const*>(iface))[2]);
                    setTeam(iface, kPlayerTeam);
                    for (int i = 0; i < 16 && g_CameraPop(); ++i)
                    {
                    }
                    g_EnableInputs();
                    SetCockpitView(iface);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            // Where the pilot comes back: the player's spawn point, or for a
            // loaded save (no spawn recorded) a player Recycler/Factory.
            bool RespawnOrigin(double (&posit)[3])
            {
                if (g_HasPlayerSpawn)
                {
                    std::memcpy(posit, g_PlayerSpawn, sizeof(posit));
                    return true;
                }
                bool found = false;
                ForEachObject([&](const ObjectView& v) {
                    if (!found && v.team == kPlayerTeam && IsProducer(v))
                    {
                        std::memcpy(posit, v.posit, sizeof(posit));
                        found = true;
                    }
                });
                return found;
            }

            void Respawn()
            {
                void* cls = g_PilotClass;
                const char* source = "craft's pilot";
                if (!cls)
                {
                    __try { cls = g_FindClass(FactionPilotOdf()); }
                    __except (EXCEPTION_EXECUTE_HANDLER) { cls = nullptr; }
                    source = FactionPilotOdf();
                }
                double posit[3];
                if (!cls || !RespawnOrigin(posit))
                {
                    ++g_RespawnFailures;
                    LogShimA(LogLevel::Warn, kComponent, "respawn: %s", cls ? "no spawn point or producer to respawn at" : "no pilot class");
                    return;
                }
                const ULONGLONG r = GetTickCount64();
                posit[0] += static_cast<double>(static_cast<int>(r % 41) - 20);
                posit[2] += static_cast<double>(static_cast<int>((r / 41) % 41) - 20);
                posit[1] += 50.0;
                // Orientation from the spawn point (as stock copies a template
                // matrix); identity rows if it cannot be read.
                uint8_t matrix[kMatrixBytes] = {};
                if (g_HasPlayerSpawn && g_HasSpawnMatrix)
                    std::memcpy(matrix, g_PlayerSpawnMatrix, sizeof(matrix));
                else
                {
                    const float identity[9] = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f };
                    std::memset(matrix, 0, sizeof(matrix));
                    std::memcpy(matrix, identity, sizeof(identity));
                }
                std::memcpy(matrix + kMatrixPosit, posit, sizeof(posit));
                const bool ok = SafeRespawnPilot(cls, matrix);
                if (ok)
                {
                    ++g_Respawns;
                    g_RespawnFailures = 0;
                }
                else
                    ++g_RespawnFailures;
                LogShimA(LogLevel::Info, kComponent, "respawn %u: pilot (%s) at %.0f, %.0f, %.0f %s", g_Respawns, source,
                         posit[0], posit[1], posit[2], ok ? "ok" : "FAILED");
            }

            bool SafeSetPilot(int team, int count)
            {
                __try { g_SetPilot(team, count); return true; }
                __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
            }

            bool SafeAddPilot(int team, int count)
            {
                if (!g_AddPilot)
                    return false;
                __try { g_AddPilot(team, count); return true; }
                __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
            }

            // BeginBuild refuses a unit whose pilot cost exceeds the team's
            // pilots (RE note 0b Q4); the stock networked Init gives pilots too.
            bool SafePilotsBoth();

            bool SafeSetScrap(int team, int amount)
            {
                __try { g_SetScrap(team, amount); return true; }
                __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
            }

            bool SafeSetAip(const char* plan, int team)
            {
                __try { g_SetAip(plan, team); return true; }
                __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
            }

            float SafeGameTime()
            {
                if (!g_GetGameTime)
                    return 0.0f;
                __try { return g_GetGameTime(); }
                __except (EXCEPTION_EXECUTE_HANDLER) { return 0.0f; }
            }

            // End time is absolute mission time, as stock passes GetTime() + 5.
            bool SafeEnd(bool won, float endTime, const char* des)
            {
                __try
                {
                    void* mission = g_GetMission();
                    if (!mission)
                        return false;
                    (won ? g_Succeed : g_Fail)(mission, endTime, des);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            // ---- state machine --------------------------------------------------

            // Set only by the Skirmish screen (main thread), read on load/tick.
            char g_LaunchedMap[16] = {};
            // "<stem>.lua" must fit a 16-byte VFS record name with its NUL.
            constexpr size_t kMaxLaunchedStem = 11;
            // The latched map was mounted for a load; the next main menu
            // clears the latch (a later Load Game must not inherit it).
            bool g_LaunchedMapUsed = false;
            // Set by the loader just before it reads the mission's file.
            SkirmishPolicy::MissionSource g_MissionSource = SkirmishPolicy::MissionSource::Unknown;

            // Workshop strategy map mount (MountLaunchedMap).
            using FnBuildSingleIa = void(__thiscall*)(void* workshop, void* item);
            FnBuildSingleIa g_BuildSingleIa = nullptr;
            uint32_t g_MountSkipFlag = 0;

            bool BindMountRows()
            {
                if (!g_BuildSingleIa || !g_MountSkipFlag)
                {
                    g_BuildSingleIa = reinterpret_cast<FnBuildSingleIa>(
                        static_cast<uintptr_t>(HookEngine::EngineAddress("BuildSingleIAResource")));
                    g_MountSkipFlag = HookEngine::EngineAddress("WorkshopMountSkipFlag");
                }
                return g_BuildSingleIa && g_MountSkipFlag;
            }

            // Stock mounts a single-player mission's content in the mission
            // mount 0x0076E6C0: a stock campaign mission gets the main set
            // (BZ_ASSETS and the enabled mods, setter 0x0076A030), an Instant
            // Action item its own folder. A stock strategy map is neither
            // (stock never loads one offline), so no setter runs and the
            // mission keeps the Instant Action screen's set: every map pack in
            // addon\, mods\ and the Workshop (live 2026-12-09: Resurgence's
            // HUD in a multst01 skirmish). Mount the main set, as stock does
            // for its own campaign missions.
            using FnMountSetter = void(__thiscall*)(void* workshop);
            FnMountSetter g_MainMountSetter = nullptr;

            bool SafeMountMain(void* workshop)
            {
                __try { g_MainMountSetter(workshop); return true; }
                __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
            }

            void MountStockStrategyMap(void* workshop, const char* stem)
            {
                if (!g_MainMountSetter)
                    g_MainMountSetter = reinterpret_cast<FnMountSetter>(
                        static_cast<uintptr_t>(HookEngine::EngineAddress("UiPerfBuildMainResources")));
                if (!g_MainMountSetter || !BindMountRows())
                {
                    LogShimA(LogLevel::Warn, kComponent, "map %s: main content set not mounted (rows unbound)", stem);
                    return;
                }
                if (*reinterpret_cast<const volatile int*>(g_MountSkipFlag) != 0)
                {
                    LogShimA(LogLevel::Warn, kComponent, "map %s: main content set not mounted: engine mount skip flag set", stem);
                    return;
                }
                const bool ok = SafeMountMain(workshop);
                LogShimA(ok ? LogLevel::Info : LogLevel::Warn, kComponent, "map %s: stock map, main content set mounted (%s)", stem,
                         ok ? "ok" : "FAILED");
            }

            // Live-test aid: OPENSHIM_SKIRMISH_TEST_MAP=<stem> stands in for a
            // Skirmish-screen launch of that map (the harness cannot click LAUNCH).
            const char* TestMap()
            {
                static char s_Map[16] = {};
                static bool s_Read = false;
                if (!s_Read)
                {
                    s_Read = true;
                    char v[32] = {};
                    const DWORD n = GetEnvironmentVariableA("OPENSHIM_SKIRMISH_TEST_MAP", v, sizeof(v));
                    if (n > 0 && n <= kMaxLaunchedStem)
                        for (DWORD i = 0; i < n; ++i)
                            s_Map[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(v[i])));
                }
                return s_Map;
            }

            const char* CurrentLaunchedMap()
            {
                return g_LaunchedMap[0] ? g_LaunchedMap : TestMap();
            }

            bool ReadQueuedName(char (&name)[17])
            {
                std::memset(name, 0, sizeof(name));
                __try { std::memcpy(name, reinterpret_cast<const void*>(g_QueuedName), 16); }
                __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
                return true;
            }

            // The queued load is "<latched stem>.bzn".
            bool QueuedIsLaunchedMap()
            {
                char name[17];
                if (!ReadQueuedName(name))
                    return false;
                const char* launched = CurrentLaunchedMap();
                if (!launched[0])
                    return false;
                const size_t n = std::strlen(launched);
                return _strnicmp(name, launched, n) == 0 && _stricmp(name + n, ".bzn") == 0;
            }

            bool IsStrategyMap()
            {
                char name[17];
                if (!ReadQueuedName(name))
                    return false;
                if (_strnicmp(name, "multst", 6) == 0)
                    return true;
                return QueuedIsLaunchedMap();
            }

            // Offline only, failing closed. The network-game byte is set by the
            // lobby before the mission is constructed and cleared when the
            // game ends (the authority the pause probe uses since #1204); live,
            // it alone flagged a hosted multst01 at AI init. The network
            // session object must also be null (stock MultSTMission::Init
            // skips its own setup without it). The local net id is not used:
            // it stays non-zero after any network game, so later offline loads
            // would read as network. Returns 0 when offline, else a mask of the
            // signals that say "network": 2 net-game byte, 4 session,
            // 8 unreadable.
            uintptr_t g_IsNetGameFlag = 0;
            uintptr_t g_NetSession = 0;
            unsigned NetworkSignals()
            {
                unsigned mask = 0;
                if (!g_IsNetGameFlag || !g_NetSession)
                    return 8u;
                uint8_t net = 1;
                uint32_t session = 1;
                __try
                {
                    net = *reinterpret_cast<const volatile uint8_t*>(g_IsNetGameFlag);
                    session = *reinterpret_cast<const volatile uint32_t*>(g_NetSession);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return mask | 8u;
                }
                if (net != 0)
                    mask |= 2u;
                if (session != 0)
                    mask |= 4u;
                return mask;
            }

            bool IsSinglePlayerNow()
            {
                return NetworkSignals() == 0;
            }

            // Bumped by every AiMission construction (AiInitTailHook), so a
            // new mission resets the state even when it lands at the address
            // of the last one.
            uint32_t g_MissionGen = 0;
            uint32_t g_SeenGen = 0;

            bool SafeFloor(double x, double y, double z, double& height, double& normalY, int& floorObject)
            {
                if (!g_FloorQuery)
                    return false;
                float floorY = 0.0f;
                FloorNormal n{ 0.0f, 1.0f, 0.0f };
                floorObject = 0;
                __try
                {
                    g_FloorQuery(0, x, y, z, &floorY, &n, &floorObject);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
                if (!std::isfinite(floorY) || std::fabs(floorY) >= 1.0e6f || !std::isfinite(n.y))
                    return false;
                height = floorY;
                normalY = n.y;
                return true;
            }

            double g_PickedDx = 20.0;
            double g_PickedDz = 20.0;

            // Sets g_PickedDx/Dz to the first offset (stock +20/+20 first)
            // whose floor is open ground (no object floor), within 4 m of the
            // spawn's and no steeper than about 20 degrees (normal y >= 0.94);
            // ground gets its height (0 when unknown). Unbound or no fit: the
            // stock offset.
            void PickRecyclerOffset(double x, double y, double z, double& ground, const char* odf)
            {
                static const double kOffsets[][2] = {
                    { 20.0, 20.0 }, { -20.0, -20.0 }, { 20.0, -20.0 }, { -20.0, 20.0 },
                    { 28.0, 0.0 }, { -28.0, 0.0 }, { 0.0, 28.0 }, { 0.0, -28.0 },
                };
                constexpr double kProbeUp = 200.0;  // start above any hill lip
                g_PickedDx = 20.0;
                g_PickedDz = 20.0;
                ground = 0.0;
                double base = 0.0, ny = 1.0;
                int object = 0;
                if (!SafeFloor(x, y + kProbeUp, z, base, ny, object))
                {
                    LogShimA(LogLevel::Info, kComponent, "%s: floor query %s; stock offset", odf,
                             g_FloorQuery ? "failed at the spawn" : "unbound");
                    return;
                }
                for (size_t i = 0; i < sizeof(kOffsets) / sizeof(kOffsets[0]); ++i)
                {
                    double h = 0.0;
                    if (!SafeFloor(x + kOffsets[i][0], y + kProbeUp, z + kOffsets[i][1], h, ny, object))
                        continue;
                    if (object != 0 || std::fabs(h - base) > 4.0 || ny < 0.94)
                        continue;
                    g_PickedDx = kOffsets[i][0];
                    g_PickedDz = kOffsets[i][1];
                    ground = h;
                    LogShimA(LogLevel::Info, kComponent, "%s: offset %+.0f/%+.0f%s (floor %.1f m, spawn %.1f m, normal y %.2f)",
                             odf, g_PickedDx, g_PickedDz, i ? " (stock spot rough)" : " (stock)", h, base, ny);
                    return;
                }
                LogShimA(LogLevel::Info, kComponent, "%s: no flat open spot near the spawn; stock offset", odf);
            }

            // Stock Ally (0x005C9470, what Lua Ally calls) sets both teams' ally
            // masks, which unit AI targeting and the HUD colours read, and one
            // direction of the radar relation table: called both ways. After
            // the mission file has loaded (its dwAllies would overwrite it).
            bool SafeAlly(int a, int b)
            {
                if (!g_Ally)
                    return false;
                __try
                {
                    g_Ally(a, b);
                    g_Ally(b, a);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            // Teams start as enemies: free-for-all allies nobody.
            bool ApplyAlliances()
            {
                SkirmishPolicy::AllyPair pairs[1];
                const size_t n = SkirmishPolicy::AlliancePairs(g_Config.ai2, g_Config.aiTeam, g_Config.ai2Team, pairs);
                for (size_t i = 0; i < n; ++i)
                    if (!SafeAlly(pairs[i].a, pairs[i].b))
                        return false;
                return true;
            }

            // How far from its spawn point an AI Recycler may start, beside a
            // geyser (Spawn). Stock strategy spawns are 100-500 m from one.
            constexpr double kAiGeyserStartMaxM = 800.0;

            // The user pilot a craft carries is the one with the sniper rifle
            // (class +0xD4, *suser); mission AddObject gives a craft that is not
            // the user yet the ordinary *spilo (class +0xD0), handgun only. Stock
            // MultSTMission::Init sets the user pilot on the player's craft when
            // the class has a pilot cost; do the same.
            bool GiveUserPilot(void* craft)
            {
                __try
                {
                    auto* obj = static_cast<uint8_t*>(craft);
                    const auto* cls = *reinterpret_cast<const uint8_t* const*>(obj + kObjClass);
                    if (!cls || *reinterpret_cast<const int*>(cls + kClassPilotCost) <= 0)
                        return false;
                    void* pilot = *reinterpret_cast<void* const*>(cls + kClassPilotClass);
                    if (!pilot || *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(pilot) + kClassSig) != kSigPerson)
                        return false;
                    *reinterpret_cast<void**>(obj + kObjCurPilot) = pilot;
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            // The player's starting craft ([Skirmish] PlayerShip, or the map's own
            // class): build it at the player's spawn point, as stock multiplayer
            // does, make it the user craft, then remove the map's placeholder
            // through the same RemoveObject stock Lua uses. The placeholder can
            // stand kilometres from every spawn point (multst31: 3 km).
            // Returns a short result for the spawn log.
            const char* PlacePlayerShip(const ObjectView& player, void* spawnPoint)
            {
                if (!g_SetAsUser || !g_RemoveObject || !g_GetHandle)
                    return "NOT bound";
                // Replace only the craft the player is in: the first team-1 object
                // can be a turret or scav on some maps.
                if (!IsUserObject(player.object))
                    return "skipped (not the user craft)";
                uint8_t matrix[kMatrixBytes] = {};
                if (!ReadMatrix(spawnPoint, matrix))
                    return "no matrix";
                // 2 m above the ground, as stock places the Recycler.
                double posit[3];
                std::memcpy(posit, matrix + kMatrixPosit, sizeof(posit));
                double ground = 0.0, normalY = 1.0;
                int floorObject = 0;
                if (SafeFloor(posit[0], posit[1] + 200.0, posit[2], ground, normalY, floorObject) && ground + 2.0 > posit[1])
                    posit[1] = ground + 2.0;
                std::memcpy(matrix + kMatrixPosit, posit, sizeof(posit));

                const char* result = "placed";
                void* ship = SafeBuild(g_Config.playerShip[0] ? g_Config.playerShip : player.odf, kPlayerTeam, matrix);
                if (!ship && g_Config.playerShip[0])
                {
                    result = "chosen ship FAILED (class not found?), map craft placed";
                    ship = SafeBuild(player.odf, kPlayerTeam, matrix);
                }
                if (!ship)
                    return "build FAILED";
                __try
                {
                    // Through the vtable, as in SafeRespawnPilot: craft classes
                    // override the base function the row points at.
                    const auto setAsUser = reinterpret_cast<FnSetAsUser>((*reinterpret_cast<void* const* const*>(ship))[3]);
                    setAsUser(ship);
                    const uint32_t old = g_GetHandle(player.object);
                    if (old)
                        g_RemoveObject(old);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return "swap FAULTED";
                }
                return result;
            }

            bool Spawn()
            {
                // A loaded save keeps what it has: no spawn, no scrap/pilot
                // reset, no second objective. A save whose AI already lost
                // every producer then ends through the kNeverSeenMs rule.
                bool aiHasProducer = false, ai2HasProducer = false;
                ForEachObject([&](const ObjectView& v) {
                    if (v.team == g_Config.aiTeam && IsProducer(v))
                        aiHasProducer = true;
                    else if (Ai2On() && v.team == g_Config.ai2Team && IsProducer(v))
                        ai2HasProducer = true;
                });
                const float gameTime = SafeGameTime();
                if (SkirmishPolicy::IsLoadedGame(aiHasProducer, g_MissionSource, gameTime))
                {
                    g_SpawnMs = GetTickCount64();
                    g_AiDeployHandled = true;
                    // The save holds the alliances (per-team dwAllies).
                    g_Ai2Active = ai2HasProducer;
                    g_Ai2DeployHandled = true;
                    g_ObjectiveDone = true;
                    g_Bonus.StartLoaded();
                    g_Bonus2.StartLoaded();
                    g_Phase = Phase::Spawned;
                    LogShimA(LogLevel::Info, kComponent, "loaded game (team %d producer %s, mission time %.0f s): no spawn",
                             g_Config.aiTeam, aiHasProducer ? "present" : "none", gameTime);
                    return true;
                }

                // The player's craft: the object the user is in, else the first
                // team-1 object that is not a spawn point. Spawn points are
                // pspwn_1 objects (RE note Q3).
                ObjectView player;
                ObjectView spawns[16];
                size_t spawnCount = 0;
                ForEachObject([&](const ObjectView& v) {
                    if (OdfIs(v.odf, "pspwn_1"))
                    {
                        if (spawnCount < 16)
                            spawns[spawnCount++] = v;
                    }
                    else if (v.team == kPlayerTeam && !player.object)
                    {
                        player = v;
                    }
                });
                bool userAlive = false;
                ObjectView userView;
                if (void* user = ReadUser(userAlive); user && ReadObject(user, userView) && userView.team == kPlayerTeam)
                    player = userView;
                if (!player.object)
                    return false;  // not built yet; try next tick
                if (spawnCount < 2)
                {
                    LogShimA(LogLevel::Warn, kComponent, "map has %u spawn point(s); skirmish needs 2. Off for this mission.",
                             static_cast<unsigned>(spawnCount));
                    g_Phase = Phase::Off;
                    return false;
                }

                size_t ownIdx = 0, farIdx = 0;
                for (size_t i = 1; i < spawnCount; ++i)
                {
                    if (DistanceSq(spawns[i].posit, player.posit) < DistanceSq(spawns[ownIdx].posit, player.posit))
                        ownIdx = i;
                }
                if (farIdx == ownIdx)
                    farIdx = (ownIdx + 1) % spawnCount;
                for (size_t i = 0; i < spawnCount; ++i)
                {
                    if (i != ownIdx && DistanceSq(spawns[i].posit, spawns[ownIdx].posit) > DistanceSq(spawns[farIdx].posit, spawns[ownIdx].posit))
                        farIdx = i;
                }
                // Variety on maps with 3+ spawns: any spawn at least 80% as far
                // as the farthest (squared: 0.64) can be the AI's.
                {
                    const double farSq = DistanceSq(spawns[farIdx].posit, spawns[ownIdx].posit);
                    size_t candidates[16];
                    size_t candidateCount = 0;
                    for (size_t i = 0; i < spawnCount; ++i)
                        if (i != ownIdx && DistanceSq(spawns[i].posit, spawns[ownIdx].posit) >= 0.64 * farSq)
                            candidates[candidateCount++] = i;
                    if (candidateCount > 1)
                        farIdx = candidates[static_cast<size_t>(GetTickCount64() / 7) % candidateCount];
                }

                // Second AI: an ally starts at the free spawn nearest the
                // player, a second enemy at the one nearest the first AI, a
                // free-for-all AI at the one farthest from both
                // (SkirmishPolicy::PickAi2Spawn). Needs a third spawn point.
                size_t ai2Idx = spawnCount;
                if (Ai2On())
                {
                    double toPlayer[16], toAi[16];
                    for (size_t i = 0; i < spawnCount; ++i)
                    {
                        toPlayer[i] = DistanceSq(spawns[i].posit, spawns[ownIdx].posit);
                        toAi[i] = DistanceSq(spawns[i].posit, spawns[farIdx].posit);
                    }
                    ai2Idx = SkirmishPolicy::PickAi2Spawn(g_Config.ai2, toPlayer, toAi, spawnCount, ownIdx, farIdx);
                    if (ai2Idx == spawnCount)
                        LogShimA(LogLevel::Warn, kComponent, "second AI off: the map has %u spawn points, it needs 3",
                                 static_cast<unsigned>(spawnCount));
                }

                // Stock MultSTMission::Init builds the Recycler at the spawn
                // point + 20 m in x and z (RE note Q1). That spot can be a cliff
                // on a tight map: take the first offset whose ground is near
                // the spawn's and flat, else the stock one.
                const auto buildAt = [](const ObjectView& spawn, const char* odf, int team, const double* at = nullptr) {
                    uint8_t matrix[kMatrixBytes] = {};
                    if (!ReadMatrix(spawn.object, matrix))
                        return false;
                    double posit[3];
                    std::memcpy(posit, at ? static_cast<const void*>(at) : matrix + kMatrixPosit, sizeof(posit));
                    double ground = 0.0;
                    PickRecyclerOffset(posit[0], posit[1], posit[2], ground, odf);
                    posit[0] += g_PickedDx;
                    posit[2] += g_PickedDz;
                    if (ground > posit[1])
                        posit[1] = ground;
                    std::memcpy(matrix + kMatrixPosit, posit, sizeof(posit));
                    return SafeBuild(odf, team, matrix) != nullptr;
                };

                const char* ship = PlacePlayerShip(player, spawns[ownIdx].object);
                void* userCraft = ReadUser(userAlive);
                const bool userPilot = userCraft && GiveUserPilot(userCraft);
                ObjectView craft;
                if (!userCraft || !ReadObject(userCraft, craft))
                    craft = player;
                g_HasSpawnMatrix = ReadMatrix(spawns[ownIdx].object, g_PlayerSpawnMatrix);
                std::memcpy(g_PlayerSpawn, spawns[ownIdx].posit, sizeof(g_PlayerSpawn));
                g_HasPlayerSpawn = true;
                LogShimA(LogLevel::Info, kComponent, "player spawn point at %.0f, %.0f, %.0f; map craft was at %.0f, %.0f, %.0f, player craft %s now at %.0f, %.0f, %.0f, user pilot %s",
                         g_PlayerSpawn[0], g_PlayerSpawn[1], g_PlayerSpawn[2], player.posit[0], player.posit[1], player.posit[2],
                         craft.odf, craft.posit[0], craft.posit[1], craft.posit[2], userPilot ? "set" : "NOT set");
                const bool playerOk = buildAt(spawns[ownIdx], g_Config.playerRecycler, kPlayerTeam);
                // The AI drives its Recycler to a geyser before deploying it,
                // minutes from a spawn point far from one (multst01: 451 m,
                // deployed after 2 min). Start an AI Recycler beside the geyser
                // nearest its spawn point, when that geyser is within
                // kAiGeyserStartMaxM and nearer that spawn than any other
                // team's, so it never takes a contested one.
                ObjectView geysers[64];
                size_t geyserCount = 0;
                ForEachObject([&](const ObjectView& v) {
                    if ((std::strstr(v.odf, "geiz") || std::strstr(v.odf, "geys")) && geyserCount < 64)
                        geysers[geyserCount++] = v;
                });
                const size_t used[3] = { ownIdx, farIdx, ai2Idx };
                const auto aiStart = [&](size_t idx, double (&at)[3]) -> const double* {
                    const ObjectView* best = nullptr;
                    double bestSq = kAiGeyserStartMaxM * kAiGeyserStartMaxM;
                    for (size_t g = 0; g < geyserCount; ++g)
                    {
                        const double dSq = DistanceSq(geysers[g].posit, spawns[idx].posit);
                        if (dSq >= bestSq)
                            continue;
                        bool contested = false;
                        for (size_t u : used)
                            if (u < spawnCount && u != idx && DistanceSq(geysers[g].posit, spawns[u].posit) <= dSq)
                                contested = true;
                        if (!contested)
                        {
                            best = &geysers[g];
                            bestSq = dSq;
                        }
                    }
                    if (!best)
                        return nullptr;
                    std::memcpy(at, best->posit, 3 * sizeof(double));
                    LogShimA(LogLevel::Info, kComponent, "AI Recycler at spawn %u starts beside a geyser %.0f m away",
                             static_cast<unsigned>(idx), std::sqrt(bestSq));
                    return at;
                };
                double aiAt[3], ai2At[3];
                const bool aiOk = buildAt(spawns[farIdx], g_Config.aiRecycler, g_Config.aiTeam, aiStart(farIdx, aiAt));
                if (ai2Idx < spawnCount)
                {
                    g_Ai2Active = buildAt(spawns[ai2Idx], g_Config.ai2Recycler, g_Config.ai2Team, aiStart(ai2Idx, ai2At));
                    const bool allyOk = g_Ai2Active && ApplyAlliances();
                    const bool ai2ScrapOk = g_Ai2Active &&
                                            SafeSetScrap(g_Config.ai2Team, AiStartScrap(g_Config.ai2Difficulty)) &&
                                            SafeSetPilot(g_Config.ai2Team, kStartPilots);
                    LogShimA(LogLevel::Info, kComponent, "second AI (%s): team %d %s at spawn %u (%s), alliances %s, scrap %d (%s)",
                             Ai2Label(), g_Config.ai2Team, g_Config.ai2Recycler,
                             static_cast<unsigned>(ai2Idx), g_Ai2Active ? "ok" : "FAILED", allyOk ? "set" : "NOT set",
                             AiStartScrap(g_Config.ai2Difficulty), ai2ScrapOk ? "ok" : "FAILED");
                }
                // After the Recyclers: scrap is clamped to the team's max
                // scrap, which the Recycler's scrapHold raises (RE note 0b Q4).
                const bool scrapOk = SafeSetScrap(kPlayerTeam, g_Config.startScrap) &&
                                     SafeSetScrap(g_Config.aiTeam, AiStartScrap(g_Config.aiDifficulty)) &&
                                     SafePilotsBoth();
                LogShimA(LogLevel::Info, kComponent,
                         "spawned: player ship %s (%s), player %s at spawn %u (%s), team %d %s at spawn %u (%s), scrap %d (%s), "
                         "%u spawn points",
                         g_Config.playerShip[0] ? g_Config.playerShip : player.odf, ship, g_Config.playerRecycler, static_cast<unsigned>(ownIdx), playerOk ? "ok" : "FAILED",
                         g_Config.aiTeam, g_Config.aiRecycler, static_cast<unsigned>(farIdx), aiOk ? "ok" : "FAILED",
                         g_Config.startScrap, scrapOk ? "ok" : "FAILED", static_cast<unsigned>(spawnCount));
                g_Phase = Phase::Spawned;
                g_SpawnMs = GetTickCount64();
                return true;
            }

            bool ReadDeployState(void* object, int& state);

            bool AiProducerDeployed(int team)
            {
                bool deployed = false;
                ForEachObject([&](const ObjectView& v) {
                    if (deployed || v.team != team || !IsProducer(v))
                        return;
                    int state = 0;
                    if (ReadDeployState(v.object, state) && state == 2)
                        deployed = true;
                });
                return deployed;
            }

            bool ReadDeployState(void* object, int& state)
            {
                __try
                {
                    std::memcpy(&state, static_cast<const uint8_t*>(object) + kObjDeployState, sizeof(state));
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            void ReadAiTeamSlot(uint32_t& direct, uint32_t& viaPointer)
            {
                __try
                {
                    direct = *reinterpret_cast<const uint32_t*>(g_AiTeamTable + g_Config.aiTeam * 4);
                    const uint32_t base = *reinterpret_cast<const uint32_t*>(g_AiTeamTable);
                    if (base)
                        viaPointer = *reinterpret_cast<const uint32_t*>(base + g_Config.aiTeam * 4);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }

            // ---- scrap scouting (SkirmishPolicy::ScrapScout) --------------------

            bool ReadTeamScrap(int team, int& scrap, int& cap)
            {
                __try
                {
                    const uintptr_t obj = reinterpret_cast<const uintptr_t*>(g_TeamPointers)[team];
                    if (!obj)
                        return false;
                    scrap = static_cast<int>(*reinterpret_cast<const uint32_t*>(obj + kTeamCurScrap) ^ kTeamCurScrapXor);
                    cap = *reinterpret_cast<const int*>(obj + kTeamMaxScrap);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            // -1 (the game's setting) becomes the player's difficulty.
            int ResolvedDifficulty(int difficulty)
            {
                if (difficulty >= 0 || !g_GameDifficulty)
                    return difficulty;
                __try { return *reinterpret_cast<const volatile uint8_t*>(g_GameDifficulty); }
                __except (EXCEPTION_EXECUTE_HANDLER) { return difficulty; }
            }

            // The plan AI's bonus when CR's aiCore is not there to pay it.
            void PayBonus(int team, int difficulty, bool usesPlan, bool secondAi, SkirmishPolicy::BonusTimer& timer)
            {
                // Strategy Simulator promises no free scrap, to any side.
                if (!usesPlan || PlayerRules() || !g_TeamPointers || !g_GetGameTime ||
                    SkirmishPolicy::AiCoreRunsTeam(Hooks::AreSkirmishScriptsServed(),
                                                   g_Config.aiMode == Config::AiMode::Aip, secondAi, g_Config.ai2))
                    return;
                const SkirmishPolicy::Bonus bonus = SkirmishPolicy::BonusFor(ResolvedDifficulty(difficulty));
                if (bonus.scrap <= 0 || !timer.Tick(SafeGameTime(), bonus.interval))
                    return;
                int scrap = 0, cap = 0;
                if (!ReadTeamScrap(team, scrap, cap))
                    return;
                const bool ok = SafeSetScrap(team, (std::max)(scrap, (std::min)(scrap + bonus.scrap, cap))) && SafeAddPilot(team, bonus.pilots);
                LogShimA(LogLevel::Info, kComponent, "team %d bonus: %d scrap (had %d of %d), %d pilots (%s)", team, bonus.scrap,
                         scrap, cap, bonus.pilots, ok ? "ok" : "faulted");
            }

            bool ReadSeenMask(void* object, uint32_t& mask)
            {
                __try
                {
                    mask = *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(object) + kObjSeenMask);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            bool MarkSeen(void* object, uint32_t teamBit)
            {
                __try
                {
                    *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(object) + kObjSeenMask) |= teamBit;
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            void ScoutScrap(int team, SkirmishPolicy::ScrapScout& scout)
            {
                if (!g_TeamPointers || !g_GetGameTime)
                    return;
                int scrap = 0, cap = 0;
                if (!ReadTeamScrap(team, scrap, cap))
                    return;
                scout.BeginPass(SafeGameTime(), scrap >= cap);
                ObjectView parked;
                ForEachObject([&](const ObjectView& v) {
                    if (v.team == team && v.sig == kSigScavenger &&
                        scout.Observe(reinterpret_cast<uintptr_t>(v.object), v.posit[0], v.posit[2]) && !parked.object)
                        parked = v;
                });
                scout.EndPass();
                if (!scout.ShouldReveal(parked.object != nullptr))
                    return;

                const uint32_t teamBit = 1u << team;
                SkirmishPolicy::NearestScrap nearest;
                unsigned unseen = 0;
                ForEachObject([&](const ObjectView& v) {
                    uint32_t mask = 0;
                    if (v.sig != kSigScrap || !ReadSeenMask(v.object, mask) || (mask & teamBit))
                        return;
                    ++unseen;
                    const double dx = v.posit[0] - parked.posit[0], dz = v.posit[2] - parked.posit[2];
                    nearest.Offer(v.object, dx * dx + dz * dz);
                });
                scout.Revealed();
                unsigned shown = 0;
                for (size_t i = 0; i < nearest.Count(); ++i)
                    if (MarkSeen(nearest.Object(i), teamBit))
                        ++shown;
                if (shown)
                    LogShimA(LogLevel::Info, kComponent,
                             "team %d scavenger parked with scrap %d of %d: showed it %u of %u unseen scrap, %.0f to %.0f m away",
                             team, scrap, cap, shown, unseen, std::sqrt(nearest.DistSq(0)),
                             std::sqrt(nearest.DistSq(nearest.Count() - 1)));
            }

            // Every 30 s: what each side has, so a log shows whether the AI
            // plan is building (cockpit frames cannot).
            void LogStatus(ULONGLONG now)
            {
                static ULONGLONG s_Last = 0;
                if (now - s_Last < 30000)
                    return;
                s_Last = now;
                int playerCount = 0, aiCount = 0;
                std::string aiOdfs;
                ObjectView aiRecycler, playerRecycler;
                ObjectView geysers[64];
                size_t geyserCount = 0;
                ForEachObject([&](const ObjectView& v) {
                    if (std::strstr(v.odf, "geiz") || std::strstr(v.odf, "geys"))
                    {
                        if (geyserCount < 64)
                            geysers[geyserCount++] = v;
                    }
                    if (v.team == kPlayerTeam)
                    {
                        ++playerCount;
                        if (IsProducer(v) && !playerRecycler.object)
                            playerRecycler = v;
                    }
                    else if (v.team == g_Config.aiTeam)
                    {
                        ++aiCount;
                        if (IsProducer(v) && !aiRecycler.object)
                            aiRecycler = v;
                        if (aiOdfs.size() < 200)
                        {
                            aiOdfs += v.odf;
                            aiOdfs += ' ';
                        }
                    }
                });
                const auto deployState = [](const ObjectView& v) -> int {
                    if (!v.object)
                        return -1;
                    int state = -2;
                    __try { std::memcpy(&state, static_cast<const uint8_t*>(v.object) + kObjDeployState, sizeof(state)); }
                    __except (EXCEPTION_EXECUTE_HANDLER) { state = -3; }
                    return state;
                };
                double nearest = -1.0;
                for (size_t i = 0; aiRecycler.object && i < geyserCount; ++i)
                {
                    const double d = std::sqrt(DistanceSq(geysers[i].posit, aiRecycler.posit));
                    if (nearest < 0.0 || d < nearest)
                        nearest = d;
                }
                uint32_t direct = 0, viaPointer = 0;
                ReadAiTeamSlot(direct, viaPointer);
                LogShimA(LogLevel::Info, kComponent,
                         "status +%llus: team 1 objects %d (producer deploy %d), team %d objects %d (producer deploy %d, "
                         "nearest of %u geysers %.0f m, ai team direct 0x%08X via-pointer 0x%08X): %s",
                         (now - g_SpawnMs) / 1000, playerCount, deployState(playerRecycler), g_Config.aiTeam, aiCount,
                         deployState(aiRecycler), static_cast<unsigned>(geyserCount), nearest, direct, viaPointer,
                         aiOdfs.c_str());
            }

            // Live-test aid: OPENSHIM_SKIRMISH_TEST_KILL=player|ai damages that
            // side's producers to death, kTestKillMs after the spawn, so
            // win/loss can be checked without input. Unset: no-op.
            constexpr ULONGLONG kTestKillMs = 40000;
            int g_TestKillTeam = -1;  // -1 unread, 0 off, -2 "user" (kills the player's body)
            bool g_TestKillUser = false;
            ULONGLONG g_TestKillUserLastMs = 0;
            unsigned g_TestKillUserCount = 0;

            int TestKillTeam()
            {
                if (g_TestKillTeam < 0)
                {
                    char v[16] = {};
                    GetEnvironmentVariableA("OPENSHIM_SKIRMISH_TEST_KILL", v, sizeof(v));
                    g_TestKillUser = _stricmp(v, "user") == 0;
                    g_TestKillTeam = g_TestKillUser                 ? -2
                                   : _stricmp(v, "player") == 0 ? kPlayerTeam
                                   : _stricmp(v, "ai") == 0     ? g_Config.aiTeam
                                                                : 0;
                }
                return g_TestKillTeam;
            }

            void TestKill(void* producer)
            {
                bool ok = false;
                if (g_GetHandle && g_Damage)
                {
                    __try
                    {
                        const uint32_t handle = g_GetHandle(producer);
                        if (handle)
                        {
                            g_Damage(handle, 1.0e7f);
                            ok = true;
                        }
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        ok = false;
                    }
                }
                LogShimA(LogLevel::Info, kComponent, "test kill: team %d producer %s", TestKillTeam(),
                         ok ? "damaged to death" : "FAILED");
            }

            // Frame thread, every skirmish tick while the game is on.
            void RespawnTick(ULONGLONG now)
            {
                if (!g_RespawnBound || !g_RespawnEnabled || g_RespawnFailures >= kMaxRespawnFailures)
                    return;
                bool alive = false;
                void* user = ReadUser(alive);
                if (user && alive)
                {
                    g_RespawnDueMs = 0;
                    NotePilotClass(user);
                    // Test only: kill whatever the player is in, every 12 s from
                    // kTestKillMs after the spawn, three times.
                    if (TestKillTeam() == -2 && g_TestKillUserCount < 3 && now - g_SpawnMs >= kTestKillMs &&
                        now - g_TestKillUserLastMs >= 12000)
                    {
                        g_TestKillUserLastMs = now;
                        ++g_TestKillUserCount;
                        TestKill(user);
                    }
                    return;
                }
                if (g_PlayerProducersNow <= 0)
                    return;  // no base: CheckEnd ends the game as lost
                if (!g_RespawnDueMs)
                {
                    g_RespawnDueMs = now + kRespawnDelayMs;
                    LogShimA(LogLevel::Info, kComponent, "player died: respawn in %llu s", kRespawnDelayMs / 1000);
                    return;
                }
                if (now >= g_RespawnDueMs)
                {
                    g_RespawnDueMs = 0;
                    Respawn();
                }
            }

            // Redirect target of the IsNetGame call at 0x0045BFD1 (offline loss
            // test in the mission tick). "Network" only for an offline skirmish
            // in play whose player still has a producer; otherwise stock.
            int __cdecl LossCheckIsNetGame()
            {
                if (g_RespawnBound && g_RespawnEnabled && IsSinglePlayerNow())
                {
                    // A win already handed to the mission (SafeEnd) must not
                    // turn into a loss because the player is dead right then.
                    if (g_Phase == Phase::Ended && g_EndedWon)
                        return 1;
                    if (g_Phase == Phase::Spawned && g_PlayerProducersNow > 0 &&
                        g_RespawnFailures < kMaxRespawnFailures)
                        return 1;
                }
                return g_OrigLossIsNet();
            }

            const char* FactionName(const char* recycler)
            {
                if (std::tolower(static_cast<unsigned char>(recycler[1])) != 'v')
                    return nullptr;
                switch (std::tolower(static_cast<unsigned char>(recycler[0])))
                {
                case 'a': return "NSDF";
                case 's': return "CCA";
                case 'c': return "CRA";
                case 'b': return "Black Dogs";
                default: return nullptr;
                }
            }

            const char* AiModeLabel()
            {
                switch (g_Config.aiMode)
                {
                case Config::AiMode::Aip: return "Basic AI";
                case Config::AiMode::Full: return UsePlan() ? "Advanced AI (no Campaign Reimagined: build plan)" : "Advanced AI";
                case Config::AiMode::Strategy: return UsePlan() ? "Strategy Simulator (needs a newer Campaign Reimagined: build plan)" : "Strategy Simulator";
                default: return UsePlan() && !Hooks::AreSkirmishScriptsServed() ? "Dynamic AI (no Campaign Reimagined: build plan)"
                                                                                  : "Dynamic AI";
                }
            }

            // Rewrites skirmw.des / skirml.des in the served folder (they are
            // in the VFS index from the load's rebuild) and returns the name
            // to pass to the end call, or "" when it cannot.
            const char* DifficultyLabel(int d)
            {
                static const char* const kNames[] = { "Very Easy", "Easy", "Normal", "Hard", "Very Hard" };
                return (d >= 0 && d <= 4) ? kNames[d] : "game difficulty";
            }

            const char* WriteDebrief(bool won, float gameTime, int playerLeft, int aiLeft, int ai2Left, bool aiNeverHad,
                                     bool playerNeverHad)
            {
                const std::string dir = Hooks::SkirmishServedDirNarrow();
                if (dir.empty())
                    return "";
                const char* name = won ? "skirmw.des" : "skirml.des";
                const char* you = FactionName(g_Config.playerRecycler);
                const char* ai = FactionName(g_Config.aiRecycler);
                char text[1024];
                int n = sprintf_s(text, "%s\r\n\r\n", won ? "SKIRMISH WON" : "SKIRMISH LOST");
                if (aiNeverHad)
                    n += sprintf_s(text + n, sizeof(text) - n,
                                   "The AI never had a Recycler or Factory: it failed to spawn on this map.\r\n\r\n");
                else if (playerNeverHad)
                    n += sprintf_s(text + n, sizeof(text) - n,
                                   "You never had a Recycler or Factory: it failed to spawn on this map.\r\n\r\n");
                else
                    n += sprintf_s(text + n, sizeof(text) - n, "%s\r\n\r\n",
                                   won ? "Every enemy Recycler and Factory has been destroyed."
                                       : "Your last Recycler and Factory have been destroyed.");
                if (g_MapStem[0])
                    n += sprintf_s(text + n, sizeof(text) - n, "Map: %s\r\n", g_MapStem);
                if (g_GetGameTime && gameTime > 0.0f)
                {
                    const unsigned total = static_cast<unsigned>(gameTime);
                    n += sprintf_s(text + n, sizeof(text) - n, "Time played: %u:%02u:%02u\r\n", total / 3600,
                                   (total / 60) % 60, total % 60);
                }
                n += sprintf_s(text + n, sizeof(text) - n, "You: %s. Units and buildings left: %d (peak %d)\r\n",
                               you ? you : g_Config.playerRecycler, playerLeft, g_PeakPlayer);
                n += sprintf_s(text + n, sizeof(text) - n, "%s: %s, %s, %s. Units and buildings left: %d (peak %d)\r\n",
                               g_Ai2Active ? "Enemy AI" : "AI", ai ? ai : g_Config.aiRecycler, AiModeLabel(),
                               DifficultyLabel(g_Config.aiDifficulty), aiLeft, g_PeakAi);
                if (g_Ai2Active)
                {
                    const char* ai2 = FactionName(g_Config.ai2Recycler);
                    n += sprintf_s(text + n, sizeof(text) - n, "%s: %s, %s. Units and buildings left: %d (peak %d)\r\n",
                                   g_Config.ai2 == SkirmishPolicy::Ai2Mode::Ffa ? "Rival AI (free-for-all)"
                                   : Ai2Enemy()                                 ? "Second enemy AI"
                                                                                : "Allied AI",
                                   ai2 ? ai2 : g_Config.ai2Recycler,
                                   DifficultyLabel(g_Config.ai2Difficulty), ai2Left, g_PeakAi2);
                }
                if (g_RespawnBound)
                    n += sprintf_s(text + n, sizeof(text) - n, "Respawns: %u\r\n", g_Respawns);
                if (n <= 0)
                    return "";
                try
                {
                    std::ofstream out(dir + "\\" + name, std::ios::binary | std::ios::trunc);
                    if (!out.write(text, n))
                        return "";
                }
                catch (...)
                {
                    return "";
                }
                return name;
            }

            void CheckEnd(ULONGLONG now)
            {
                LogStatus(now);
                int playerProducers = 0, aiProducers = 0, ai2Producers = 0;
                int playerForces = 0, aiForces = 0, ai2Forces = 0;
                const int ai2Team = g_Ai2Active ? g_Config.ai2Team : -1;
                void* killTargets[8] = {};
                size_t killCount = 0;
                const int killTeam = TestKillTeam();
                ForEachObject([&](const ObjectView& v) {
                    if (v.team == kPlayerTeam)
                        ++playerForces;
                    else if (v.team == g_Config.aiTeam)
                        ++aiForces;
                    else if (v.team == ai2Team)
                        ++ai2Forces;
                    if (!IsProducer(v))
                        return;
                    if (v.team == kPlayerTeam)
                        ++playerProducers;
                    else if (v.team == g_Config.aiTeam)
                        ++aiProducers;
                    else if (v.team == ai2Team)
                        ++ai2Producers;
                    if (killTeam && v.team == killTeam && killCount < 8)
                        killTargets[killCount++] = v.object;
                });
                if (now - g_SpawnMs >= kTestKillMs)
                    for (size_t i = 0; i < killCount; ++i)
                        TestKill(killTargets[i]);
                if (playerForces > g_PeakPlayer)
                    g_PeakPlayer = playerForces;
                if (aiForces > g_PeakAi)
                    g_PeakAi = aiForces;
                if (ai2Forces > g_PeakAi2)
                    g_PeakAi2 = ai2Forces;
                g_SeenAi2Producer = g_SeenAi2Producer || ai2Producers > 0;
                g_SeenPlayerProducer = g_SeenPlayerProducer || playerProducers > 0;
                g_SeenAiProducer = g_SeenAiProducer || aiProducers > 0;
                g_PlayerProducersNow = playerProducers;
                g_AiProducersNow = aiProducers;
                g_Ai2ProducersNow = ai2Producers;
                const ULONGLONG sinceSpawn = now - g_SpawnMs;
                // Every enemy side (the first AI, a second enemy or a
                // free-for-all AI) must have no producer left to win; an
                // allied AI does not count either way (losing your own
                // producers loses). Never ends when neither you nor the first
                // AI was ever seen with one (SkirmishPolicy::DecideEnd).
                SkirmishPolicy::Side sides[3];
                sides[0].team = kPlayerTeam;
                sides[0].producers = playerProducers;
                sides[0].seen = g_SeenPlayerProducer;
                sides[0].required = true;
                sides[1].team = g_Config.aiTeam;
                sides[1].producers = aiProducers;
                sides[1].seen = g_SeenAiProducer;
                sides[1].required = true;
                size_t sideCount = 2;
                if (g_Ai2Active)
                {
                    sides[2].team = g_Config.ai2Team;
                    sides[2].producers = ai2Producers;
                    sides[2].seen = g_SeenAi2Producer;
                    sideCount = 3;
                }
                const SkirmishPolicy::EndResult result =
                    SkirmishPolicy::DecideEnd(sides, sideCount, g_Config.ai2, g_Config.aiTeam, g_Config.ai2Team,
                                              sinceSpawn >= kEndGraceMs, sinceSpawn >= kNeverSeenMs);
                if (result == SkirmishPolicy::EndResult::Continue)
                    return;
                const bool won = result == SkirmishPolicy::EndResult::Won;
                const float gameTime = SafeGameTime();
                const char* des = WriteDebrief(won, gameTime, playerForces, aiForces, ai2Forces, !g_SeenAiProducer,
                                               !g_SeenPlayerProducer);
                LogShimA(LogLevel::Info, kComponent,
                         "mission end: %s (player producers %d, team %d producers %d, second AI producers %d%s; time %.0f s, debrief %s)",
                         won ? "won" : "lost", playerProducers, g_Config.aiTeam, aiProducers, ai2Producers,
                         (!g_SeenAiProducer || !g_SeenPlayerProducer) ? ", a side never had one" : "", gameTime,
                         des[0] ? des : "none");
                const bool endOk = SafeEnd(won, gameTime + kEndDelaySeconds, des);
                if (!endOk)
                    LogShimA(LogLevel::Warn, kComponent, "mission end call faulted");
                g_Phase = Phase::Ended;
                g_EndedWon = won && endOk;
            }

            void AddSkirmishObjective()
            {
                g_ObjectiveDone = true;
                if (!g_AddObjective)
                    return;
                bool ok = false;
                __try
                {
                    g_AddObjective("skirmish.otf", 0xFFFFFFFFu, 8.0f,
                                   "Destroy every enemy Recycler and Factory.\r\nKeep at least one of yours alive.");
                    ok = true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    ok = false;
                }
                LogShimA(LogLevel::Info, kComponent, "objective %s", ok ? "added" : "FAULTED");
            }

            bool SafePilotsBoth()
            {
                return SafeSetPilot(kPlayerTeam, kStartPilots) && SafeSetPilot(g_Config.aiTeam, kStartPilots);
            }

            // MultSTMission vtable slot 1, after its constructor and before AI
            // init (RtimeClass::Load). The constructor cleared team 2's AI
            // control byte (SetAIControl(2,0)); without the byte DR_AI_Init
            // creates no AI team and SetAIP does nothing (RE note 0b Q2-Q3).
            // Must return the stock result unchanged: as a void hook it handed
            // back whatever EAX held last, so every non-skirmish MultSTMission
            // load (all Campaign Reimagined missions) read as failed (1.0.0.89).
            uint32_t __fastcall MissionLoadHook(void* self, void* /*edx*/, void* arg)
            {
                const uint32_t result = g_OrigMissionLoad(self, arg);
                if (!IsSinglePlayerNow() || !IsStrategyMap())
                    return result;
                __try
                {
                    g_SetAiControl(g_Config.aiTeam, true);
                    if (Ai2On())
                        g_SetAiControl(g_Config.ai2Team, true);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    LogShimA(LogLevel::Warn, kComponent, "SetAIControl(%d) faulted", g_Config.aiTeam);
                    return result;
                }
                LogShimA(LogLevel::Info, kComponent, "AI control on for team %d before AI init", g_Config.aiTeam);
                return result;
            }

            // The AI unit-type registry is built once, in the AiMission
            // constructor, from world objects, hardcoded avrecy/svrecy, apcamr
            // and the mission's b_*.odf lists. A Recycler class it never saw
            // (cvrecy, bvrecy, any *remp) gets the placeholder type and its AI
            // builds nothing (RE note, Phase 0c). Register the configured AI
            // Recycler and its build tree after that, before type ids are
            // assigned. Gated like the rest: single player strategy maps only,
            // so network games keep the stock type ids.
            bool RegisterAiClass(const char* odf)
            {
                __try
                {
                    void* cls = g_FindClass(odf);
                    if (!cls)
                        return false;
                    g_AiAddObjectClass(cls, nullptr);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            void __cdecl AiInitTailHook()
            {
                ++g_MissionGen;
                if (IsStrategyMap())
                {
                    const unsigned net = NetworkSignals();
                    if (net != 0)
                    {
                        LogShimA(LogLevel::Info, kComponent,
                                 "strategy map in a network game (signals 0x%X): skirmish stays off, stock AI registry",
                                 net);
                    }
                    else
                    {
                        const bool ok = RegisterAiClass(g_Config.aiRecycler);
                        LogShimA(ok ? LogLevel::Info : LogLevel::Warn, kComponent, "AI registry: %s %s",
                                 g_Config.aiRecycler, ok ? "registered" : "NOT registered (class not found or faulted)");
                        if (Ai2On() && _stricmp(g_Config.ai2Recycler, g_Config.aiRecycler) != 0)
                        {
                            const bool ok2 = RegisterAiClass(g_Config.ai2Recycler);
                            LogShimA(ok2 ? LogLevel::Info : LogLevel::Warn, kComponent, "AI registry: %s %s",
                                     g_Config.ai2Recycler, ok2 ? "registered" : "NOT registered (class not found or faulted)");
                        }
                    }
                }
                g_OrigAiInitTail();
            }

            // Points MultSTMission's slot 1 at MissionLoadHook, after checking
            // it still holds the stock function.
            bool InstallLoadHook(uint32_t slot, uint32_t stockLoad)
            {
                uint32_t current = 0;
                if (!HookEngine::ReadMemory(slot, &current, sizeof(current)) || current != stockLoad)
                {
                    LogShimA(LogLevel::Warn, kComponent, "MultSTMission load slot holds 0x%08X, not the stock function; off",
                             current);
                    return false;
                }
                g_OrigMissionLoad = reinterpret_cast<FnMissionLoad>(stockLoad);
                const uint32_t hook = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&MissionLoadHook));
                HookEngine::PatchDef def;
                def.address = slot;
                def.type = HookEngine::PatchType::DWORD;
                def.name = "Skirmish MultSTMission Load Slot";
                def.verified = true;
                def.expected_original.assign(reinterpret_cast<const uint8_t*>(&current),
                                             reinterpret_cast<const uint8_t*>(&current) + sizeof(current));
                def.payload.assign(reinterpret_cast<const uint8_t*>(&hook),
                                   reinterpret_cast<const uint8_t*>(&hook) + sizeof(hook));
                return HookEngine::ApplyPatch(def);
            }

            void Step()
            {
                if (!g_Bound || !g_Config.enabled)
                    return;
                const ULONGLONG now = GetTickCount64();
                if (now - g_LastTickMs < kTickMs)
                    return;
                g_LastTickMs = now;

                void* mission = nullptr;
                __try { mission = g_GetMission(); }
                __except (EXCEPTION_EXECUTE_HANDLER) { return; }
                if (mission != g_Mission || g_MissionGen != g_SeenGen)
                {
                    // A new mission (or none): start over.
                    g_Mission = mission;
                    g_SeenGen = g_MissionGen;
                    g_PlanSet = g_SeenPlayerProducer = g_SeenAiProducer = g_AiDeployHandled = g_ObjectiveDone = false;
                    g_PeakPlayer = g_PeakAi = g_PeakAi2 = 0;
                    g_Ai2Active = g_Ai2DeployHandled = g_SeenAi2Producer = false;
                    g_PlayerProducersNow = 0;
                    g_AiProducersNow = 0;
                    g_Ai2ProducersNow = 0;
                    g_Scout.Clear();
                    g_Scout2.Clear();
                    g_Bonus.Clear();
                    g_Bonus2.Clear();
                    g_RespawnDueMs = 0;
                    g_Respawns = 0;
                    g_RespawnFailures = 0;
                    g_EndedWon = false;
                    g_PilotClass = nullptr;
                    g_HasPlayerSpawn = false;
                    g_HasSpawnMatrix = false;
                    g_MapStem[0] = '\0';
                    g_Phase = Phase::Idle;
                    if (mission && IsSinglePlayerNow() && IsStrategyMap())
                    {
                        g_Phase = Phase::WaitWorld;
                        char queued[17];
                        if (ReadQueuedName(queued))
                        {
                            if (char* dot = std::strrchr(queued, '.'))
                                *dot = '\0';
                            strncpy_s(g_MapStem, queued, _TRUNCATE);
                        }
                        LogShimA(LogLevel::Info, kComponent, "strategy map in single player: skirmish armed (team %d, plan %s)",
                                 g_Config.aiTeam, ResolvedPlan());
                    }
                }
                if (!mission)
                    return;
                if (g_Phase != Phase::Idle && g_Phase != Phase::Off && !IsSinglePlayerNow())
                {
                    // Never act in a network game, whatever the state says.
                    g_Phase = Phase::Off;
                    LogShimA(LogLevel::Warn, kComponent, "network game detected: skirmish off for this mission");
                    return;
                }

                switch (g_Phase)
                {
                case Phase::WaitWorld:
                    Spawn();
                    break;
                case Phase::Spawned:
                    // AIP after the spawn, from a later frame, as stock inst01
                    // does from its first Execute (RE note Q2).
                    if (!g_ObjectiveDone)
                        AddSkirmishObjective();
                    if (!g_PlanSet)
                    {
                        g_PlanSet = true;
                        if (UsePlan())
                        {
                            const bool ok = SafeSetAip(ResolvedPlan(), g_Config.aiTeam);
                            LogShimA(LogLevel::Info, kComponent, "SetAIP(%s, %d) %s (AI mode %s)", ResolvedPlan(),
                                     g_Config.aiTeam, ok ? "called" : "faulted", AiModeName());
                        }
                        else
                        {
                            LogShimA(LogLevel::Info, kComponent, "AI mode %s: no plan for team %d (aiCore builds)",
                                     AiModeName(), g_Config.aiTeam);
                        }
                        if (g_Ai2Active && UsePlan2())
                        {
                            const bool ok2 = SafeSetAip(ResolvedPlan2(), g_Config.ai2Team);
                            LogShimA(LogLevel::Info, kComponent, "SetAIP(%s, %d) %s%s", ResolvedPlan2(), g_Config.ai2Team,
                                     ok2 ? "called" : "faulted",
                                     UsePlan() ? "" : " (free-for-all: aiCore does not run this team)");
                        }
                    }
                    // The AI drives its Recycler to a geyser and deploys it
                    // (live, 2026-12-07). Scrap set before that is clamped to
                    // the undeployed max, and a plan set before it may be
                    // dropped: give both again once it is deployed.
                    if (g_Ai2Active && !g_Ai2DeployHandled && AiProducerDeployed(g_Config.ai2Team))
                    {
                        g_Ai2DeployHandled = true;
                        const bool usePlan = UsePlan2();
                        const bool ok = SafeSetScrap(g_Config.ai2Team, AiStartScrap(g_Config.ai2Difficulty)) &&
                                        SafeSetPilot(g_Config.ai2Team, kStartPilots) &&
                                        (!usePlan || SafeSetAip(ResolvedPlan2(), g_Config.ai2Team));
                        LogShimA(LogLevel::Info, kComponent, "team %d Recycler deployed: scrap, pilots%s%s re-applied (%s)",
                                 g_Config.ai2Team, usePlan ? " and " : "", usePlan ? ResolvedPlan2() : "",
                                 ok ? "ok" : "faulted");
                    }
                    if (!g_AiDeployHandled && AiProducerDeployed(g_Config.aiTeam))
                    {
                        g_AiDeployHandled = true;
                        const bool usePlan = UsePlan();
                        const bool ok = SafeSetScrap(g_Config.aiTeam, AiStartScrap(g_Config.aiDifficulty)) &&
                                        SafeSetPilot(g_Config.aiTeam, kStartPilots) &&
                                        (!usePlan || SafeSetAip(ResolvedPlan(), g_Config.aiTeam));
                        LogShimA(LogLevel::Info, kComponent, "team %d Recycler deployed: scrap, pilots%s%s re-applied (%s)",
                                 g_Config.aiTeam, usePlan ? " and " : "", usePlan ? ResolvedPlan() : "",
                                 ok ? "ok" : "faulted");
                    }
                    CheckEnd(now);
                    if (g_Phase == Phase::Spawned)
                    {
                        RespawnTick(now);
                        // Strategy Simulator: the AI finds scrap itself, as the player does.
                        // A second AI on a build plan (free-for-all) still needs the help.
                        if (!PlayerRules())
                            ScoutScrap(g_Config.aiTeam, g_Scout);
                        if (g_Ai2Active && (!PlayerRules() || UsePlan2()))
                            ScoutScrap(g_Config.ai2Team, g_Scout2);
                        // A beaten side (no Recycler or Factory left) gets nothing.
                        if (g_AiDeployHandled && g_AiProducersNow > 0)
                            PayBonus(g_Config.aiTeam, g_Config.aiDifficulty, UsePlan(), false, g_Bonus);
                        if (g_Ai2Active && g_Ai2DeployHandled && g_Ai2ProducersNow > 0)
                            PayBonus(g_Config.ai2Team, g_Config.ai2Difficulty, UsePlan2(), true, g_Bonus2);
                    }
                    break;
                default:
                    break;
                }
            }
        }

        void InstallIfPossible()
        {
            if (g_Installed)
                return;
            g_Installed = true;
            LoadConfig();
            if (!g_Config.enabled)
                return;
            char env[8] = {};
            if (GetEnvironmentVariableA(kKillSwitch, env, sizeof(env)) && env[0] && env[0] != '0')
            {
                LogShimA(LogLevel::Info, kComponent, "off (%s set)", kKillSwitch);
                return;
            }
            uint32_t findClass = 0, getMission = 0, setScrap = 0, setAip = 0, succeed = 0, fail = 0, queuedName = 0;
            uint32_t setAiControl = 0, setPilot = 0, missionLoad = 0, loadSlot = 0, aiTeamTable = 0;
            uint32_t aiAddClass = 0, aiInitCall = 0, aiInitTail = 0, isNetGame = 0;
            const HookEngine::EngineRow rows[] = {
                { "GameObjectClassFindByName", &findClass },
                { "AiMissionGetCurrent", &getMission },
                { "SkirmishSetScrap", &setScrap },
                { "SkirmishSetAip", &setAip },
                { "SkirmishSucceedMission", &succeed },
                { "SkirmishFailMission", &fail },
                { "QueuedLoadNameBuffer", &queuedName },
                { "SkirmishSetAiControl", &setAiControl },
                { "SkirmishSetPilot", &setPilot },
                { "SkirmishMissionLoad", &missionLoad },
                { "SkirmishMultStLoadSlot", &loadSlot },
                { "SkirmishAiTeamTable", &aiTeamTable },
                { "SkirmishAiAddObjectClass", &aiAddClass },
                { "SkirmishAiInitCall", &aiInitCall },
                { "SkirmishAiInitTail", &aiInitTail },
                { "IsNetGameFlag", &isNetGame },
            };
            if (!HookEngine::BindEngineRows("Skirmish", rows))
            {
                LogShimA(LogLevel::Warn, kComponent, "off: an engine row did not bind");
                return;
            }
            const uintptr_t build = HookEngine::ResolveNamedAddress("GameObjectClass::Build");
            const uintptr_t objectList = HookEngine::ResolveNamedAddress("GameObject::objectList");
            if (!build || !objectList)
            {
                LogShimA(LogLevel::Warn, kComponent, "off: GameObjectClass::Build or GameObject::objectList unresolved");
                return;
            }
            g_FindClass = reinterpret_cast<FnFindClassByName>(findClass);
            g_GetMission = reinterpret_cast<FnAiMissionGetCurrent>(getMission);
            g_SetScrap = reinterpret_cast<FnSetScrap>(setScrap);
            g_SetAip = reinterpret_cast<FnSetAip>(setAip);
            g_Succeed = reinterpret_cast<FnEndMission>(succeed);
            g_Fail = reinterpret_cast<FnEndMission>(fail);
            {
                uint32_t gameTime = 0;
                const HookEngine::EngineRow timeRows[] = { { "GetGameTime", &gameTime } };
                g_FloorQuery = reinterpret_cast<FnFloorQuery>(
                    static_cast<uintptr_t>(HookEngine::ResolveNamedAddress("Terrain::FloorQuery")));
                if (!g_FloorQuery)
                    LogShimA(LogLevel::Warn, kComponent, "Terrain::FloorQuery unresolved: Recycler spots unchecked");
                uint32_t addObjective = 0;
                uint32_t ally = 0;
                const HookEngine::EngineRow allyRows[] = { { "SkirmishAlly", &ally } };
                if (HookEngine::BindEngineRows("SkirmishAlly", allyRows))
                    g_Ally = reinterpret_cast<FnAlly>(ally);
                else
                    LogShimA(LogLevel::Warn, kComponent, "Ally not bound: a second AI has no alliances");
                uint32_t teamPointers = 0;
                const HookEngine::EngineRow teamRows[] = { { "TeamPointerTable", &teamPointers } };
                if (HookEngine::BindEngineRows("SkirmishScrapScout", teamRows))
                    g_TeamPointers = teamPointers;
                else
                    LogShimA(LogLevel::Warn, kComponent, "TeamPointerTable not bound: AI scavengers find only scrap they have seen");
                uint32_t addPilot = 0;
                const HookEngine::EngineRow pilotRows[] = { { "ScriptAddPilot", &addPilot } };
                if (HookEngine::BindEngineRows("SkirmishBonus", pilotRows))
                    g_AddPilot = reinterpret_cast<FnSetPilot>(addPilot);
                else
                    LogShimA(LogLevel::Warn, kComponent, "ScriptAddPilot not bound: the AI bonus pays scrap only");
                uint32_t gameDifficulty = 0;
                const HookEngine::EngineRow difficultyRows[] = { { "PlayOptionDifficulty", &gameDifficulty } };
                if (HookEngine::BindEngineRows("SkirmishDifficulty", difficultyRows))
                    g_GameDifficulty = gameDifficulty;
                const HookEngine::EngineRow objectiveRows[] = { { "SkirmishAddObjective", &addObjective } };
                if (HookEngine::BindEngineRows("SkirmishObjective", objectiveRows))
                    g_AddObjective = reinterpret_cast<FnAddObjective>(addObjective);
                else
                    LogShimA(LogLevel::Warn, kComponent, "AddObjective not bound: no skirmish objective");
                if (g_RespawnEnabled)
                {
                    uint32_t lossCall = 0, camPop = 0, inputs = 0, setView = 0;
                    const HookEngine::EngineRow respawnRows[] = {
                        { "SkirmishLossIsNetCall", &lossCall },
                        { "SkirmishCameraPop", &camPop },
                        { "SkirmishEnableInputs", &inputs },
                        { "SkirmishSetView", &setView },
                    };
                    if (HookEngine::BindEngineRows("SkirmishRespawn", respawnRows))
                    {
                        // The call's stock target (IsNetGame), read from the E8
                        // rel32 the row's expected bytes pinned.
                        const uintptr_t kIsNetGame = lossCall + 5 +
                            static_cast<uintptr_t>(*reinterpret_cast<const int32_t*>(static_cast<uintptr_t>(lossCall) + 1));
                        g_CameraPop = reinterpret_cast<FnIntVoid>(camPop);
                        g_EnableInputs = reinterpret_cast<FnVoidVoid>(inputs);
                        g_SetView = reinterpret_cast<void*>(setView);
                        g_OrigLossIsNet = reinterpret_cast<FnIntVoid>(kIsNetGame);
                        g_LossCheckCall = lossCall;
                        g_RespawnBound = Hooks::RedirectCallTarget(lossCall, kIsNetGame,
                                                                   reinterpret_cast<uintptr_t>(&LossCheckIsNetGame));
                    }
                    LogShimA(LogLevel::Info, kComponent, "offline respawn %s", g_RespawnBound ? "on" : "NOT bound (death ends the game)");
                }
                if (HookEngine::BindEngineRows("SkirmishGameTime", timeRows))
                    g_GetGameTime = reinterpret_cast<FnGetGameTime>(gameTime);
                else
                    LogShimA(LogLevel::Warn, kComponent, "GetGameTime not bound: no end delay, no time in the debrief, no scrap scouting for the AI");
            }
            g_Build = reinterpret_cast<FnBuild>(build);
            g_ObjectList = objectList;
            g_QueuedName = queuedName;
            g_SetAiControl = reinterpret_cast<FnSetAiControl>(setAiControl);
            g_SetPilot = reinterpret_cast<FnSetPilot>(setPilot);
            g_AiTeamTable = aiTeamTable;
            g_IsNetGameFlag = isNetGame;
            g_NetSession = HookEngine::ResolveNamedAddress("Net::Session");
            if (!g_NetSession)
            {
                LogShimA(LogLevel::Warn, kComponent, "off: Net::Session unresolved, cannot prove offline");
                return;
            }
            if (TestKillTeam())
            {
                uint32_t damage = 0;
                const HookEngine::EngineRow testRows[] = { { "SkirmishTestDamage", &damage } };
                if (HookEngine::BindEngineRows("SkirmishTestKill", testRows))
                {
                    g_GetHandle = reinterpret_cast<FnGetHandle>(HookEngine::ResolveNamedAddress("GameObject::GetHandle"));
                    g_Damage = reinterpret_cast<FnDamage>(damage);
                }
                LogShimA(LogLevel::Info, kComponent, "test kill armed for team %d (%s)", TestKillTeam(),
                         g_GetHandle && g_Damage ? "bound" : "NOT bound");
            }
            {
                // Bound whether or not a ship is set now: the Skirmish screen
                // can pick one later (ReloadConfig). A failed bind keeps the
                // map's craft and leaves the rest of skirmish on.
                uint32_t setAsUser = 0, removeObject = 0;
                const HookEngine::EngineRow shipRows[] = {
                    { "SkirmishSetAsUser", &setAsUser },
                    { "SkirmishRemoveObject", &removeObject },
                };
                const uintptr_t getHandle = HookEngine::ResolveNamedAddress("GameObject::GetHandle");
                if (HookEngine::BindEngineRows("SkirmishPlayerShip", shipRows) && getHandle)
                {
                    g_SetAsUser = reinterpret_cast<FnSetAsUser>(setAsUser);
                    g_RemoveObject = reinterpret_cast<FnRemoveObject>(removeObject);
                    g_GetHandle = reinterpret_cast<FnGetHandle>(getHandle);
                }
                LogShimA(LogLevel::Info, kComponent, "player ship swap %s (ship now: %s)",
                         g_SetAsUser ? "bound" : "NOT bound (keeps the map craft)",
                         g_Config.playerShip[0] ? g_Config.playerShip : "map craft");
            }
            g_AiAddObjectClass = reinterpret_cast<FnAiAddObjectClass>(aiAddClass);
            g_OrigAiInitTail = reinterpret_cast<FnAiInitTail>(aiInitTail);
            if (!Hooks::RedirectCallTarget(aiInitCall, aiInitTail,
                                           reinterpret_cast<uintptr_t>(&AiInitTailHook)))
            {
                LogShimA(LogLevel::Warn, kComponent, "off: AI init call at 0x%08X is not the stock call", aiInitCall);
                return;
            }
            if (!InstallLoadHook(loadSlot, missionLoad))
            {
                Hooks::RedirectCallTarget(aiInitCall, reinterpret_cast<uintptr_t>(&AiInitTailHook), aiInitTail);
                return;
            }
            g_Bound = true;
            LogShimA(LogLevel::Info, kComponent, "installed: player %s, team %d %s with %s, scrap %d, AI mode %s",
                     g_Config.playerRecycler, g_Config.aiTeam, g_Config.aiRecycler, ResolvedPlan(), g_Config.startScrap,
                     AiModeKey());
        }

        bool IsActive()
        {
            return g_Bound;
        }

        bool RunsAiTeam(int team)
        {
            if (g_Phase != Phase::Spawned || !IsSinglePlayerNow())
                return false;
            return team == g_Config.aiTeam || (g_Ai2Active && team == g_Config.ai2Team);
        }

        void SetLaunchedMap(const char* stem)
        {
            char next[sizeof(g_LaunchedMap)] = {};
            if (stem && std::strlen(stem) <= kMaxLaunchedStem)
                for (size_t i = 0; stem[i]; ++i)
                    next[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(stem[i])));
            if (std::strcmp(next, g_LaunchedMap) != 0)
                LogShimA(LogLevel::Info, kComponent, "launched map %s", next[0] ? next : "(cleared)");
            std::memcpy(g_LaunchedMap, next, sizeof(next));
            g_LaunchedMapUsed = false;
        }

        void NoteMissionLoading(const char* path)
        {
            g_MissionSource = SkirmishPolicy::ClassifyMissionPath(path);
        }

        void OnMainMenuBuilt()
        {
            if (g_LaunchedMapUsed)
                SetLaunchedMap("");
        }

        bool CanMountWorkshopMaps()
        {
            return BindMountRows();
        }

        const char* LaunchedMap()
        {
            return CurrentLaunchedMap();
        }

        namespace
        {
            // cWorkshop ([MapManagerSlot]) keeps its map lists as
            // std::deque<MapItem> (MSVC120: block map +0x04, map size +0x08,
            // first offset +0x0C, size +0x10; one item per block, so element
            // i is map[(offset + i) % mapSize]): Instant Action maps at +0x04,
            // multiplayer maps at +0x18 (live 2026-12-08: 167 and 209 items).
            // MapItem: .bzn name std::string at +0x00, display name at +0x20;
            // mount part at +0x6C with folder at +0x18 and key at +0x30, which
            // buildSingleIAResource reads (0x0076A600; it reads nothing else
            // of it). The mount part's own name is empty in multiplayer items.
            constexpr uint32_t kWorkshopMpList = 0x18;
            constexpr uint32_t kMapItemMount = 0x6C;

            const char* MsvcCStr(const uint8_t* s)
            {
                // MSVC120 std::string: inline buffer while capacity < 16.
                return *reinterpret_cast<const uint32_t*>(s + 0x14) >= 16
                           ? *reinterpret_cast<const char* const*>(s)
                           : reinterpret_cast<const char*>(s);
            }

            constexpr uint32_t kWorkshopIaList = 0x04;

            // The mount part of the entry named "<stem>" or "<stem>.<ext>" in
            // the list at `listOffset`, or null; `folder` gets its folder.
            uint8_t* FindMapItem(void* workshop, uint32_t listOffset, const char* stem, char (&folder)[MAX_PATH])
            {
                folder[0] = '\0';
                const size_t n = std::strlen(stem);
                __try
                {
                    const uint8_t* dq = static_cast<const uint8_t*>(workshop) + listOffset;
                    uint8_t** map = *reinterpret_cast<uint8_t** const*>(dq + 0x04);
                    const uint32_t mapSize = *reinterpret_cast<const uint32_t*>(dq + 0x08);
                    const uint32_t off = *reinterpret_cast<const uint32_t*>(dq + 0x0C);
                    const uint32_t size = *reinterpret_cast<const uint32_t*>(dq + 0x10);
                    if (!map || mapSize == 0 || size > mapSize)
                        return nullptr;
                    for (uint32_t i = 0; i < size; ++i)
                    {
                        uint8_t* entry = map[(off + i) % mapSize];
                        if (!entry)
                            continue;
                        const char* name = MsvcCStr(entry);
                        if (*reinterpret_cast<const uint32_t*>(entry + 0x10) < n || _strnicmp(name, stem, n) != 0 ||
                            (name[n] != '\0' && name[n] != '.'))
                            continue;
                        uint8_t* item = entry + kMapItemMount;
                        strncpy_s(folder, MsvcCStr(item + 0x18), _TRUNCATE);
                        return item;
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
                return nullptr;
            }

            // "<stem>.bzn" (or a bare stem) -> lowercase stem of at most
            // kMaxLaunchedStem characters.
            bool StemOfMountName(const char* name, char (&stem)[16])
            {
                std::memset(stem, 0, sizeof(stem));
                char raw[32] = {};
                size_t n = 0;
                __try
                {
                    // Byte by byte: a short name near a page end must not fault.
                    while (n < sizeof(raw) - 1 && name[n] != '\0')
                    {
                        raw[n] = name[n];
                        ++n;
                    }
                    if (name[n] != '\0')
                        return false; // longer than any stem we accept
                }
                __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
                if (n > 4 && _stricmp(raw + n - 4, ".bzn") == 0)
                    n -= 4;
                if (n == 0 || n > kMaxLaunchedStem || std::memchr(raw, '.', n) || std::memchr(raw, '\\', n))
                    return false;
                for (size_t i = 0; i < n; ++i)
                    stem[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(raw[i])));
                return true;
            }
        }

        void MountLaunchedMap(void* workshop, int mode, const char* name)
        {
            if (!g_Bound || !g_Config.enabled || mode != 0 || !workshop)
                return;
            // A Skirmish-screen launch: only a load of exactly the latched
            // map (a stock multst load with a stale latch must not mount the
            // workshop folder).
            const bool latchedLoad = CurrentLaunchedMap()[0] && QueuedIsLaunchedMap();
            char stem[16];
            if (latchedLoad)
                strncpy_s(stem, CurrentLaunchedMap(), _TRUNCATE);
            else if (!name || !StemOfMountName(name, stem))
                return;
            if (!IsSinglePlayerNow())
            {
                if (latchedLoad)
                    LogShimA(LogLevel::Info, kComponent, "map %s not mounted: not an offline load", stem);
                return;
            }
            if (_strnicmp(stem, "multst", 6) == 0)
            {
                // An Instant Action item of that name was mounted by stock
                // (its own folder); keep it.
                char iaFolder[MAX_PATH];
                if (!FindMapItem(workshop, kWorkshopIaList, stem, iaFolder))
                    MountStockStrategyMap(workshop, stem);
                return;
            }
            if (!BindMountRows())
            {
                LogShimA(LogLevel::Warn, kComponent, "map %s not mounted: mount rows unbound", stem);
                return;
            }
            char folder[MAX_PATH];
            if (!latchedLoad)
            {
                // No Skirmish-screen latch: a saved workshop skirmish loaded
                // later (Load Game, a new session). Stock cannot load a
                // multiplayer-only map in single player at all, so such a
                // load is resumed as skirmish, when CR's scripts can stand in
                // for the map's own Lua. A map in the Instant Action list was
                // mounted by stock and is left alone. Latch only once the
                // mount is certain to run, so a latch never outlives a load
                // whose map Lua went unfiltered.
                // Only a map the Skirmish screen offers: a co-op or scripted
                // mission's save must not lose its own Lua to the stub.
                if (FindMapItem(workshop, kWorkshopIaList, stem, folder) || !Hooks::AreSkirmishScriptsServed() ||
                    !Hooks::IsSkirmishWorkshopMap(stem))
                    return;
                uint8_t* resumeItem = FindMapItem(workshop, kWorkshopMpList, stem, folder);
                if (!resumeItem || !folder[0] || *reinterpret_cast<const volatile int*>(g_MountSkipFlag) != 0)
                    return;
                SetLaunchedMap(stem);
                LogShimA(LogLevel::Info, kComponent, "map %s: multiplayer-only map loaded offline; resumed as skirmish", stem);
                g_BuildSingleIa(workshop, resumeItem);
                g_LaunchedMapUsed = true;
                LogShimA(LogLevel::Info, kComponent, "mounted map %s from %s", stem, folder);
                return;
            }
            if (*reinterpret_cast<const volatile int*>(g_MountSkipFlag) != 0)
            {
                LogShimA(LogLevel::Warn, kComponent, "map %s not mounted: engine mount skip flag set", stem);
                return;
            }
            uint8_t* item = FindMapItem(workshop, kWorkshopMpList, stem, folder);
            if (!item)
            {
                LogShimA(LogLevel::Warn, kComponent, "map %s not mounted: not in the multiplayer map list", stem);
                return;
            }
            if (!folder[0])
            {
                LogShimA(LogLevel::Warn, kComponent, "map %s not mounted: its list entry has no folder", stem);
                return;
            }
            g_BuildSingleIa(workshop, item);
            g_LaunchedMapUsed = true;
            LogShimA(LogLevel::Info, kComponent, "mounted map %s from %s", stem, folder);
        }

        void ReloadConfig()
        {
            if (!g_Bound)
                return;
            // Enabled and the bound rows stay as installed; the picks change.
            const bool enabled = g_Config.enabled;
            LoadConfig();
            g_Config.enabled = enabled;
            LogShimA(LogLevel::Info, kComponent, "config reloaded: player %s ship %s, team %d %s with %s, scrap %d, AI mode %s",
                     g_Config.playerRecycler, g_Config.playerShip[0] ? g_Config.playerShip : "map craft",
                     g_Config.aiTeam, g_Config.aiRecycler, ResolvedPlan(), g_Config.startScrap,
                     AiModeKey());
        }

        void Tick()
        {
            if (!g_Bound)
                return;
            if (!Hooks::InsideRenderQueueHookWithDeferral())
                Step();
        }

        void RunDeferred()
        {
            Step();
        }
    }
}
