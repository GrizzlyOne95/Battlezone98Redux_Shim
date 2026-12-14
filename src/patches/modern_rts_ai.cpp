// modern_rts_ai.cpp
// BZR Open Shim - Modern RTS AI suite (issue #1228):
//   1. [Gameplay] RtsAttackMove (default 0)
//      Hold Ctrl (cmd_multi) while issuing a ground Go To order (Space) to issue
//      Attack-Move; Shift+Ctrl+Space queues Attack-Move when RtsOrderQueue is on.
//      Hooks OffensiveProcess::ShouldAttack (0x00583430) so marked friendly units
//      use WaitVsAttack during GOTO (entering native SUBATTACK and automatically
//      resuming GOTO when the threat is cleared).
//   2. [Gameplay] SquadFormations (default 0: 0=Off, 1=Wedge, 2=Line, 3=Box, 4=Column, 5=Echelon)
//      Hooks FollowTask::ResetOffset (0x004D39F0) for real formations on any squad
//      size (replacing the >4-unit conga line) and fans out multi-unit ground Go To /
//      Attack-Move destinations along the travel vector.
//   3. [Gameplay] SquadCombatAi (default 0)
//      Hooks AttackTask::AssignFollowOffset (0x00478550) to spread attackers along
//      an angular firing arc instead of stacking >4 behind the target, plus applies
//      a deterministic lateral flank-step when MayHitFriends blocks a shot.
//   4. [Gameplay] SquadFocusFire (default 0)
//      Hooks OffensiveProcess::FindEnemy (0x00583500) so player combat squads
//      prefer enemies already targeted by nearby squadmates and finish wounded foes.
//   5. [Gameplay] ScavengerThreatAvoidance (default 0)
//      Hooks ScavengerProcess::DoState (0x005C4AA0) to record timed danger zones
//      on damage/retreat, trigger proactive retreat when approaching enemy threats
//      (>75 m from base), and penalize/reject scrap in danger zones or near enemies
//      inside ScoreScrapCandidateFromCallsite (ai_odf_tuning.cpp).
//   6. [Gameplay] SmartStuckRecovery (default 0)
//      Hooks RecycleTask::DoStuck (0x005B70E0) and UnitTask::DoStuck (0x006029B0)
//      to replace the stock blind straight-back reverse (stuckState == 10, steer=0)
//      with escalating alternating reverse+turn/strafe escape arcs, and blacklists
//      repeatedly-wedged scrap handles in RecycleTask.
//
// All options default OFF, fail closed if any address/prologue does not match,
// and stand down in multiplayer unless OsVersionHandshake::MpGateLiftActive().

#include "modern_rts_ai.h"
#include "modern_rts_ai_policy.h"
#include "armory_repair_pick_policy.h"

#include "bzr_hooks_internal.h"
#include "bzr_object_layout.h"
#include "bzr_options_ui.h"
#include "engine_globals.h"
#include "hook_engine.h"
#include "openshim_ini.h"
#include "openshim_l10n_text.h"
#include "os_version_handshake.h"
#include "patcher.h"
#include "shim_log.h"

#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <mutex>

using BZROpenShim::L10n::ShimText;
namespace P = BZROpenShim::ModernRtsAiPolicy;

namespace BZROpenShim::Hooks
{
    namespace
    {
        // Engine function types (x86 GOG Redux 2.2.301).
        using FnShouldAttack = uint8_t(__thiscall*)(void* proc, int state);
        using FnFindEnemy = void*(__thiscall*)(void* proc, float* rangeSq);
        using FnFollowResetOffset = void(__thiscall*)(void* task);
        using FnFollowGroupCount = uint32_t(__thiscall*)(void* group);
        using FnFollowGroupSlot = int(__thiscall*)(void* group, void* craft);
        using FnAttackAssignFollowOffset = void(__thiscall*)(void* task);
        using FnScavengerDoState = void(__thiscall*)(void* proc);
        using FnTaskDoStuck = void(__thiscall*)(void* task);

        using FnGetObj = void*(__cdecl*)(uint32_t handle);
        using FnGetHandle = uint32_t(__thiscall*)(void* obj);
        using FnGetTime = float(__cdecl*)();
        using FnGetEnemyWithin = void*(__cdecl*)(void* craft, float* rangeSq);
        using FnMayHitFriends = bool(__cdecl*)(void* craft, float rangeSq, float a, float b);
        using FnGetPosition = const float*(__thiscall*)(void* objInterface);

        // Verified GOG Redux 2.2.301 struct offsets.
        constexpr size_t kOffensiveProcCurStateOffset = 0x1C;
        constexpr size_t kOffensiveProcPrevStateOffset = 0x24;
        constexpr size_t kOffensiveProcCraftOffset = 0x34;
        constexpr size_t kOffensiveProcIsFriendOffset = 0x5C;
        constexpr size_t kOffensiveProcWho2Offset = 0x64;
        constexpr int kOffensiveStateGoto = 4;
        constexpr int kOffensiveStateWait = 3;

        constexpr size_t kFollowTaskMeOffset = 0x10;
        constexpr size_t kFollowTaskOffsetX = 0x110;
        constexpr size_t kFollowTaskOffsetZ = 0x114;
        constexpr size_t kFollowTaskGroupOffset = 0x11C;

        constexpr size_t kAttackTaskMeOffset = 0x10;
        constexpr size_t kAttackTaskHimHandleOffset = 0x14;
        constexpr size_t kAttackTaskTargetDistSqOffset = 0xA0;
        constexpr size_t kAttackTaskOffsetX = 0x110;
        constexpr size_t kAttackTaskOffsetZ = 0x114;

        constexpr size_t kScavengerProcCurStateOffset = 0x1C;
        constexpr size_t kScavengerProcNextStateOffset = 0x20;
        constexpr size_t kScavengerProcCraftOffset = 0x28;
        constexpr size_t kScavengerProcTaskOffset = 0x58;
        constexpr int kScavengerStateRecycle = 4;
        constexpr int kScavengerStateRetreat = 7;

        constexpr size_t kRecycleTaskStuckStateOffset = 0x28;
        constexpr size_t kRecycleTaskMeOffset = 0x2C;
        constexpr size_t kRecycleTaskScrapHandleOffset = 0x40;
        constexpr size_t kRecycleTaskNextStateOffset = 0x4C;

        constexpr size_t kUnitTaskMeOffset = 0x10;
        constexpr size_t kUnitTaskStuckStateOffset = 0x94;

        // Craft +0x230 = VEHICLE*, VEHICLE +0xC4 = VHCL_CONTROL (FUN_005b70e0 line 147).
        constexpr size_t kCraftVehicleOffset = 0x230;
        constexpr size_t kVehicleControlOffset = 0xC4;

        // GameObject interface subobject sits at complete+0x18; vtable +0x0C is GetPosition.
        constexpr size_t kGameObjectInterfaceOffset = 0x18;
        // GameObjectClass* at +0xF8, its label at +0x18 (service_depot.cpp layout).
        constexpr size_t kObjClassOffset = 0xF8;
        constexpr size_t kClassLabelOffset = 0x18;
        // Health floats: current +0x204 (GetCurHealth) and max +0x208, as in
        // service_depot.cpp; the synced ratio +0x200 as in
        // armory_repair_pick.cpp.
        constexpr size_t kObjHealthRatioOffset = 0x200;
        constexpr size_t kObjCurHealthOffset = 0x204;
        constexpr size_t kObjMaxHealthOffset = 0x208;
        constexpr size_t kObj76FlagsOffset = 0x14;
        constexpr uint32_t kObj76DeadFlag = 0x200;

