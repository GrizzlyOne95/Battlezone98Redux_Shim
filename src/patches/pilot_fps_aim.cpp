// pilot_fps_aim.cpp
// BZR Open Shim - direct mouse aim while the player is on foot (issue #1619).
// [Gameplay] PilotFpsAim, default OFF; single player, or a network game whose
// host lifted the gates (MpGateLiftActive). Kill switch
// OPENSHIM_DISABLE_PILOT_FPS_AIM. Read once at startup.
//
// What stock does and what the option changes is in
// include/pilot_fps_aim_policy.h. Two vtable-slot wrappers carry it:
//
// 1. UserProcess::Execute (rows UserProcessVtable slot 7, UserProcessExecute;
//    thiscall, no stack arguments, plain ret at 0x0060B64B). While the
//    process's owner ([process+0x0C]) is the local player's Person, the
//    engine's own smoothing-bypass flag (row ControlSmoothingBypassFlag, the
//    flag Docs/control-smoothing.md describes) is set for that one call and
//    put back after it. The flag has no reader outside this function (ten
//    tests, 0x0060AEC5 .. 0x0060B50C) and no writer but SetPlatform, so
//    vehicles keep whatever [General] DisableControlSmoothing chose.
//
// 2. Person::Simulate (rows PersonVtable slot 15, PersonSimulate; thiscall,
//    ret 4, float dt). For that same Person, on a frame its UserProcess ran:
//      omega.y (+0x13C) = omegaSpin * steer      (the yaw rate, set outright)
//      alpha.y (+0x154) = 0
//    and alphaSteer is zeroed in the class's three parameter blocks for the
//    duration of the call, then restored. Stock computes
//      alpha.y = clamp(steer - omega.y / omega, -1, 1) * alphaSteer
//    at 0x0059E8A7 / 0x0059F07D / 0x0059F54D (one per movement branch) and
//    integrates omega += alpha * dt around its rotation step, so with
//    alphaSteer 0 it rotates the body by exactly omega.y * dt, with its own
//    sign and axis conventions. The class blocks are shared with AI pilots
//    of the same class; they are only changed while the player's own
//    Simulate call runs (the simulation is single-threaded).
//
// Fields, read the way stock reads them (GOG 2.2.301 disassembly):
//   process +0x0C         owner GameObject (0x0060A4A1);
//   person  +0x230        controls; steer float at +0xC4 (0x0059D68E, the
//                         same slot UserProcess::Execute writes);
//   person  +0xF8         PersonClass (0x0059E430);
//   person  +0x228        crouch state, 0 = standing (0x0059E452);
//   class   +0x328        parameter blocks, 3 x 0x34 bytes (0x0059E43D);
//   block   +0x24 / +0x2C omegaSpin / alphaSteer (0x0059E516 / 0x0059E53C).
// The unclamped steer is the analog sink's current value: NextInputs
// (0x006210A0) walks the analog map (row AnalogControlMap, 0x84-byte
// entries, sink pointer at +0x18, count in row AnalogControlCount), clamps
// a copy of sink+0x1C to +-0x10000 at 0x006214AD, remaps it with the sink's
// range (+0x08), minimum (+0x0C) and shift (+0x14) at 0x006214E7-0x00621515
// and stores the result through the sink's first field. The sink whose
// target is the steer axis (resolve UserInput::SteerAxis) is the one read
// here, and only while that remap is the identity, so the unclamped value
// is in steer units.
//
// GameObject::Simulate calls slot 15 once per frame in single player and up
// to five times (sub-steps, loop at 0x004DEF8C) in a network game; every
// call of a frame is driven.
#include "pilot_fps_aim_policy.h"

#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "engine_globals.h"
#include "hook_engine.h"
#include "os_version_handshake.h"
#include "patcher.h"
#include "person_velocity_clamp.h"
#include "shim_log.h"

#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <cstring>

namespace BZROpenShim::Hooks
{
    namespace
    {
        namespace Policy = PilotFpsAimPolicy;

        using FnExecute = void(__thiscall*)(void* process);
        using FnSimulate = void(__thiscall*)(void* person, float dt);

