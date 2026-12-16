// turret_remote_aim.cpp -- [Fixes] TurretRemoteAim (#1524).
//
// Stock defect (GOG 2.2.301). TurretTank packs its movement block (steer and
// pitch among it) only while undeployed (pack 0x005F61E0); deployed, it sends
// health, ammo and the deploy state. Howitzer shares the code. So on every
// machine but the owner's, for a deployed unit:
//  - the pitch input stays at the zero the deploy step wrote, and a beam,
//    which re-aims from its hardpoint every frame, is drawn and traced level;
//  - the base spins with the turret: the owner turns the root by the steer
//    input and the root's children back again (Simulate 0x005F2A40), but a
//    remote copy has no steer input and only receives the turned root.
//
// Fix, network games only, TurretTank and Howitzer vtable slots 15 and 16:
//  - Pitch: the owner broadcasts its pitch input in one 'T','P' batch a frame
//    (on change, and once a second); a remote copy writes it to its controls
//    before the stock Simulate. This can change whether a beam hits, so it is
//    sent and used only while every player runs this OpenShim build.
//  - Base: after a remote copy's Simulate and display blend, the yaw its
//    displayed root made since the last frame is applied to the children and
//    the yaw node the way the owner applies it. Local, nothing is sent.
// A player who joins after a unit deployed sees the base at the heading the
// turret had then, until the unit undeploys.
//
// Maths and wire format: include/turret_remote_aim.h (unit tested).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#include "turret_remote_aim.h"

#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "net_tag_dispatch.h"
#include "os_version_handshake.h"
#include "shim_log.h"

#include <Windows.h>