        // Prologue lengths verified on GOG Redux 2.2.301 (no relative operands in stolen range).
        constexpr size_t kShouldAttackDetourLen = 6;
        constexpr size_t kFindEnemyDetourLen = 7;
        constexpr size_t kFollowResetDetourLen = 6;
        constexpr size_t kAttackAssignDetourLen = 6;
        constexpr size_t kScavengerDoStateDetourLen = 6;
        constexpr size_t kRecycleDoStuckDetourLen = 9;
        constexpr size_t kUnitDoStuckDetourLen = 9;

        constexpr uint8_t kExpectedShouldAttack[kShouldAttackDetourLen] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C };
        constexpr uint8_t kExpectedFindEnemy[kFindEnemyDetourLen] = { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC };
        constexpr uint8_t kExpectedFollowReset[kFollowResetDetourLen] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10 };
        constexpr uint8_t kExpectedAttackAssign[kAttackAssignDetourLen] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x2C };
        constexpr uint8_t kExpectedScavengerDoState[kScavengerDoStateDetourLen] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x4C };
        constexpr uint8_t kExpectedRecycleDoStuck[kRecycleDoStuckDetourLen] = { 0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x7C, 0x03, 0x00, 0x00 };
        constexpr uint8_t kExpectedUnitDoStuck[kUnitDoStuckDetourLen] = { 0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x80, 0x03, 0x00, 0x00 };

        struct VhclControl
        {
            float steer;
            float pitch;
            float strafe;
            float braccel;
            uint32_t turbo;
        };

        // Focus-fire & attacker-arc runtime tables (fixed capacity, zero heap churn).
        struct FocusFireRecord
        {
            uint32_t craftHandle = 0;
            int team = -1;
            float x = 0.0f;
            float z = 0.0f;
            uint32_t targetHandle = 0;
            float updatedAt = 0.0f;
            bool active = false;
        };

        struct AttackerArcRecord
        {
            uint32_t craftHandle = 0;
            uint32_t targetHandle = 0;
            float lastSeen = 0.0f;
            bool active = false;
        };

        constexpr size_t kMaxFocusRecords = 64;
        constexpr size_t kMaxAttackerRecords = 64;

        // Bound engine addresses & detours.
        uint32_t g_ShouldAttackAddr = 0;
        uint32_t g_FindEnemyAddr = 0;
        uint32_t g_FollowResetAddr = 0;
        uint32_t g_FollowGroupCountAddr = 0;
        uint32_t g_FollowGroupSlotAddr = 0;
        uint32_t g_AttackAssignAddr = 0;
        uint32_t g_ScavengerDoStateAddr = 0;
        uint32_t g_RecycleDoStuckAddr = 0;
        uint32_t g_UnitDoStuckAddr = 0;

        uint32_t g_GetObjAddr = 0;
        uint32_t g_GetTimeAddr = 0;
        uint32_t g_GetEnemyWithinAddr = 0;
        uint32_t g_MayHitFriendsAddr = 0;
        uint32_t g_MultiAddr = 0; // cmd_multi (Ctrl by default)
        uint32_t g_ObjectListGlobal = 0; // GameObject::objectList, for the scavenger base lookup (#1452)

        InlineDetour32 g_ShouldAttackDetour = {};
        InlineDetour32 g_FindEnemyDetour = {};
        InlineDetour32 g_FollowResetDetour = {};
        InlineDetour32 g_AttackAssignDetour = {};
        InlineDetour32 g_ScavengerDoStateDetour = {};
        InlineDetour32 g_RecycleDoStuckDetour = {};
        InlineDetour32 g_UnitDoStuckDetour = {};

        FnShouldAttack g_OrigShouldAttack = nullptr;
        FnFindEnemy g_OrigFindEnemy = nullptr;
        FnFollowResetOffset g_OrigFollowReset = nullptr;
        FnFollowGroupCount g_FnFollowGroupCount = nullptr;
        FnFollowGroupSlot g_FnFollowGroupSlot = nullptr;
        FnAttackAssignFollowOffset g_OrigAttackAssign = nullptr;
        FnScavengerDoState g_OrigScavengerDoState = nullptr;
        FnTaskDoStuck g_OrigRecycleDoStuck = nullptr;
        FnTaskDoStuck g_OrigUnitDoStuck = nullptr;

        FnGetObj g_FnGetObj = nullptr;
        FnGetTime g_FnGetTime = nullptr;
        FnGetEnemyWithin g_FnGetEnemyWithin = nullptr;
        FnMayHitFriends g_FnMayHitFriends = nullptr;

        // Config values (all default OFF).
        bool g_ConfigRead = false;
        bool g_AttackMoveEnabled = false;
        int g_SquadFormationsRaw = 0;
        float g_SquadFormationSpacing = 22.0f;
        bool g_SquadCombatAiEnabled = false;
        bool g_SquadFocusFireEnabled = false;
        bool g_ScavengerThreatAvoidanceEnabled = false;
        bool g_SmartStuckRecoveryEnabled = false;

        // Live active flags (config + hooks installed + session allowed).
        std::atomic<bool> g_AttackMoveActive{ false };
        std::atomic<int> g_FormationActiveKind{ 0 };
        std::atomic<bool> g_SquadCombatAiActive{ false };
        std::atomic<bool> g_SquadFocusFireActive{ false };
        std::atomic<bool> g_ScavengerThreatActive{ false };
        std::atomic<bool> g_SmartStuckActive{ false };

        std::mutex g_StateMutex;
        P::AttackMoveTable g_AttackMoveTable;
        P::DangerZoneTable g_DangerZones;
        P::ScrapBlacklistTable g_ScrapBlacklist;
        P::StuckEscapeTracker g_StuckTracker;
        FocusFireRecord g_FocusRecords[kMaxFocusRecords] = {};
        AttackerArcRecord g_AttackerRecords[kMaxAttackerRecords] = {};

        volatile long g_LogBudget = 96;

        void LogBudgeted(const wchar_t* fmt, ...)
        {
            if (InterlockedDecrement(&g_LogBudget) < 0)
                return;
            wchar_t buf[512];
            va_list ap;
            va_start(ap, fmt);
            _vsnwprintf_s(buf, _TRUNCATE, fmt, ap);
            va_end(ap);
            Log(L"%s", buf);
        }

        // ---- SEH-safe memory helpers ---------------------------------------

        bool ReadInt(uintptr_t addr, int& out)
        {
            if (addr < 0x10000)
                return false;
            __try
            {
                out = *reinterpret_cast<const int*>(addr);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool ReadU32(uintptr_t addr, uint32_t& out)
        {
            if (addr < 0x10000)
                return false;
            __try
            {
                out = *reinterpret_cast<const uint32_t*>(addr);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool ReadFloat(uintptr_t addr, float& out)
        {
            if (addr < 0x10000)
                return false;
            __try
            {
                out = *reinterpret_cast<const float*>(addr);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool ReadU8(uintptr_t addr, uint8_t& out)
        {
            if (addr < 0x10000)
                return false;
            __try
            {
                out = *reinterpret_cast<const uint8_t*>(addr);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void* ReadPtr(uintptr_t addr)
        {
            if (addr < 0x10000)
                return nullptr;
            __try
            {
                return *reinterpret_cast<void* const*>(addr);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        bool WriteFloat(uintptr_t addr, float val)
        {
            if (addr < 0x10000 || !std::isfinite(val))
                return false;
            __try
            {
                *reinterpret_cast<float*>(addr) = val;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool WriteInt(uintptr_t addr, int val)
        {
            if (addr < 0x10000)
                return false;
            __try
            {
                *reinterpret_cast<int*>(addr) = val;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        float SafeGetTime()
        {
            if (!g_FnGetTime)
                return 0.0f;
            __try
            {
                return g_FnGetTime();
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 0.0f;
            }
        }

        void* SafeGetObj(uint32_t handle)
        {
            if (!g_FnGetObj || handle == 0)
                return nullptr;
            __try
            {
                return g_FnGetObj(handle);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        uint32_t SafeGetHandle(void* obj)
        {
            const auto fn = reinterpret_cast<FnGetHandle>(g_GameObjectGetHandleAddr);
            if (!fn || !obj)
                return 0;
            __try
            {
                return fn(obj);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 0;
            }
        }

        bool ObjectAlive(void* obj)
        {
            if (!obj)
                return false;
            const uintptr_t obj76 = reinterpret_cast<uintptr_t>(
                ReadPtr(reinterpret_cast<uintptr_t>(obj) + ObjectLayout::kGameObjectObj76));
            int flags = 0;
            if (obj76 && ReadInt(obj76 + kObj76FlagsOffset, flags) &&
                (static_cast<uint32_t>(flags) & kObj76DeadFlag) != 0)
            {
                return false;
            }
            return true;
        }

        bool SafeGetPosition(void* obj, float& outX, float& outY, float& outZ)
        {
            if (!obj)
                return false;
            __try
            {
                void* iface = reinterpret_cast<uint8_t*>(obj) + kGameObjectInterfaceOffset;
                void** vtbl = *reinterpret_cast<void***>(iface);
                if (!vtbl || !vtbl[3])
                    return false;
                auto fn = reinterpret_cast<FnGetPosition>(vtbl[3]); // +0x0C
                const float* pos = fn(iface);
                if (!pos)
                    return false;
                outX = pos[0];
                outY = pos[1];
                outZ = pos[2];
                return std::isfinite(outX) && std::isfinite(outZ);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool GetActualTeam(void* obj, int& outTeam)
        {
            if (!obj)
                return false;
            return ReadInt(reinterpret_cast<uintptr_t>(obj) + ObjectLayout::kGameObjectActualTeam, outTeam);
        }

        // Health ratio in [0,1] for focus-fire scoring: the lower of the
        // stored current health and the synced-ratio value (a remote copy's
        // +0x204 stays at max), via the Armory policy helper. Falls back to
        // 1.0 (undamaged) whenever the fields cannot be trusted (#1439).
        float SafeHealthRatio(void* obj)
        {
            if (!obj)
                return 1.0f;
            __try
            {
                const auto* b = static_cast<const uint8_t*>(obj);
                const float current = *reinterpret_cast<const volatile float*>(b + kObjCurHealthOffset);
                const float ratio = *reinterpret_cast<const volatile float*>(b + kObjHealthRatioOffset);
                const float maxHealth = *reinterpret_cast<const volatile float*>(b + kObjMaxHealthOffset);
                if (!std::isfinite(maxHealth) || !(maxHealth > 0.0f) || !std::isfinite(current))
                    return 1.0f;
                const float effective = ArmoryRepairPickHealth(current, ratio, maxHealth);
                return (std::clamp)(effective / maxHealth, 0.0f, 1.0f);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 1.0f;
            }
        }

        // The team's Recycler position from the object list (class label
        // "Recycler"), for the scavenger >75 m-from-base guard (#1452).
        // Snapshot pattern mirrors service_depot.cpp, sized to the object
        // arena so a busy mission does not fail the lookup.
        bool SafeGetTeamRecyclerPosition(int team, float& outX, float& outZ)
        {
            if (!g_ObjectListGlobal || team == 0)
                return false;
            static void* s_objects[kGameObjectArenaSlotCapacity] = {};
            size_t count = 0;
            __try
            {
                const uint8_t* vec = *reinterpret_cast<uint8_t* const*>(g_ObjectListGlobal);
                if (!vec)
                    return false;
                void* const* first = *reinterpret_cast<void* const* const*>(vec);
                void* const* last = *reinterpret_cast<void* const* const*>(vec + 4);
                if (!first || last < first)
                    return false;
                const size_t available = static_cast<size_t>(last - first);
                if (available > _countof(s_objects))
                    return false;
                for (size_t i = 0; i < available; ++i)
                {
                    if (first[i])
                        s_objects[count++] = first[i];
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            for (size_t i = 0; i < count; ++i)
            {
                void* obj = s_objects[i];
                int objTeam = -1;
                if (!obj || !ObjectAlive(obj) || !GetActualTeam(obj, objTeam) || objTeam != team)
                    continue;
                bool isRecycler = false;
                __try
                {
                    const auto* b = static_cast<const uint8_t*>(obj);
                    const void* cls = *reinterpret_cast<void* const*>(b + kObjClassOffset);
                    if (cls)
                    {
                        const char* label = *reinterpret_cast<const char* const*>(
                            static_cast<const uint8_t*>(cls) + kClassLabelOffset);
                        isRecycler = label && _stricmp(label, "Recycler") == 0;
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    isRecycler = false;
                }
                if (!isRecycler)
                    continue;
                float y = 0.0f;
                if (SafeGetPosition(obj, outX, y, outZ))
                    return true;
            }
            return false;
        }

        bool IsPlayerTeam(void* obj)
        {
            const uintptr_t slot = EngineGlobals::UserObjectSlot();
            void* const player = slot ? ReadPtr(slot) : nullptr;
            int team = -1;
            int playerTeam = -2;
            return obj && player && GetActualTeam(obj, team) && GetActualTeam(player, playerTeam) &&
                   team == playerTeam;
        }

        void* SafeGetEnemyWithin(void* craft, float& rangeSqInOut)
        {
            if (!g_FnGetEnemyWithin || !craft)
                return nullptr;
            __try
            {
                return g_FnGetEnemyWithin(craft, &rangeSqInOut);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        bool SafeMayHitFriends(void* craft, float rangeSq)
        {
            if (!g_FnMayHitFriends || !craft)
                return false;
            __try
            {
                return g_FnMayHitFriends(craft, rangeSq, 0.25f, 1.0f);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        VhclControl* GetVhclControl(void* craft)
        {
            if (!craft)
                return nullptr;
            void* vhcl = ReadPtr(reinterpret_cast<uintptr_t>(craft) + kCraftVehicleOffset);
            if (!vhcl)
                return nullptr;
            return reinterpret_cast<VhclControl*>(reinterpret_cast<uint8_t*>(vhcl) + kVehicleControlOffset);
        }

        bool SessionAllowsGameplayAi()
        {
            return IsSinglePlayerSession() || OsVersionHandshake::MpGateLiftActive();
        }

        // ---- 1. Attack-Move hook: OffensiveProcess::ShouldAttack ------------

        uint8_t __fastcall ShouldAttackHook(void* proc, void*, int state)
        {
            if (g_AttackMoveActive.load(std::memory_order_acquire) && proc)
            {
                uint8_t isFriend = 0;
                if (ReadU8(reinterpret_cast<uintptr_t>(proc) + kOffensiveProcIsFriendOffset, isFriend) && isFriend != 0)
                {
                    void* craft = ReadPtr(reinterpret_cast<uintptr_t>(proc) + kOffensiveProcCraftOffset);
                    const uint32_t handle = SafeGetHandle(craft);
                    if (handle != 0)
                    {
                        if (state == kOffensiveStateGoto)
                        {
                            bool marked = false;
                            {
                                std::lock_guard<std::mutex> lock(g_StateMutex);
                                marked = g_AttackMoveTable.IsActive(handle);
                            }
                            if (marked)
                            {
                                // Route friendly GOTO through WAIT's WaitVsAttack test so
                                // OffensiveProcess::DoSubTask enters SUBATTACK and resumes GOTO.
                                return g_OrigShouldAttack(proc, kOffensiveStateWait);
                            }
                        }
                        else if (state == kOffensiveStateWait)
                        {
                            // Arrived at destination (no longer in GOTO): clear Attack-Move tag.
                            int prevState = 0;
                            if (ReadInt(reinterpret_cast<uintptr_t>(proc) + kOffensiveProcPrevStateOffset, prevState) &&
                                prevState == 0)
                            {
                                std::lock_guard<std::mutex> lock(g_StateMutex);
                                g_AttackMoveTable.Clear(handle);
                            }
                        }
                    }
                }
            }
            return g_OrigShouldAttack(proc, state);
        }

        // ---- 2. Squad Focus Fire hook: OffensiveProcess::FindEnemy ----------

        void UpdateFocusRecordLocked(uint32_t craftHandle, int team, float x, float z, uint32_t targetHandle, float now)
        {
            int freeSlot = -1;
            int oldestSlot = 0;
            float oldestTime = g_FocusRecords[0].updatedAt;
            for (size_t i = 0; i < kMaxFocusRecords; ++i)
            {
                auto& r = g_FocusRecords[i];
                if (r.active && (now - r.updatedAt > 6.0f || now < r.updatedAt))
                    r = {};
                if (r.active)
                {
                    if (r.craftHandle == craftHandle)
                    {
                        r.team = team;
                        r.x = x;
                        r.z = z;
                        r.targetHandle = targetHandle;
                        r.updatedAt = now;
                        return;
                    }
                    if (r.updatedAt < oldestTime)
                    {
                        oldestTime = r.updatedAt;
                        oldestSlot = static_cast<int>(i);
                    }
                }
                else if (freeSlot < 0)
                {
                    freeSlot = static_cast<int>(i);
                }
            }
            const int slot = (freeSlot >= 0) ? freeSlot : oldestSlot;
            g_FocusRecords[slot] = { craftHandle, team, x, z, targetHandle, now, true };
        }

        void* __fastcall FindEnemyHook(void* proc, void*, float* rangeSqPtr)
        {
            const float maxRangeSq = (rangeSqPtr && std::isfinite(*rangeSqPtr)) ? *rangeSqPtr : 0.0f;
            void* stockEnemy = g_OrigFindEnemy(proc, rangeSqPtr);
            if (!g_SquadFocusFireActive.load(std::memory_order_acquire) || !proc || !rangeSqPtr || maxRangeSq <= 0.0f)
                return stockEnemy;

            uint8_t isFriend = 0;
            if (!ReadU8(reinterpret_cast<uintptr_t>(proc) + kOffensiveProcIsFriendOffset, isFriend) || isFriend == 0)
                return stockEnemy;

            void* craft = ReadPtr(reinterpret_cast<uintptr_t>(proc) + kOffensiveProcCraftOffset);
            if (!craft || !IsPlayerTeam(craft))
                return stockEnemy;

            const uint32_t craftHandle = SafeGetHandle(craft);
            int myTeam = -1;
            float myX = 0.0f, myY = 0.0f, myZ = 0.0f;
            if (craftHandle == 0 || !GetActualTeam(craft, myTeam) || !SafeGetPosition(craft, myX, myY, myZ))
                return stockEnemy;

            const float now = SafeGetTime();
            void* currentWho2 = ReadPtr(reinterpret_cast<uintptr_t>(proc) + kOffensiveProcWho2Offset);
            const uint32_t currentTargetHandle = SafeGetHandle(currentWho2);

            if (!stockEnemy)
            {
                std::lock_guard<std::mutex> lock(g_StateMutex);
                UpdateFocusRecordLocked(craftHandle, myTeam, myX, myZ, 0, now);
                return nullptr;
            }

            const uint32_t stockHandle = SafeGetHandle(stockEnemy);

            // Snapshot distinct enemy targets currently engaged by nearby same-team squadmates.
            uint32_t candidateHandles[16] = {};
            int candidateCounts[16] = {};
            int candidateCount = 0;
            {
                std::lock_guard<std::mutex> lock(g_StateMutex);
                for (size_t i = 0; i < kMaxFocusRecords; ++i)
                {
                    const auto& r = g_FocusRecords[i];
                    if (!r.active || r.team != myTeam || r.craftHandle == craftHandle || r.targetHandle == 0)
                        continue;
                    if (now - r.updatedAt > 4.0f || now < r.updatedAt)
                        continue;
                    const float dx = r.x - myX;
                    const float dz = r.z - myZ;
                    if (dx * dx + dz * dz > 160.0f * 160.0f)
                        continue;
                    int idx = -1;
                    for (int j = 0; j < candidateCount; ++j)
                    {
                        if (candidateHandles[j] == r.targetHandle)
                        {
                            idx = j;
                            break;
                        }
                    }
                    if (idx >= 0)
                    {
                        candidateCounts[idx] += 1;
                    }
                    else if (candidateCount < 16)
                    {
                        candidateHandles[candidateCount] = r.targetHandle;
                        candidateCounts[candidateCount] = 1;
                        ++candidateCount;
                    }
                }
            }

            // Score stockEnemy first.
            int stockSquadmates = 0;
            for (int j = 0; j < candidateCount; ++j)
            {
                if (candidateHandles[j] == stockHandle)
                {
                    stockSquadmates = candidateCounts[j];
                    break;
                }
            }

            const float stockDistSq = (std::isfinite(*rangeSqPtr) && *rangeSqPtr >= 0.0f) ? *rangeSqPtr : maxRangeSq;
            void* bestEnemy = stockEnemy;
            uint32_t bestHandle = stockHandle;
            float bestDistSq = stockDistSq;
            const float stockHealth = SafeHealthRatio(stockEnemy);
            float bestHealth = stockHealth;
            float bestScore = P::ComputeFocusFireScore(
                stockDistSq, stockHealth, stockSquadmates, stockHandle != 0 && stockHandle == currentTargetHandle);

            // Compare against nearby squadmates' targets that are alive and within our engageRange.
            for (int j = 0; j < candidateCount; ++j)
            {
                if (candidateHandles[j] == stockHandle)
                    continue;
                void* cand = SafeGetObj(candidateHandles[j]);
                if (!cand || !ObjectAlive(cand))
                    continue;
                int candTeam = -1;
                if (!GetActualTeam(cand, candTeam) || candTeam == myTeam || candTeam == 0)
                    continue;
                float cx = 0.0f, cy = 0.0f, cz = 0.0f;
                if (!SafeGetPosition(cand, cx, cy, cz))
                    continue;
                const float dx = cx - myX;
                const float dz = cz - myZ;
                const float distSq = dx * dx + dz * dz;
                if (distSq > maxRangeSq)
                    continue;
                const float candHealth = SafeHealthRatio(cand);
                const float score = P::ComputeFocusFireScore(
                    distSq, candHealth, candidateCounts[j], candidateHandles[j] == currentTargetHandle);
                if (score < bestScore)
                {
                    bestScore = score;
                    bestHealth = candHealth;
                    bestEnemy = cand;
                    bestHandle = candidateHandles[j];
                    bestDistSq = distSq;
                }
            }

            {
                std::lock_guard<std::mutex> lock(g_StateMutex);
                UpdateFocusRecordLocked(craftHandle, myTeam, myX, myZ, bestHandle, now);
            }

            if (bestEnemy != stockEnemy)
            {
                *rangeSqPtr = bestDistSq;
                LogBudgeted(L"[FOCUSFIRE] craft=0x%08X switched stock=0x%08X (health %.2f) -> squadTarget=0x%08X (health %.2f)\n",
                            craftHandle, stockHandle, stockHealth, bestHandle, bestHealth);
            }
            return bestEnemy;
        }

        // ---- 3. Squad Formations hook: FollowTask::ResetOffset --------------

        void __fastcall FollowResetOffsetHook(void* task, void*)
        {
            g_OrigFollowReset(task);
            const P::FormationKind kind = P::ParseFormationKind(g_FormationActiveKind.load(std::memory_order_acquire));
            if (kind == P::FormationKind::Off || !task || !g_FnFollowGroupCount || !g_FnFollowGroupSlot)
                return;

            void* me = ReadPtr(reinterpret_cast<uintptr_t>(task) + kFollowTaskMeOffset);
            if (!me || !IsPlayerTeam(me))
                return;

            void* group = ReadPtr(reinterpret_cast<uintptr_t>(task) + kFollowTaskGroupOffset);
            if (!group)
                return;

            uint32_t count = 0;
            int slot = -1;
            __try
            {
                count = g_FnFollowGroupCount(group);
                slot = g_FnFollowGroupSlot(group, me);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return;
            }
            if (count == 0 || slot < 0)
                return;

            float ox = 0.0f;
            float oz = 0.0f;
            P::ComputeFormationOffset(kind, slot, static_cast<int>(count), g_SquadFormationSpacing, ox, oz);
            WriteFloat(reinterpret_cast<uintptr_t>(task) + kFollowTaskOffsetX, ox);
            WriteFloat(reinterpret_cast<uintptr_t>(task) + kFollowTaskOffsetZ, oz);
        }

        // ---- 4. Squad Combat AI hook: AttackTask::AssignFollowOffset --------

        void __fastcall AttackAssignFollowOffsetHook(void* task, void*)
        {
            g_OrigAttackAssign(task);
            if (!g_SquadCombatAiActive.load(std::memory_order_acquire) || !task)
                return;

            void* me = ReadPtr(reinterpret_cast<uintptr_t>(task) + kAttackTaskMeOffset);
            uint32_t himHandle = 0;
            if (!me || !IsPlayerTeam(me) ||
                !ReadU32(reinterpret_cast<uintptr_t>(task) + kAttackTaskHimHandleOffset, himHandle) ||
                himHandle == 0)
            {
                return;
            }

            const uint32_t myHandle = SafeGetHandle(me);
            if (myHandle == 0)
                return;

            const float now = SafeGetTime();
            int slot = 0;
            int count = 1;
            {
                std::lock_guard<std::mutex> lock(g_StateMutex);
                int freeSlot = -1;
                int oldestSlot = 0;
                float oldestTime = g_AttackerRecords[0].lastSeen;
                bool foundSelf = false;
                for (size_t i = 0; i < kMaxAttackerRecords; ++i)
                {
                    auto& r = g_AttackerRecords[i];
                    if (r.active && (now - r.lastSeen > 5.0f || now < r.lastSeen))
                        r = {};
                    if (r.active)
                    {
                        if (r.craftHandle == myHandle)
                        {
                            r.targetHandle = himHandle;
                            r.lastSeen = now;
                            foundSelf = true;
                        }
                        if (r.lastSeen < oldestTime)
                        {
                            oldestTime = r.lastSeen;
                            oldestSlot = static_cast<int>(i);
                        }
                    }
                    else if (freeSlot < 0)
                    {
                        freeSlot = static_cast<int>(i);
                    }
                }
                if (!foundSelf)
                {
                    const int idx = (freeSlot >= 0) ? freeSlot : oldestSlot;
                    g_AttackerRecords[idx] = { myHandle, himHandle, now, true };
                }

                // Count and rank all active attackers on the same target (deterministic by handle order).
                count = 0;
                slot = 0;
                for (size_t i = 0; i < kMaxAttackerRecords; ++i)
                {
                    const auto& r = g_AttackerRecords[i];
                    if (r.active && r.targetHandle == himHandle)
                    {
                        if (r.craftHandle < myHandle)
                            ++slot;
                        ++count;
                    }
                }
            }

            if (count >= 2)
            {
                float ox = 0.0f;
                float oz = 0.0f;
                P::ComputeAttackArcOffset(slot, count, 32.0f, ox, oz);
                WriteFloat(reinterpret_cast<uintptr_t>(task) + kAttackTaskOffsetX, ox);
                WriteFloat(reinterpret_cast<uintptr_t>(task) + kAttackTaskOffsetZ, oz);
            }
        }

        // ---- 5. Scavenger Threat Avoidance hook: ScavengerProcess::DoState --

        void __fastcall ScavengerDoStateHook(void* proc, void*)
        {
            if (!g_ScavengerThreatActive.load(std::memory_order_acquire) || !proc)
            {
                g_OrigScavengerDoState(proc);
                return;
            }

            int curState = 0;
            ReadInt(reinterpret_cast<uintptr_t>(proc) + kScavengerProcCurStateOffset, curState);
            void* craft = ReadPtr(reinterpret_cast<uintptr_t>(proc) + kScavengerProcCraftOffset);
            void* task = ReadPtr(reinterpret_cast<uintptr_t>(proc) + kScavengerProcTaskOffset);

            uint32_t scrapHandle = 0;
            if (curState == kScavengerStateRecycle && task)
                ReadU32(reinterpret_cast<uintptr_t>(task) + kRecycleTaskScrapHandleOffset, scrapHandle);

            g_OrigScavengerDoState(proc);

            if (curState != kScavengerStateRecycle || !craft || !ObjectAlive(craft))
                return;

            int nextState = 0;
            ReadInt(reinterpret_cast<uintptr_t>(proc) + kScavengerProcNextStateOffset, nextState);

            int myTeam = -1;
            float sx = 0.0f, sy = 0.0f, sz = 0.0f;
            if (!GetActualTeam(craft, myTeam) || !SafeGetPosition(craft, sx, sy, sz))
                return;
            const uint32_t scavHandle = SafeGetHandle(craft);
            const float now = SafeGetTime();

            // If stock decided to RETREAT (scavenger took damage), remember the danger zone
            // and blacklist the scrap it was heading for so it doesn't drive right back.
            if (nextState == kScavengerStateRetreat)
            {
                std::lock_guard<std::mutex> lock(g_StateMutex);
                g_DangerZones.Record(myTeam, sx, sz, 115.0f, now, 55.0f);
                if (scrapHandle != 0)
                {
                    g_ScrapBlacklist.Blacklist(scavHandle, scrapHandle, now, 50.0f);
                    void* scrapObj = SafeGetObj(scrapHandle);
                    float rx = 0.0f, ry = 0.0f, rz = 0.0f;
                    if (scrapObj && SafeGetPosition(scrapObj, rx, ry, rz))
                        g_DangerZones.Record(myTeam, rx, rz, 100.0f, now, 55.0f);
                }
                LogBudgeted(L"[SCAVTHREAT] retreat recorded danger=(%.0f,%.0f) scav=0x%08X scrap=0x%08X\n",
                            sx, sz, scavHandle, scrapHandle);
                return;
            }

            // Proactive threat check: if an enemy is within 100 m of the scavenger while
            // harvesting, record a danger zone and retreat before taking lethal fire.
            // Only when the scavenger is more than 75 m from its team's Recycler:
            // inside base defenses it keeps harvesting instead of abandoning
            // scrap at the Recycler's feet (#1452). With no live Recycler (or
            // when it cannot be found) there is no base to shelter in, so the
            // scavenger retreats as it did before the guard.
            float probeRangeSq = 100.0f * 100.0f;
            void* enemy = SafeGetEnemyWithin(craft, probeRangeSq);
            if (enemy && ObjectAlive(enemy))
            {
                float ex = 0.0f, ey = 0.0f, ez = 0.0f;
                float baseX = 0.0f, baseZ = 0.0f;
                if (SafeGetPosition(enemy, ex, ey, ez) &&
                    (!SafeGetTeamRecyclerPosition(myTeam, baseX, baseZ) ||
                     (sx - baseX) * (sx - baseX) + (sz - baseZ) * (sz - baseZ) > 75.0f * 75.0f))
                {
                    {
                        std::lock_guard<std::mutex> lock(g_StateMutex);
                        g_DangerZones.Record(myTeam, ex, ez, 115.0f, now, 45.0f);
                        if (scrapHandle != 0)
                            g_ScrapBlacklist.Blacklist(scavHandle, scrapHandle, now, 45.0f);
                    }
                    WriteInt(reinterpret_cast<uintptr_t>(proc) + kScavengerProcNextStateOffset, kScavengerStateRetreat);
                    LogBudgeted(L"[SCAVTHREAT] proactive retreat scav=0x%08X enemy=(%.0f,%.0f) dist=%.0f\n",
                                scavHandle, ex, ez, std::sqrt((std::max)(probeRangeSq, 0.0f)));
                }
            }
        }

        // ---- 6. Smart Stuck Recovery hooks: RecycleTask / UnitTask DoStuck --

        void ApplySmartStuckEscape(void* task, size_t stuckStateOff, size_t meOff, bool isRecycleTask)
        {
            if (!g_SmartStuckActive.load(std::memory_order_acquire) || !task)
                return;

            int stuckState = 0;
            if (!ReadInt(reinterpret_cast<uintptr_t>(task) + stuckStateOff, stuckState) || stuckState != 10)
                return;

            void* me = ReadPtr(reinterpret_cast<uintptr_t>(task) + meOff);
            if (!me)
                return;
            const uint32_t handle = SafeGetHandle(me);
            if (handle == 0)
                return;

            uint32_t scrapHandle = 0;
            if (isRecycleTask)
                ReadU32(reinterpret_cast<uintptr_t>(task) + kRecycleTaskScrapHandleOffset, scrapHandle);

            const float now = SafeGetTime();
            P::StuckEscapeControl esc = {};
            {
                std::lock_guard<std::mutex> lock(g_StateMutex);
                esc = g_StuckTracker.ComputeEscape(handle, scrapHandle, now);
                if (isRecycleTask && esc.abandonScrap && scrapHandle != 0)
                    g_ScrapBlacklist.Blacklist(handle, scrapHandle, now, 45.0f);
            }

            VhclControl* ctrl = GetVhclControl(me);
            if (ctrl)
            {
                WriteFloat(reinterpret_cast<uintptr_t>(&ctrl->steer), esc.steer);
                WriteFloat(reinterpret_cast<uintptr_t>(&ctrl->strafe), esc.strafe);
                WriteFloat(reinterpret_cast<uintptr_t>(&ctrl->braccel), esc.braccel);
            }

            if (isRecycleTask && esc.abandonScrap && scrapHandle != 0)
            {
                // Return RecycleTask to state 0 (LOOKING_FOR_SCRAP) so it picks a reachable piece.
                WriteInt(reinterpret_cast<uintptr_t>(task) + kRecycleTaskNextStateOffset, 0);
                LogBudgeted(L"[STUCK] scav=0x%08X abandoned wedged scrap=0x%08X after %d episodes\n",
                            handle, scrapHandle, esc.episodeCount);
            }
        }

        void __fastcall RecycleDoStuckHook(void* task, void*)
        {
            g_OrigRecycleDoStuck(task);
            ApplySmartStuckEscape(task, kRecycleTaskStuckStateOffset, kRecycleTaskMeOffset, true);
        }

        void __fastcall UnitDoStuckHook(void* task, void*)
        {
            g_OrigUnitDoStuck(task);
            ApplySmartStuckEscape(task, kUnitTaskStuckStateOffset, kUnitTaskMeOffset, false);
        }

        // ---- Config & installation ------------------------------------------

        bool ReadBoolConfig(const char* section, const char* key, bool fallback)
        {
            bool val = fallback;
            return TryGetUserConfigBool(section, key, val) ? val : fallback;
        }

        int ReadIntConfig(const char* section, const char* key, int fallback)
        {
            std::string raw;
            if (!TryGetUserConfigString(section, key, raw))
                return fallback;
            raw = TrimAsciiCopy(raw);
            if (raw.empty())
                return fallback;
            char* end = nullptr;
            const long v = std::strtol(raw.c_str(), &end, 10);
            return (end && end != raw.c_str()) ? static_cast<int>(v) : fallback;
        }

        void ReadConfig()
        {
            g_AttackMoveEnabled = ReadBoolConfig("Gameplay", "RtsAttackMove", false);
            g_SquadFormationsRaw = ReadIntConfig("Gameplay", "SquadFormations", 0);
            g_SquadFormationSpacing = static_cast<float>(ReadIntConfig("Gameplay", "SquadFormationSpacing", 22));
            if (g_SquadFormationSpacing < 10.0f || g_SquadFormationSpacing > 60.0f)
                g_SquadFormationSpacing = 22.0f;
            g_SquadCombatAiEnabled = ReadBoolConfig("Gameplay", "SquadCombatAi", false);
            g_SquadFocusFireEnabled = ReadBoolConfig("Gameplay", "SquadFocusFire", false);
            g_ScavengerThreatAvoidanceEnabled = ReadBoolConfig("Gameplay", "ScavengerThreatAvoidance", false);
            g_SmartStuckRecoveryEnabled = ReadBoolConfig("Gameplay", "SmartStuckRecovery", false);
            g_ConfigRead = true;
        }

        bool BindRow(const char* name, uint32_t& outAddr)
        {
            if (outAddr != 0)
                return true;
            uint32_t addr = 0;
            if (HookEngine::ResolveEngineAddress(name, addr) == HookEngine::EngineAddressStatus::Bound && addr != 0)
            {
                outAddr = addr;
                return true;
            }
            return false;
        }

        template <typename FnT>
        bool InstallDetourChecked(const char* tag,
                                  const char* optionKey,
                                  uint32_t targetAddr,
                                  const uint8_t* expected,
                                  size_t len,
                                  void* detourFn,
                                  InlineDetour32& slot,
                                  FnT& origOut)
        {
            if (origOut != nullptr)
                return true;
            if (targetAddr == 0)
                return false;
            if (std::memcmp(reinterpret_cast<const void*>(targetAddr), expected, len) != 0)
            {
                Log(L"[MODERNRTS] %hs prologue mismatch at 0x%08X; failing closed\n", tag, targetAddr);
                if (optionKey)
                    MarkOptionHookFailed(optionKey, "Unavailable: hook prologue did not match this game build.");
                return false;
            }
            if (!InstallInlineDetour32(slot, static_cast<uintptr_t>(targetAddr), detourFn, len, expected, len, BZROpenShim::PublishTrampolineSlot(origOut)))
            {
                Log(L"[MODERNRTS] %hs detour install failed at 0x%08X\n", tag, targetAddr);
                if (optionKey)
                    MarkOptionHookFailed(optionKey, "Unavailable: hook install failed on this game build.");
                return false;
            }
            origOut = reinterpret_cast<FnT>(slot.trampoline);
            Log(L"[MODERNRTS] installed %hs at 0x%08X -> trampoline 0x%08X\n",
                tag, targetAddr, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(slot.trampoline)));
            return true;
        }
    } // namespace

    void ReloadModernRtsAiConfig()
    {
        ReadConfig();
        RefreshModernRtsAiState();
    }

    void InstallModernRtsAiHooksIfPossible()
    {
        static bool s_attempted = false;
        if (s_attempted)
            return;
        if (!g_ConfigRead)
            ReadConfig();

        // Bind shared helpers first.
        BindRow("GameObjectHandleGetObj", g_GetObjAddr);
        BindRow("GetGameTime", g_GetTimeAddr);
        BindRow("AiFireBlockHelperGetEnemyWithin", g_GetEnemyWithinAddr);
        BindRow("AiFireBlockHelperMayHitFriends", g_MayHitFriendsAddr);
        BindRow("CommandMenuUnitBranchInput", g_MultiAddr);
        g_ObjectListGlobal = HookEngine::ResolveNamedAddress("GameObject::objectList");

        g_FnGetObj = reinterpret_cast<FnGetObj>(g_GetObjAddr);
        g_FnGetTime = reinterpret_cast<FnGetTime>(g_GetTimeAddr);
        g_FnGetEnemyWithin = reinterpret_cast<FnGetEnemyWithin>(g_GetEnemyWithinAddr);
        g_FnMayHitFriends = reinterpret_cast<FnMayHitFriends>(g_MayHitFriendsAddr);

        // Bind and install each independent subsystem hook (fail-closed per subsystem).
        if (BindRow("OffensiveProcessShouldAttack", g_ShouldAttackAddr))
        {
            InstallDetourChecked("OffensiveProcess::ShouldAttack", "RtsAttackMove",
                                 g_ShouldAttackAddr, kExpectedShouldAttack, kShouldAttackDetourLen,
                                 reinterpret_cast<void*>(&ShouldAttackHook), g_ShouldAttackDetour, g_OrigShouldAttack);
        }

        if (BindRow("OffensiveProcessFindEnemy", g_FindEnemyAddr))
        {
            InstallDetourChecked("OffensiveProcess::FindEnemy", "SquadFocusFire",
                                 g_FindEnemyAddr, kExpectedFindEnemy, kFindEnemyDetourLen,
                                 reinterpret_cast<void*>(&FindEnemyHook), g_FindEnemyDetour, g_OrigFindEnemy);
        }

        if (BindRow("FollowTaskResetOffset", g_FollowResetAddr) &&
            BindRow("FollowGroupGetFollowCount", g_FollowGroupCountAddr) &&
            BindRow("FollowGroupGetSlot", g_FollowGroupSlotAddr))
        {
            g_FnFollowGroupCount = reinterpret_cast<FnFollowGroupCount>(g_FollowGroupCountAddr);
            g_FnFollowGroupSlot = reinterpret_cast<FnFollowGroupSlot>(g_FollowGroupSlotAddr);
            InstallDetourChecked("FollowTask::ResetOffset", "SquadFormations",
                                 g_FollowResetAddr, kExpectedFollowReset, kFollowResetDetourLen,
                                 reinterpret_cast<void*>(&FollowResetOffsetHook), g_FollowResetDetour, g_OrigFollowReset);
        }

        if (BindRow("AttackTaskAssignFollowOffset", g_AttackAssignAddr))
        {
            InstallDetourChecked("AttackTask::AssignFollowOffset", "SquadCombatAi",
                                 g_AttackAssignAddr, kExpectedAttackAssign, kAttackAssignDetourLen,
                                 reinterpret_cast<void*>(&AttackAssignFollowOffsetHook), g_AttackAssignDetour, g_OrigAttackAssign);
        }

        if (BindRow("ScavengerProcessDoState", g_ScavengerDoStateAddr))
        {
            InstallDetourChecked("ScavengerProcess::DoState", "ScavengerThreatAvoidance",
                                 g_ScavengerDoStateAddr, kExpectedScavengerDoState, kScavengerDoStateDetourLen,
                                 reinterpret_cast<void*>(&ScavengerDoStateHook), g_ScavengerDoStateDetour, g_OrigScavengerDoState);
        }

        if (BindRow("RecycleTaskDoStuck", g_RecycleDoStuckAddr))
        {
            InstallDetourChecked("RecycleTask::DoStuck", "SmartStuckRecovery",
                                 g_RecycleDoStuckAddr, kExpectedRecycleDoStuck, kRecycleDoStuckDetourLen,
                                 reinterpret_cast<void*>(&RecycleDoStuckHook), g_RecycleDoStuckDetour, g_OrigRecycleDoStuck);
        }

        if (BindRow("UnitTaskDoStuck", g_UnitDoStuckAddr))
        {
            InstallDetourChecked("UnitTask::DoStuck", "SmartStuckRecovery",
                                 g_UnitDoStuckAddr, kExpectedUnitDoStuck, kUnitDoStuckDetourLen,
                                 reinterpret_cast<void*>(&UnitDoStuckHook), g_UnitDoStuckDetour, g_OrigUnitDoStuck);
        }

        s_attempted = true;
        RefreshModernRtsAiState();
    }

    void RefreshModernRtsAiState()
    {
        if (!g_ConfigRead)
            ReadConfig();

        const bool allowed = SessionAllowsGameplayAi();

        const bool wantAttackMove = g_AttackMoveEnabled && (g_OrigShouldAttack != nullptr) && allowed;
        const int wantFormation = (g_OrigFollowReset != nullptr && allowed)
                                      ? static_cast<int>(P::ParseFormationKind(g_SquadFormationsRaw))
                                      : 0;
        const bool wantSquadCombat = g_SquadCombatAiEnabled && (g_OrigAttackAssign != nullptr) && allowed;
        const bool wantFocusFire = g_SquadFocusFireEnabled && (g_OrigFindEnemy != nullptr) && allowed;
        const bool wantScavThreat = g_ScavengerThreatAvoidanceEnabled && (g_OrigScavengerDoState != nullptr) && allowed;
        const bool wantSmartStuck = g_SmartStuckRecoveryEnabled &&
                                    (g_OrigRecycleDoStuck != nullptr || g_OrigUnitDoStuck != nullptr) && allowed;

        g_AttackMoveActive.store(wantAttackMove, std::memory_order_release);
        g_FormationActiveKind.store(wantFormation, std::memory_order_release);
        g_SquadCombatAiActive.store(wantSquadCombat, std::memory_order_release);
        g_SquadFocusFireActive.store(wantFocusFire, std::memory_order_release);
        g_ScavengerThreatActive.store(wantScavThreat, std::memory_order_release);
        g_SmartStuckActive.store(wantSmartStuck, std::memory_order_release);

        if (!wantAttackMove)
        {
            std::lock_guard<std::mutex> lock(g_StateMutex);
            g_AttackMoveTable.ClearAll();
        }
    }

    void ResetModernRtsAi()
    {
        {
            std::lock_guard<std::mutex> lock(g_StateMutex);
            g_AttackMoveTable.ClearAll();
            g_DangerZones.Clear();
            g_ScrapBlacklist.Clear();
            g_StuckTracker.Clear();
            for (auto& r : g_FocusRecords)
                r = {};
            for (auto& r : g_AttackerRecords)
                r = {};
        }
        g_LogBudget = 96;
        RefreshModernRtsAiState();
    }

    // ---- Public integration points -----------------------------------------

    bool IsRtsAttackMoveActive()
    {
        return g_AttackMoveActive.load(std::memory_order_acquire);
    }

    bool IsRtsAttackMoveModifierHeld()
    {
        if (!g_AttackMoveActive.load(std::memory_order_acquire))
            return false;
        uint8_t multi = 0;
        if (g_MultiAddr != 0 && ReadU8(g_MultiAddr, multi) && multi != 0)
            return true;
        return (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    }

    void MarkUnitsAttackMove(const uint32_t* handles, int count)
    {
        if (!handles || count <= 0 || !g_AttackMoveActive.load(std::memory_order_acquire))
            return;
        const float now = SafeGetTime();
        std::lock_guard<std::mutex> lock(g_StateMutex);
        g_AttackMoveTable.PruneStale(now);
        for (int i = 0; i < count; ++i)
        {
            if (handles[i] != 0)
                g_AttackMoveTable.Mark(handles[i], now);
        }
        LogBudgeted(L"[ATTACKMOVE] marked %d unit(s) (active=%u)\n", count, static_cast<unsigned>(g_AttackMoveTable.Count()));
    }

    void ClearUnitsAttackMove(const uint32_t* handles, int count)
    {
        if (!handles || count <= 0)
            return;
        std::lock_guard<std::mutex> lock(g_StateMutex);
        for (int i = 0; i < count; ++i)
            g_AttackMoveTable.Clear(handles[i]);
    }

    const char* FormatRtsAttackMoveLabel(bool queueHeld, const char* stockLabel)
    {
        static char s_buf[64] = {};
        const char* prefix = "Queue";
        const char* amText = "Attack-Move";
        try
        {
            const char* const p = ShimText("openshim_ui:rts_order_queue_prefix", "Queue");
            if (p && p[0])
                prefix = p;
            const char* const a = ShimText("openshim_ui:rts_attack_move_label", "Attack-Move");
            if (a && a[0])
                amText = a;
        }
        catch (...)
        {
        }
        return P::FormatAttackMoveLabel(queueHeld, prefix, amText, s_buf, sizeof(s_buf)) ? s_buf : stockLabel;
    }

    bool IsSquadGroupMoveFanoutActive()
    {
        return P::ParseFormationKind(g_FormationActiveKind.load(std::memory_order_acquire)) != P::FormationKind::Off;
    }

    bool TryComputeSquadGroupMoveOffset(int slot,
                                        int count,
                                        float dirX,
                                        float dirZ,
                                        float& outDx,
                                        float& outDz)
    {
        const P::FormationKind kind = P::ParseFormationKind(g_FormationActiveKind.load(std::memory_order_acquire));
        if (kind == P::FormationKind::Off || count <= 1)
            return false;
        P::ComputeGroupMoveWorldOffset(kind, slot, count, g_SquadFormationSpacing, dirX, dirZ, outDx, outDz);
        return true;
    }

    void ApplySquadFriendlyFireFlankStep(void* attackTask)
    {
        if (!g_SquadCombatAiActive.load(std::memory_order_acquire) || !attackTask)
            return;
        void* me = ReadPtr(reinterpret_cast<uintptr_t>(attackTask) + kAttackTaskMeOffset);
        if (!me || !IsPlayerTeam(me))
            return;
        float targetDistSq = 0.0f;
        if (!ReadFloat(reinterpret_cast<uintptr_t>(attackTask) + kAttackTaskTargetDistSqOffset, targetDistSq) ||
            targetDistSq <= 1.0f)
        {
            return;
        }
        if (!SafeMayHitFriends(me, targetDistSq))
            return;

        const uint32_t handle = SafeGetHandle(me);
        if (handle == 0)
            return;
        const float now = SafeGetTime();
        const int phase = static_cast<int>(now * 0.25f); // flip side only every 4s if still blocked
        const float dir = P::ComputeFlankStrafeDirection(handle, phase);
        VhclControl* ctrl = GetVhclControl(me);
        if (ctrl)
            WriteFloat(reinterpret_cast<uintptr_t>(&ctrl->strafe), dir * 0.75f);
    }

    bool ApplyScavengerScrapThreatAndBlacklist(void* craft,
                                               void* candidateObject,
                                               float candidateX,
                                               float candidateZ,
                                               float currentScore,
                                               float& outScore)
    {
        const bool threatOn = g_ScavengerThreatActive.load(std::memory_order_acquire);
        const bool stuckOn = g_SmartStuckActive.load(std::memory_order_acquire);
        if ((!threatOn && !stuckOn) || !craft || !candidateObject)
            return false;

        const uint32_t scavHandle = SafeGetHandle(craft);
        const uint32_t scrapHandle = SafeGetHandle(candidateObject);
        const float now = SafeGetTime();

        {
            std::lock_guard<std::mutex> lock(g_StateMutex);
            if (scavHandle != 0 && scrapHandle != 0 && g_ScrapBlacklist.IsBlacklisted(scavHandle, scrapHandle, now))
            {
                outScore = P::kThreatHardRejectScore;
                return true;
            }
            if (threatOn)
            {
                int myTeam = -1;
                if (GetActualTeam(craft, myTeam) && g_DangerZones.IsPointInDanger(myTeam, candidateX, candidateZ, now))
                {
                    outScore = currentScore + 250000.0f; // +500m equivalent penalty (still fallback if no safe scrap)
                    return true;
                }
            }
        }
        return false;
    }
} // namespace BZROpenShim::Hooks