        constexpr char kKillSwitch[] = "OPENSHIM_DISABLE_PILOT_FPS_AIM";
        constexpr char kVelocityClampKillSwitch[] = "OPENSHIM_DISABLE_PERSON_VELOCITY_CLAMP";
        constexpr size_t kExecuteSlot = 7;
        constexpr size_t kSimulateSlot = 15;

        constexpr size_t kProcessOwnerOffset = 0x0C;
        constexpr size_t kPersonClassOffset = 0xF8;
        constexpr size_t kPersonCrouchStateOffset = 0x228;
        constexpr size_t kPersonControlsOffset = 0x230;
        constexpr size_t kPersonOmegaYOffset = 0x13C;
        constexpr size_t kPersonAlphaYOffset = 0x154;
        constexpr size_t kControlsSteerOffset = 0xC4;
        constexpr size_t kClassBlocksOffset = 0x328;
        constexpr size_t kBlockSize = 0x34;
        constexpr size_t kBlockOmegaSpinOffset = 0x24;
        constexpr size_t kBlockAlphaSteerOffset = 0x2C;

        constexpr size_t kAnalogMapStride = 0x84;
        constexpr size_t kAnalogMapSinkOffset = 0x18;
        constexpr size_t kSinkTargetOffset = 0x00;
        constexpr size_t kSinkRangeOffset = 0x08;
        constexpr size_t kSinkMinOffset = 0x0C;
        constexpr size_t kSinkShiftOffset = 0x14;
        constexpr size_t kSinkCurrentOffset = 0x1C;
        // Stock refuses a 21st analog binding (cmp count,0x14 at 0x0061EB83).
        constexpr int kAnalogMapCapacity = 20;

        uint32_t g_UserProcessVtableAddr = 0;
        uint32_t g_UserProcessExecuteAddr = 0;
        uint32_t g_PersonVtableAddr = 0;
        uint32_t g_PersonSimulateAddr = 0;
        uint32_t g_BypassFlagAddr = 0;
        uint32_t g_AnalogMapAddr = 0;
        uint32_t g_AnalogCountAddr = 0;
        uint32_t g_SteerAxisAddr = 0;
        FnExecute g_StockExecute = nullptr;
        FnSimulate g_StockSimulate = nullptr;

        // Set once at startup, before the UserProcess slot is written; false
        // after any failed check, so the wrappers (if ever reached) run stock.
        bool g_Enabled = false;
        // Always-on Person::Simulate velocity clamp (#1974), unless disabled by
        // OPENSHIM_DISABLE_PERSON_VELOCITY_CLAMP. Shares PersonVtable slot 15
        // cleanly with PilotFpsAim so both features never fight over the slot.
        std::atomic<bool> g_VelocityClampEnabled{ false };
        volatile LONG g_VelocityClampLogBudget = 16;

        // Simulation thread only. g_DrivenPerson: the Person whose
        // UserProcess ran this frame with the easing bypassed; g_DriveCalls:
        // how many more of its Simulate calls that covers. g_LastDriven: the
        // Person last driven, until its first undriven Simulate. Both
        // pointers are only compared, never dereferenced.
        void* g_DrivenPerson = nullptr;
        int g_DriveCalls = 0;
        void* g_LastDriven = nullptr;
        bool g_WasDriving = false;
        volatile LONG g_LogBudget = 12;

        bool SessionActive()
        {
            Policy::Session s;
            s.optionOn = g_Enabled;
            if (!s.optionOn)
                return false;
            s.singlePlayer = IsSinglePlayerSession();
            s.mpGateLift = !s.singlePlayer && OsVersionHandshake::MpGateLiftActive();
            return Policy::Active(s);
        }