#include <cmath>
#include <cstdint>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            namespace TA = TurretRemoteAim;
            namespace TN = TrackedNet;

            constexpr const char* kComponent = "TURRETAIM";
            constexpr size_t kSimulateSlot = 15;
            constexpr size_t kPostSimulateSlot = 16;

            // GameObject.
            constexpr size_t kObjInterface = 0x18;  // DistributedObject subobject
            constexpr size_t kObjObj76 = 0xF4;
            constexpr size_t kObjDeployState = 0x228;
            constexpr size_t kObjControls = 0x230;
            constexpr size_t kObjTurretYaw = 0x30C;
            constexpr int kDeploying = 1;
            constexpr int kDeployed = 2;
            // Controls.
            constexpr size_t kControlPitch = 0xC8;
            // obj76 and model nodes.
            constexpr size_t kNodeFlags = 0x14;
            constexpr uint32_t kNodeFlagDead = 0x200;
            constexpr size_t kNodeMatrix = 0x20;
            constexpr size_t kNodeSibling = 0x7C;
            constexpr size_t kNodeChild = 0x80;
            constexpr int kMaxChildren = 64;

            using FnFrame = void(__thiscall*)(void* self, float dt);
            using FnIsRemote = uint8_t(__thiscall*)(const void* self);
            using FnGetLocalId = uint32_t(__thiscall*)(const void* self);
            using FnBroadcastSend = char(__cdecl*)(const void* buf, unsigned len, int p3, char p4);
            using FnSyncNode = void(__cdecl*)(void* node, void* local);

            bool g_ConfigRead = false;
            bool g_Enabled = false;  // false with only the trace on: stock behaviour, logged
            bool g_Trace = false;
            FnFrame g_StockSimulate = nullptr;
            FnFrame g_StockPostSimulate = nullptr;
            FnIsRemote g_IsRemote = nullptr;
            FnGetLocalId g_GetLocalId = nullptr;
            FnBroadcastSend g_BroadcastSend = nullptr;
            FnSyncNode g_SyncNode = nullptr;
            uint32_t g_NetGameFlag = 0;

            // One per deployed unit seen lately. Main (simulation) thread only.
            struct Unit
            {
                const void* self = nullptr;
                uint32_t id = 0;
                uint64_t seenMs = 0;
                TA::Mat root = {};  // remote: the displayed root last frame
                TN::SendState send; // owner: the last pitch sent
                bool holding = false;       // remote: deployed, its base is being held
                bool pitchWritten = false;  // remote: its controls hold a received pitch
                uint64_t traceMs = 0;
            };
            constexpr size_t kUnits = 256;
            // After a gap this long the entry is another unit at a reused address.
            // Shorter gaps are stalls, whose turn must still be taken out of the
            // base. An undeploy and the end of the session clear entries at once.
            constexpr uint64_t kUnitGapMs = 10000;
            Unit g_Units[kUnits];
            TN::SendBatch g_SendBatch;
            bool g_WasNetGame = false;

            // Filled on the Net::Receive thread, read on the main thread.
            SRWLOCK g_PitchLock = SRWLOCK_INIT;
            TN::ReceivedTable g_Pitches;

            volatile long g_LogBudget = 40;
            bool TakeLogLine()
            {
                return g_LogBudget > 0 && InterlockedDecrement(&g_LogBudget) >= 0;
            }

            bool IsNetGame()
            {
                return *reinterpret_cast<const volatile uint8_t*>(static_cast<uintptr_t>(g_NetGameFlag)) != 0;
            }

            struct View
            {
                bool deploying = false;
                bool deployed = false;
                bool remote = false;
                uint32_t id = 0;
                uint8_t* controls = nullptr;
                uint8_t* root = nullptr;
                uint8_t* yawNode = nullptr;
            };

            // False when the unit is gone, half built or not networked.
            bool ReadUnit(uint8_t* self, View& out)
            {
                __try
                {
                    out.root = *reinterpret_cast<uint8_t**>(self + kObjObj76);
                    out.controls = *reinterpret_cast<uint8_t**>(self + kObjControls);
                    if (!out.root || !out.controls ||
                        (*reinterpret_cast<const uint32_t*>(out.root + kNodeFlags) & kNodeFlagDead))
                    {
                        return false;
                    }
                    const int state = *reinterpret_cast<const int*>(self + kObjDeployState);
                    out.deploying = state == kDeploying;
                    out.deployed = state == kDeployed;
                    out.yawNode = *reinterpret_cast<uint8_t**>(self + kObjTurretYaw);
                    out.remote = g_IsRemote(self + kObjInterface) != 0;
                    out.id = g_GetLocalId(self + kObjInterface);
                    return out.id != 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            // The unit's entry. `fresh` when it was not seen within kUnitGapMs.
            Unit& FindUnit(const void* self, uint32_t id, uint64_t now, bool& fresh)
            {
                Unit* oldest = &g_Units[0];
                for (Unit& u : g_Units)
                {
                    if (u.self == self && u.id == id)
                    {
                        fresh = now - u.seenMs > kUnitGapMs;
                        u.seenMs = now;
                        return u;
                    }
                    if (u.seenMs < oldest->seenMs)
                        oldest = &u;
                }
                *oldest = Unit{};
                oldest->self = self;
                oldest->id = id;
                oldest->seenMs = now;
                fresh = true;
                return *oldest;
            }

            Unit* PeekUnit(const void* self, uint32_t id)
            {
                for (Unit& u : g_Units)
                {
                    if (u.self == self && u.id == id)
                        return &u;
                }
                return nullptr;
            }

            void ForgetUnit(const void* self)
            {
                for (Unit& u : g_Units)
                {
                    if (u.self == self)
                        u = Unit{};
                }
            }

            bool ReadPitch(const View& v, float& pitch)
            {
                __try
                {
                    pitch = TA::ClampPitch(*reinterpret_cast<const float*>(v.controls + kControlPitch));
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            void WritePitch(const View& v, float pitch)
            {
                __try
                {
                    *reinterpret_cast<float*>(v.controls + kControlPitch) = pitch;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }

            bool Broadcast(const uint8_t* buf, unsigned len)
            {
                __try
                {
                    g_BroadcastSend(buf, len, 1, 1);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            void FlushPitches()
            {
                if (!g_SendBatch.count)
                    return;
                uint8_t buf[TN::kMaxPacketLen];
                const unsigned len = TA::PackPitch(g_SendBatch.records, g_SendBatch.count, buf);
                g_SendBatch.ClearRecords();
                if (len && !Broadcast(buf, len) && TakeLogLine())
                    LogShimA(LogLevel::Warn, kComponent, "pitch send faulted");
            }

            void SendPitch(const void* self, const View& v, Unit& unit, uint64_t now)
            {
                // A second visit since the last flush is a new frame: send what
                // the previous frame queued, one message for all units.
                if (g_SendBatch.NoteVisit(self))
                {
                    FlushPitches();
                    g_SendBatch.Reset();
                    g_SendBatch.NoteVisit(self);
                }
                float pitch = 0.0f;
                if (!ReadPitch(v, pitch) || !TA::ShouldSendPitch(unit.send, pitch, now))
                    return;
                TN::TurretRecord record;
                record.id = v.id;
                record.delta = pitch;
                if (!g_SendBatch.Add(record))
                {
                    FlushPitches();
                    g_SendBatch.Add(record);
                }
                if (!unit.send.sent && TakeLogLine())
                    LogShimA(LogLevel::Info, kComponent, "id=0x%08X deployed here: sending its pitch", v.id);
                TN::MarkSent(unit.send, pitch, 0.0f, now);
            }

            bool OnPitchMessage(unsigned senderId, const unsigned char* buf, unsigned len)
            {
                TN::TurretBatch batch;
                const TN::UnpackResult result = TA::UnpackPitch(buf, len, batch);
                if (result == TN::UnpackResult::NotOurs)
                    return false;
                if ((result == TN::UnpackResult::Invalid || batch.rejected) && TakeLogLine())
                    LogShimA(LogLevel::Warn, kComponent, "pitch message from player %u: bad data ignored",
                             senderId & 0xFFFF);
                const uint64_t now = GetTickCount64();
                AcquireSRWLockExclusive(&g_PitchLock);
                for (unsigned i = 0; i < batch.count; ++i)
                    g_Pitches.Store(batch.records[i].id, batch.records[i].delta, 0.0f, now);
                ReleaseSRWLockExclusive(&g_PitchLock);
                return true;
            }

            void NoteNetGame(bool net)
            {
                if (g_WasNetGame && !net)
                {
                    AcquireSRWLockExclusive(&g_PitchLock);
                    g_Pitches.Clear();
                    ReleaseSRWLockExclusive(&g_PitchLock);
                    g_SendBatch.Reset();
                    for (Unit& u : g_Units)
                        u = Unit{};
                }
                g_WasNetGame = net;
            }

            // Turns the root's children back, and the yaw node forward, by the
            // yaw the displayed root made since `prev`; stores the new root.
            bool HoldBase(const View& v, bool fresh, TA::Mat& prev)
            {
                __try
                {
                    const TA::Mat now = *reinterpret_cast<const TA::Mat*>(v.root + kNodeMatrix);
                    TA::Yaw yaw;
                    const bool turn = !fresh && v.yawNode && TA::YawBetween(prev, now, yaw);
                    prev = now;
                    if (!turn)
                        return true;
                    uint8_t* child = *reinterpret_cast<uint8_t**>(v.root + kNodeChild);
                    for (int i = 0; child && i < kMaxChildren; ++i)
                    {
                        auto* local = reinterpret_cast<TA::Mat*>(child + kNodeMatrix);
                        TA::TurnChildBack(*local, yaw);
                        g_SyncNode(child, local);
                        child = *reinterpret_cast<uint8_t**>(child + kNodeSibling);
                    }
                    auto* local = reinterpret_cast<TA::Mat*>(v.yawNode + kNodeMatrix);
                    TA::TurnForward(*local, yaw);
                    g_SyncNode(v.yawNode, local);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            // OPENSHIM_TRACE_TURRET_AIM: world headings of the root, the first
            // base part and the turret, in degrees, and the pitch input.
            void TraceUnit(const View& v)
            {
                __try
                {
                    const auto heading = [&v](const uint8_t* node) {
                        const float* r = reinterpret_cast<const TA::Mat*>(v.root + kNodeMatrix)->m;
                        const float* f = node ? reinterpret_cast<const TA::Mat*>(node + kNodeMatrix)->m + 6 : nullptr;
                        const float x = f ? f[0] * r[0] + f[1] * r[3] + f[2] * r[6] : r[6];
                        const float z = f ? f[0] * r[2] + f[1] * r[5] + f[2] * r[8] : r[8];
                        return std::atan2(x, z) * 57.29578f;
                    };
                    const uint8_t* base = *reinterpret_cast<uint8_t* const*>(v.root + kNodeChild);
                    if (base && base == v.yawNode)
                        base = *reinterpret_cast<uint8_t* const*>(base + kNodeSibling);
                    LogShimA(LogLevel::Info, kComponent,
                             "trace id=0x%08X remote=%d fix=%d root=%.1f base=%.1f turretLocal=%.1f pitch=%.3f", v.id,
                             v.remote ? 1 : 0, g_Enabled ? 1 : 0, heading(nullptr), base ? heading(base) : 0.0f,
                             v.yawNode ? heading(v.yawNode) - heading(nullptr) : 0.0f,
                             *reinterpret_cast<const float*>(v.controls + kControlPitch));
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }

            // Slot 15 runs up to five times a frame.
            void __fastcall SimulateHook(void* thisPtr, void* /*edx*/, float dt)
            {
                View v;
                if (g_Enabled && IsNetGame() && ReadUnit(static_cast<uint8_t*>(thisPtr), v) && v.remote && v.deployed)
                {
                    TN::ReceivedTurret received;
                    bool found = false;
                    if (OsVersionHandshake::AllPeersMatchOpenShim())
                    {
                        AcquireSRWLockShared(&g_PitchLock);
                        found = g_Pitches.Lookup(v.id, GetTickCount64(), TN::kStaleMs, received);
                        ReleaseSRWLockShared(&g_PitchLock);
                    }
                    Unit* const unit = PeekUnit(thisPtr, v.id);
                    if (found)
                        WritePitch(v, received.delta);
                    else if (unit && unit->pitchWritten)
                        WritePitch(v, 0.0f);  // back to stock's level aim
                    if (unit)
                        unit->pitchWritten = found;
                }
                g_StockSimulate(thisPtr, dt);
            }

            // Slot 16 runs once a frame, after a remote copy's display blend.
            void __fastcall PostSimulateHook(void* thisPtr, void* /*edx*/, float dt)
            {
                const bool net = IsNetGame();
                NoteNetGame(net);
                View v;
                if (net && ReadUnit(static_cast<uint8_t*>(thisPtr), v))
                {
                    if (v.deploying && v.remote && g_Enabled)
                    {
                        // Keep the drawn root, so the first deployed frame's turn counts.
                        bool fresh = false;
                        HoldBase(v, true, FindUnit(thisPtr, v.id, GetTickCount64(), fresh).root);
                    }
                    else if (!v.deployed)
                    {
                        ForgetUnit(thisPtr);
                    }
                    else
                    {
                        const uint64_t now = GetTickCount64();
                        bool fresh = false;
                        Unit& unit = FindUnit(thisPtr, v.id, now, fresh);
                        if (!g_Enabled)
                        {
                            // Trace only.
                        }
                        else if (v.remote)
                        {
                            if (!unit.holding && TakeLogLine())
                                LogShimA(LogLevel::Info, kComponent, "id=0x%08X deployed elsewhere: holding its base",
                                         v.id);
                            unit.holding = true;
                            if (!HoldBase(v, fresh, unit.root) && TakeLogLine())
                                LogShimA(LogLevel::Warn, kComponent, "id=0x%08X base update faulted", v.id);
                        }
                        else if (OsVersionHandshake::AllPeersMatchOpenShim())
                        {
                            SendPitch(thisPtr, v, unit, now);
                        }
                        if (g_Trace && now - unit.traceMs >= 500)
                        {
                            unit.traceMs = now;
                            TraceUnit(v);
                        }
                    }
                }
                g_StockPostSimulate(thisPtr, dt);
            }

            uint32_t SlotValue(uint32_t vtable, size_t slot)
            {
                uint32_t value = 0;
                return HookEngine::ReadMemory(vtable + slot * sizeof(uint32_t), &value, sizeof(value)) ? value : 0;
            }

            void Install()
            {
                uint32_t turretVtable = 0;
                uint32_t howitzerVtable = 0;
                uint32_t simulate = 0;
                uint32_t postSimulate = 0;
                uint32_t isRemote = 0;
                const HookEngine::EngineRow rows[] = {
                    { "TurretTankVtable", &turretVtable },
                    { "HowitzerVtable", &howitzerVtable },
                    { "TurretTankSimulate", &simulate },
                    { "TurretTankPostSimulate", &postSimulate },
                    { "DistributedObjectIsRemote", &isRemote },
                    { "IsNetGameFlag", &g_NetGameFlag },
                };
                const uintptr_t getLocalId = HookEngine::ResolveNamedAddress("DistributedObject::GetLocalID");
                const uintptr_t broadcastSend = HookEngine::ResolveNamedAddress("Net::BroadcastSend");
                const uintptr_t syncNode = HookEngine::ResolveNamedAddress("Obj76::SyncNode");
                if (!HookEngine::BindEngineRows("Turret remote aim", rows) || !getLocalId || !broadcastSend || !syncNode ||
                    !VtableTypeNameMatches(turretVtable, ".?AVTurretTank@@") ||
                    !VtableTypeNameMatches(howitzerVtable, ".?AVHowitzer@@"))
                {
                    LogShimA(LogLevel::Warn, kComponent, "not installed: an address did not match this build");
                    return;
                }
                const uint32_t vtables[] = { turretVtable, howitzerVtable };
                for (const uint32_t vtable : vtables)
                {
                    if (SlotValue(vtable, kSimulateSlot) != simulate ||
                        SlotValue(vtable, kPostSimulateSlot) != postSimulate)
                    {
                        LogShimA(LogLevel::Warn, kComponent, "not installed: vtable 0x%08X slot 15 or 16 is not stock",
                                 vtable);
                        return;
                    }
                }
                g_StockSimulate = reinterpret_cast<FnFrame>(static_cast<uintptr_t>(simulate));
                g_StockPostSimulate = reinterpret_cast<FnFrame>(static_cast<uintptr_t>(postSimulate));
                g_IsRemote = reinterpret_cast<FnIsRemote>(static_cast<uintptr_t>(isRemote));
                g_GetLocalId = reinterpret_cast<FnGetLocalId>(getLocalId);
                g_BroadcastSend = reinterpret_cast<FnBroadcastSend>(broadcastSend);
                g_SyncNode = reinterpret_cast<FnSyncNode>(syncNode);
                if (g_Enabled && !NetTagDispatch::RegisterNetTagHandler(TA::kTagPitch, &OnPitchMessage))
                {
                    LogShimA(LogLevel::Warn, kComponent, "not installed: the 'T','P' receive handler was refused");
                    return;
                }
                // Each wrapper only calls stock on its own, so a write that
                // fails part way leaves working slots behind.
                bool written = true;
                for (const uint32_t vtable : vtables)
                {
                    written &= WritePointerValue(vtable + kSimulateSlot * sizeof(uint32_t),
                                                 reinterpret_cast<void*>(&SimulateHook));
                    written &= WritePointerValue(vtable + kPostSimulateSlot * sizeof(uint32_t),
                                                 reinterpret_cast<void*>(&PostSimulateHook));
                }
                LogShimA(written ? LogLevel::Info : LogLevel::Warn, kComponent,
                         !written     ? "partly installed: a vtable write failed"
                         : !g_Enabled ? "trace only: stock behaviour"
                                      : "installed: other players' deployed turret tanks and howitzers keep their base "
                                        "still and show the owner's pitch");
            }
        }

        void InitializeTurretRemoteAimConfig()
        {
            if (g_ConfigRead)
                return;
            g_ConfigRead = true;
            bool enabled = true;
            TryGetUserConfigBool(kUserConfigFixesSection, "TurretRemoteAim", enabled);
            if (EnvFlagEnabled("OPENSHIM_DISABLE_TURRET_REMOTE_AIM"))
                enabled = false;
            g_Enabled = enabled;
            g_Trace = EnvFlagEnabled("OPENSHIM_TRACE_TURRET_AIM");
            if (!enabled)
            {
                LogShimA(LogLevel::Info, kComponent,
                         "off ([Fixes] TurretRemoteAim=0 or OPENSHIM_DISABLE_TURRET_REMOTE_AIM)");
                if (!g_Trace)
                    return;
            }
            Install();
        }
    }
}