        void* ReadSlot(uintptr_t slot)
        {
            __try
            {
                return *reinterpret_cast<void* const*>(slot);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        // The local player's Person that `process` controls, or null.
        void* UserPilotOf(void* process)
        {
            __try
            {
                void* const owner =
                    *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(process) + kProcessOwnerOffset);
                if (!owner)
                    return nullptr;
                if (*reinterpret_cast<const uint32_t*>(owner) != g_PersonVtableAddr)
                    return nullptr;
                const uintptr_t userSlot = EngineGlobals::UserObjectSlot();
                if (!userSlot || *reinterpret_cast<void* const*>(userSlot) != owner)
                    return nullptr;
                return owner;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        void ExecuteUnsmoothed(void* process)
        {
            auto* const flag = reinterpret_cast<volatile LONG*>(static_cast<uintptr_t>(g_BypassFlagAddr));
            const LONG saved = *flag;
            *flag = 1;
            __try
            {
                g_StockExecute(process);
            }
            __finally
            {
                *flag = saved;
            }
        }

        void __fastcall UserProcessExecuteHook(void* process, void* /*edx*/)
        {
            void* const pilot = SessionActive() ? UserPilotOf(process) : nullptr;
            if (!pilot)
            {
                g_DrivenPerson = nullptr;
                g_DriveCalls = 0;
                g_WasDriving = false;
                g_StockExecute(process);
                return;
            }
            ExecuteUnsmoothed(process);
            g_DrivenPerson = pilot;
            g_DriveCalls = Policy::kMaxSimulateCallsPerFrame;
        }

        // The steer axis before NextInputs clamps it, 1.0 = the clamp.
        bool ReadRawSteer(float& out)
        {
            __try
            {
                const int count = *reinterpret_cast<const int*>(static_cast<uintptr_t>(g_AnalogCountAddr));
                if (count <= 0 || count > kAnalogMapCapacity)
                    return false;
                const auto* entry = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(g_AnalogMapAddr));
                for (int i = 0; i < count; ++i, entry += kAnalogMapStride)
                {
                    const auto* sink = *reinterpret_cast<const uint8_t* const*>(entry + kAnalogMapSinkOffset);
                    if (!sink)
                        continue;
                    if (*reinterpret_cast<const uint32_t*>(sink + kSinkTargetOffset) != g_SteerAxisAddr)
                        continue;
                    const int range = *reinterpret_cast<const int*>(sink + kSinkRangeOffset);
                    const int minimum = *reinterpret_cast<const int*>(sink + kSinkMinOffset);
                    const int shift = *reinterpret_cast<const signed char*>(sink + kSinkShiftOffset);
                    if (!Policy::SinkStoresValueUnchanged(range, minimum, shift))
                        return false;
                    out = static_cast<float>(*reinterpret_cast<const int*>(sink + kSinkCurrentOffset)) /
                          static_cast<float>(Policy::kAxisClamp);
                    return true;
                }
                return false;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        struct Drive
        {
            float* alphaSteer[Policy::kBlockCount] = {};
            float savedAlphaSteer[Policy::kBlockCount] = {};
            size_t saved = 0;
            float* omegaY = nullptr;
            float* alphaY = nullptr;
            float yawRate = 0.0f;
            float omegaSpin = 0.0f;
            bool rawValid = false;
        };

        // Reads the Person and decides; writes nothing. On true `d` names
        // what SimulateDriven changes.
        bool PlanDrive(void* person, Drive& d)
        {
            __try
            {
                auto* const p = static_cast<uint8_t*>(person);
                const uintptr_t userSlot = EngineGlobals::UserObjectSlot();
                Policy::YawQuery q;
                q.active = SessionActive();
                q.isUserPilot = userSlot && *reinterpret_cast<void* const*>(userSlot) == person;
                q.userDriven = true;
                if (!q.active || !q.isUserPilot)
                    return false;

                const auto* controls = *reinterpret_cast<const uint8_t* const*>(p + kPersonControlsOffset);
                auto* const cls = *reinterpret_cast<uint8_t* const*>(p + kPersonClassOffset);
                if (!controls || !cls)
                    return false;
                int crouchState = 0;
                std::memcpy(&crouchState, p + kPersonCrouchStateOffset, sizeof(crouchState));
                std::memcpy(&q.controlSteer, controls + kControlsSteerOffset, sizeof(q.controlSteer));
                q.rawValid = ReadRawSteer(q.rawSteer);

                uint8_t* const blocks = cls + kClassBlocksOffset;
                std::memcpy(&q.omegaSpin,
                            blocks + Policy::SensitivityBlock(crouchState) * kBlockSize + kBlockOmegaSpinOffset,
                            sizeof(q.omegaSpin));

                const Policy::YawResult r = Policy::Decide(q);
                if (!r.drive)
                    return false;

                for (size_t i = 0; i < Policy::kBlockCount; ++i)
                    d.alphaSteer[i] = reinterpret_cast<float*>(blocks + i * kBlockSize + kBlockAlphaSteerOffset);
                d.omegaY = reinterpret_cast<float*>(p + kPersonOmegaYOffset);
                d.alphaY = reinterpret_cast<float*>(p + kPersonAlphaYOffset);
                d.yawRate = r.yawRate;
                d.omegaSpin = q.omegaSpin;
                d.rawValid = q.rawValid;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Every write happens inside the guarded block, so alphaSteer is put
        // back whatever happens after the first one.
        void SimulateDriven(void* person, float dt, Drive& d)
        {
            __try
            {
                for (size_t i = 0; i < Policy::kBlockCount; ++i)
                {
                    d.savedAlphaSteer[i] = *d.alphaSteer[i];
                    d.saved = i + 1;
                    *d.alphaSteer[i] = 0.0f;
                }
                *d.omegaY = d.yawRate;
                *d.alphaY = 0.0f;
                g_StockSimulate(person, dt);
            }
            __finally
            {
                // The class outlives the Person even when Simulate deletes it.
                for (size_t i = 0; i < d.saved; ++i)
                    *d.alphaSteer[i] = d.savedAlphaSteer[i];
            }
        }

        // First undriven Simulate of the pilot last driven: bring a yaw rate
        // left above the stock cap back inside it.
        void ReleaseYaw(void* person)
        {
            __try
            {
                auto* const p = static_cast<uint8_t*>(person);
                const auto* cls = *reinterpret_cast<const uint8_t* const*>(p + kPersonClassOffset);
                if (!cls)
                    return;
                float omegaSpin = 0.0f;
                std::memcpy(&omegaSpin,
                            cls + kClassBlocksOffset + Policy::kBlockWalk * kBlockSize + kBlockOmegaSpinOffset,
                            sizeof(omegaSpin));
                auto* const omegaY = reinterpret_cast<float*>(p + kPersonOmegaYOffset);
                *omegaY = Policy::ReleasedYawRate(*omegaY, omegaSpin);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        void ClampPersonVelocityBeforeStep(void* person)
        {
            namespace Clamp = PersonVelocityClamp;
            Clamp::Result r;
            __try
            {
                auto* const p = static_cast<uint8_t*>(person);
                float velocity[3] = {};
                float speed = 0.0f;
                float invSpeed = 0.0f;
                std::memcpy(velocity, p + Clamp::kVelocityOffset, sizeof(velocity));
                std::memcpy(&speed, p + Clamp::kSpeedOffset, sizeof(speed));
                std::memcpy(&invSpeed, p + Clamp::kInvSpeedOffset, sizeof(invSpeed));

                r = Clamp::ClampVelocity(velocity, speed, invSpeed);
                if (r.modified)
                {
                    std::memcpy(p + Clamp::kVelocityOffset, velocity, sizeof(velocity));
                    std::memcpy(p + Clamp::kSpeedOffset, &speed, sizeof(speed));
                    std::memcpy(p + Clamp::kInvSpeedOffset, &invSpeed, sizeof(invSpeed));
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return;
            }

            if (r.action != Clamp::Action::None && InterlockedDecrement(&g_VelocityClampLogBudget) >= 0)
            {
                char odf[16] = {};
                if (!TryGetCraftOdfName(person, odf, sizeof(odf)) || !odf[0])
                    std::strcpy(odf, "?");
                if (r.action == Clamp::Action::ZeroedNonFinite)
                {
                    LogShimA(LogLevel::Warn, "PILOTSPEED",
                             "Person 0x%08X (odf=%s): non-finite velocity before step; zeroed",
                             static_cast<unsigned>(reinterpret_cast<uintptr_t>(person)), odf);
                }
                else
                {
                    LogShimA(LogLevel::Warn, "PILOTSPEED",
                             "Person 0x%08X (odf=%s): speed %.1f m/s clamped to %.0f m/s before step",
                             static_cast<unsigned>(reinterpret_cast<uintptr_t>(person)), odf,
                             r.originalSpeed, static_cast<double>(Clamp::kMaxSpeed));
                }
            }
        }

        void __fastcall PersonSimulateHook(void* person, void* /*edx*/, float dt)
        {
            if (g_VelocityClampEnabled.load(std::memory_order_acquire) && person)
                ClampPersonVelocityBeforeStep(person);
            if (person == g_DrivenPerson && g_DriveCalls > 0)
            {
                --g_DriveCalls;
                Drive d;
                if (PlanDrive(person, d))
                {
                    SimulateDriven(person, dt, d);
                    g_LastDriven = person;
                    if (!g_WasDriving)
                    {
                        g_WasDriving = true;
                        if (InterlockedDecrement(&g_LogBudget) >= 0)
                            LogShimA(LogLevel::Info, "PILOTAIM",
                                     "[PILOTAIM] direct aim on foot: %.2f rad/s per unit steer, uncapped steer %s",
                                     d.omegaSpin, d.rawValid ? "available" : "not available (stock cap kept)");
                    }
                    return;
                }
                g_WasDriving = false;
            }
            if (person == g_LastDriven)
            {
                g_LastDriven = nullptr;
                ReleaseYaw(person);
            }
            g_StockSimulate(person, dt);
        }

        // True when a vtable slot holds `stock` (or already holds `hook`).
        bool SlotIsOurs(const wchar_t* what, uintptr_t slotAddr, uint32_t stock, void* hook)
        {
            void* const current = ReadSlot(slotAddr);
            if (current == hook || current == reinterpret_cast<void*>(static_cast<uintptr_t>(stock)))
                return true;
            Log(L"[PILOTAIM] %ls slot 0x%08X holds 0x%08X, not stock 0x%08X; not installed\n", what,
                static_cast<uint32_t>(slotAddr), static_cast<uint32_t>(reinterpret_cast<uintptr_t>(current)), stock);
            return false;
        }

        bool WriteSlot(const wchar_t* what, uintptr_t slotAddr, void* hook)
        {
            if (ReadSlot(slotAddr) == hook || WritePointerValue(slotAddr, hook))
                return true;
            Log(L"[PILOTAIM] %ls slot 0x%08X write refused\n", what, static_cast<uint32_t>(slotAddr));
            return false;
        }
    }

    // Installs the shared Person::Simulate vtable wrapper (always-on 1000 m/s
    // velocity clamp #1974 unless OPENSHIM_DISABLE_PERSON_VELOCITY_CLAMP is
    // set, plus optional [Gameplay] PilotFpsAim #1619). Read once.
    void InstallPilotFpsAimIfPossible()
    {
        static bool s_tried = false;
        if (s_tried)
            return;
        s_tried = true;

        bool value = false;
        bool pilotAimWanted = TryGetUserConfigBool("Gameplay", "PilotFpsAim", value) ? value : false;
        if (EnvFlagEnabled(kKillSwitch))
            pilotAimWanted = false;
        const bool velocityClampWanted = !EnvFlagEnabled(kVelocityClampKillSwitch);

        if (!velocityClampWanted)
            LogShimA(LogLevel::Info, "PILOTSPEED", "disabled by %s", kVelocityClampKillSwitch);
        if (!pilotAimWanted)
            Log(L"[PILOTAIM] Off (openshim.ini [Gameplay] PilotFpsAim or %hs); not installed\n", kKillSwitch);
        if (!pilotAimWanted && !velocityClampWanted)
            return;

        // Bind PersonVtable + PersonSimulate first so the velocity clamp does
        // not depend on PilotFpsAim's UserProcess/analog rows.
        const HookEngine::EngineRow personRows[] = {
            { "PersonVtable", &g_PersonVtableAddr },
            { "PersonSimulate", &g_PersonSimulateAddr },
        };
        if (!HookEngine::BindEngineRows("Person simulate", personRows))
        {
            Log(L"[PILOTAIM] Person engine rows did not bind; velocity clamp and pilot aim unavailable\n");
            return;
        }
        if (!VtableTypeNameMatches(g_PersonVtableAddr, ".?AVPerson@@"))
        {
            Log(L"[PILOTAIM] PersonVtable RTTI mismatch (0x%08X); not installed\n", g_PersonVtableAddr);
            return;
        }

        g_StockSimulate = reinterpret_cast<FnSimulate>(static_cast<uintptr_t>(g_PersonSimulateAddr));
        const uintptr_t simulateSlot = g_PersonVtableAddr + kSimulateSlot * sizeof(void*);
        void* const simulateHook = reinterpret_cast<void*>(&PersonSimulateHook);
        if (!SlotIsOurs(L"Person::Simulate", simulateSlot, g_PersonSimulateAddr, simulateHook))
            return;

        if (velocityClampWanted)
        {
            // Publish before writing the vtable slot so the simulation thread
            // never races with the patch thread once PersonSimulateHook is live.
            g_VelocityClampEnabled.store(true, std::memory_order_release);
            if (!WriteSlot(L"Person::Simulate", simulateSlot, simulateHook))
            {
                g_VelocityClampEnabled.store(false, std::memory_order_release);
                return;
            }
            LogShimA(LogLevel::Info, "PILOTSPEED",
                     "installed Person::Simulate velocity clamp (max=%.0f m/s) at PersonVtable slot %u",
                     static_cast<double>(PersonVelocityClamp::kMaxSpeed),
                     static_cast<unsigned>(kSimulateSlot));
        }

        if (!pilotAimWanted)
            return;

        const HookEngine::EngineRow aimRows[] = {
            { "UserProcessVtable", &g_UserProcessVtableAddr },
            { "UserProcessExecute", &g_UserProcessExecuteAddr },
            { "ControlSmoothingBypassFlag", &g_BypassFlagAddr },
            { "AnalogControlMap", &g_AnalogMapAddr },
            { "AnalogControlCount", &g_AnalogCountAddr },
        };
        if (!HookEngine::BindEngineRows("Pilot FPS aim", aimRows))
        {
            Log(L"[PILOTAIM] Engine rows did not bind; feature unavailable\n");
            return;
        }
        g_SteerAxisAddr = HookEngine::ResolveNamedAddress("UserInput::SteerAxis");
        if (!g_SteerAxisAddr)
        {
            Log(L"[PILOTAIM] Steer axis did not resolve; feature unavailable\n");
            return;
        }
        if (!VtableTypeNameMatches(g_UserProcessVtableAddr, ".?AVUserProcess@@"))
        {
            Log(L"[PILOTAIM] Vtable RTTI mismatch (UserProcess 0x%08X); not installed\n",
                g_UserProcessVtableAddr);
            return;
        }

        g_StockExecute = reinterpret_cast<FnExecute>(static_cast<uintptr_t>(g_UserProcessExecuteAddr));
        const uintptr_t executeSlot = g_UserProcessVtableAddr + kExecuteSlot * sizeof(void*);
        void* const executeHook = reinterpret_cast<void*>(&UserProcessExecuteHook);
        if (!SlotIsOurs(L"UserProcess::Execute", executeSlot, g_UserProcessExecuteAddr, executeHook))
            return;
        if (!WriteSlot(L"Person::Simulate", simulateSlot, simulateHook))
            return;
        g_Enabled = true;
        if (!WriteSlot(L"UserProcess::Execute", executeSlot, executeHook))
        {
            g_Enabled = false;
            Log(L"[PILOTAIM] Feature off; Person::Simulate wrapper remains %ls\n",
                g_VelocityClampEnabled.load(std::memory_order_acquire) ? L"active for velocity clamp only"
                                                                       : L"as a pass-through");
            return;
        }
        Log(L"[PILOTAIM] Installed: UserProcess::Execute slot %u, Person::Simulate slot %u "
            L"(single player, or a network game with the host's gate lift)\n",
            static_cast<unsigned>(kExecuteSlot), static_cast<unsigned>(kSimulateSlot));
    }
}
