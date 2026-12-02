// ai_producer_probe.cpp
// BZR Open Shim - AI producer probe (diagnostic only, env-gated, read-only).
//
// Enabled only by OPENSHIM_AI_PRODUCER_PROBE=1. With the variable unset nothing is
// bound, no hook is installed and nothing is logged.
//
// Question it answers: why an AI factory never takes a pending build-list node
// (ccak_r01: team 2, account 2, node 23 pending from AI tick 3582, no Begin).
// The AI producer pass (FUN_00691a60) walks the team's producer records with the
// iterator FUN_006a3c70, and offers a record to WhatToMakeWith (FUN_00690fc0) only
// when its info flag bit 1 is set and its state is 0 or 1. The iterator rewrites
// the state each call (FUN_006a1590):
//   0   class signature not ARMR/FACT/RCYC
//   0xB not deployed     (byte obj+0x308 != 0 and vtable slot 0x68 says "not deployed")
//   3   busy             (deployed and dword obj+0x300 != 0)
//   1   free
// WhatToMakeWith then needs FUN_006a0560(producerId, nodeType, team) to match:
// one of the node type's makers (uint16 list at prereq+0x14) equals the producer
// id, or lists it in its alias chain (prereq+0x18, nodes {uint16 id, next@+4}).
//
// So (a) undeployed = state 0xB, (b) busy = state 3, (c) not a maker = state 1 with
// match=0 on the node line.
//
// The detour on the iterator runs the original first and then copies a few fields
// of the returned record under SEH. Every ~300 AI ticks (~5 s of sim) the tick
// dumps the copies and, per pending node, its makers, aliases and the match
// verdict for each producer seen. No game function is called.
#include "bzr_hooks.h"
#include "hook_engine.h"
#include "bzr_hooks_internal.h"
#include "patcher.h"
#include "shim_log.h"

#include <windows.h>
#include <cstdint>
#include <cstdio>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            constexpr int kTeamCount = 16;
            constexpr int kMaxProducersPerTeam = 12;
            constexpr int kMaxNodesLogged = 48;
            constexpr int kMaxMakers = 16;
            constexpr int kMaxAliases = 16;
            constexpr int kDumpIntervalTicks = 300; // AI ticks; ~5 s of sim
            constexpr unsigned kMaxLogLines = 30000;
            constexpr uintptr_t kTeamControlStride = 0x1E0;
            constexpr uintptr_t kPrereqStride = 0x9C;
            constexpr uintptr_t kPrereqMakers = 0x14;   // uint16* zero-terminated (FUN_0069fe90)
            constexpr uintptr_t kPrereqAliases = 0x18;  // node* {uint16 id; ...; node* next @+4} (FUN_006a0230)
            constexpr uintptr_t kPrereqType = 0x04;
            constexpr uintptr_t kUnitName = 0x14;       // inline char[], kind 0
            constexpr uintptr_t kBuildingName = 0x40;   // inline char[], kind 1

            // Producer record = BuildAttachment + 4 (ctor FUN_006a1820; the iterator
            // returns this pointer and FUN_00691a60 reads +0x14 / +0x1c from it).
            constexpr uintptr_t kRecTeam = 0x00;
            constexpr uintptr_t kRecHandle = 0x04;      // FUN_006a1590 stores FUN_004625b0(obj)
            constexpr uintptr_t kRecObject = 0x08;
            constexpr uintptr_t kRecInfo = 0x14;        // info: uint16 producer id @+0, flags @+0x24
            constexpr uintptr_t kRecState = 0x1C;
            constexpr uintptr_t kInfoFlags = 0x24;

            // Object fields read by FUN_004738b0 / FUN_004723d0.
            constexpr uintptr_t kObjDeployable = 0x308; // byte
            constexpr uintptr_t kObjBusy = 0x300;       // dword
            constexpr uintptr_t kVtblDeployedSlot = 0x68;
            constexpr uintptr_t kDeployState = 0x228;   // 0x004AE300: deployed iff == 2

            // AI struct (*(AiTeamTable))[team], same layout the ledger trace reads.
            constexpr uintptr_t kAiCredits = 0xBC;
            constexpr uintptr_t kAiNodeCount = 0x264;
            constexpr uintptr_t kAiNodes = 0x26C;
            constexpr uintptr_t kAiNodeStride = 20;

            const uint8_t kIterPrologue[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10 };
            const uint8_t kDeployedGetter[19] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x89, 0x4D, 0xF8, 0x8B,
                                                  0x45, 0xF8, 0x83, 0xB8, 0x28, 0x02, 0x00, 0x00, 0x02 };

            using FnIterNext = uintptr_t(__cdecl*)(uint32_t* iter);

            struct ProducerSnap
            {
                uintptr_t rec;
                uintptr_t obj;
                uint32_t handle;
                int recTeam;
                int iterTeam;
                uint16_t producerId;
                uint32_t infoFlags;
                int state;
                int deployable;    // byte obj+0x308, -1 unreadable
                uint32_t busy;     // dword obj+0x300
                int deployed;      // 1/0, -1 unknown (slot is not the plain getter)
                uint32_t slot68;   // vtable slot 0x68 target
                int deployState;   // dword obj+0x228, raw
                int lastTick;
                unsigned seen;
                bool ok;
            };

            bool g_Checked = false;
            bool g_Installed = false;
            uint32_t g_ControlAddr = 0;
            uint32_t g_TeamTableAddr = 0;
            uint32_t g_PrereqTableAddr = 0;
            uint32_t g_PrereqCountAddr = 0;
            uint32_t g_TickAddr = 0;
            uint32_t g_DeployedGetterAddr = 0;

            InlineDetour32 g_IterDetour;
            FnIterNext g_OrigIter = nullptr;

            ProducerSnap g_Snaps[kTeamCount][kMaxProducersPerTeam];
            int g_LastDumpTick = -1;
            unsigned g_LinesLogged = 0;
            bool g_CapNoted = false;
            bool g_OverflowNoted = false;

            bool LineBudget()
            {
                if (g_LinesLogged < kMaxLogLines)
                {
                    ++g_LinesLogged;
                    return true;
                }
                if (!g_CapNoted)
                {
                    g_CapNoted = true;
                    Log(L"[AIPROBE] line cap (%u) reached; further output suppressed\n", kMaxLogLines);
                }
                return false;
            }

            int ReadTick()
            {
                __try
                {
                    return *reinterpret_cast<const int*>(g_TickAddr);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return -1;
                }
            }

            // Copies the record's fields; no C++ objects here (SEH).
            bool ReadRecord(uintptr_t rec, ProducerSnap* s)
            {
                __try
                {
                    s->rec = rec;
                    s->recTeam = *reinterpret_cast<const int*>(rec + kRecTeam);
                    s->handle = *reinterpret_cast<const uint32_t*>(rec + kRecHandle);
                    s->obj = *reinterpret_cast<const uintptr_t*>(rec + kRecObject);
                    s->state = *reinterpret_cast<const int*>(rec + kRecState);
                    const uintptr_t info = *reinterpret_cast<const uintptr_t*>(rec + kRecInfo);
                    s->producerId = 0;
                    s->infoFlags = 0;
                    if (info >= 0x10000)
                    {
                        s->producerId = *reinterpret_cast<const uint16_t*>(info);
                        s->infoFlags = *reinterpret_cast<const uint32_t*>(info + kInfoFlags);
                    }
                    s->deployable = -1;
                    s->busy = 0;
                    s->deployed = -1;
                    s->slot68 = 0;
                    s->deployState = 0;
                    if (s->obj >= 0x10000)
                    {
                        s->deployable = *reinterpret_cast<const uint8_t*>(s->obj + kObjDeployable);
                        s->busy = *reinterpret_cast<const uint32_t*>(s->obj + kObjBusy);
                        s->deployState = *reinterpret_cast<const int*>(s->obj + kDeployState);
                        const uintptr_t vtbl = *reinterpret_cast<const uintptr_t*>(s->obj);
                        if (vtbl >= 0x10000)
                        {
                            s->slot68 = *reinterpret_cast<const uint32_t*>(vtbl + kVtblDeployedSlot);
                            if (g_DeployedGetterAddr != 0 && s->slot68 == g_DeployedGetterAddr)
                                s->deployed = s->deployState == 2 ? 1 : 0;
                        }
                    }
                    s->ok = true;
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    s->ok = false;
                    return false;
                }
            }

            void Record(const uint32_t* iter, uintptr_t rec)
            {
                if (rec < 0x10000)
                    return;
                ProducerSnap tmp = {};
                if (!ReadRecord(rec, &tmp))
                    return;
                int team = tmp.recTeam;
                if (team < 0 || team >= kTeamCount)
                    return;
                int iterTeam = -2;
                __try
                {
                    iterTeam = static_cast<int>(iter[2]);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
                tmp.iterTeam = iterTeam;
                tmp.lastTick = ReadTick();

                ProducerSnap* row = g_Snaps[team];
                int slot = -1;
                for (int i = 0; i < kMaxProducersPerTeam; ++i)
                {
                    if (row[i].rec == rec) { slot = i; break; }
                    if (slot < 0 && row[i].rec == 0) slot = i;
                }
                if (slot < 0)
                {
                    if (!g_OverflowNoted && LineBudget())
                    {
                        g_OverflowNoted = true;
                        Log(L"[AIPROBE] team=%d has more than %d producer records; extra records not tracked\n",
                            team, kMaxProducersPerTeam);
                    }
                    return;
                }
                tmp.seen = row[slot].rec == rec ? row[slot].seen + 1 : 1;
                row[slot] = tmp;
            }

            uintptr_t __cdecl IterHook(uint32_t* iter)
            {
                const uintptr_t rec = g_OrigIter(iter);
                if (rec != 0)
                    Record(iter, rec);
                return rec;
            }

            // Prereq helpers; callers wrap them in SEH.
            const uint8_t* PrereqEntry(unsigned id)
            {
                const uint8_t* table = *reinterpret_cast<const uint8_t* const*>(g_PrereqTableAddr);
                const int count = *reinterpret_cast<const int*>(g_PrereqCountAddr);
                if (!table || id == 0 || static_cast<int>(id) >= count)
                    return nullptr;
                return table + static_cast<size_t>(id) * kPrereqStride;
            }

            void CopyName(unsigned id, char* out, size_t cap)
            {
                out[0] = '?';
                out[1] = 0;
                __try
                {
                    const uint8_t* e = PrereqEntry(id);
                    if (!e)
                        return;
                    const uint8_t kind = e[0];
                    const uintptr_t type = *reinterpret_cast<const uintptr_t*>(e + kPrereqType);
                    if (type < 0x10000 || kind > 1)
                        return;
                    const char* name = reinterpret_cast<const char*>(type + (kind == 0 ? kUnitName : kBuildingName));
                    size_t i = 0;
                    for (; i + 1 < cap && name[i] >= 0x20 && name[i] < 0x7F; ++i)
                        out[i] = name[i];
                    out[i] = 0;
                    if (i == 0) { out[0] = '?'; out[1] = 0; }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    out[0] = '!';
                    out[1] = 0;
                }
            }

            int PrereqKind(unsigned id)
            {
                __try
                {
                    const uint8_t* e = PrereqEntry(id);
                    return e ? e[0] : -1;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return -1;
                }
            }

            // Makers of `type` and, per maker, its alias chain. Returns false if unreadable.
            struct MakerList
            {
                int count;
                uint16_t id[kMaxMakers];
                int aliasCount[kMaxMakers];
                uint16_t alias[kMaxMakers][kMaxAliases];
                bool truncated;
            };

            bool ReadMakers(unsigned type, MakerList* m)
            {
                m->count = 0;
                m->truncated = false;
                __try
                {
                    const uint8_t* e = PrereqEntry(type);
                    if (!e)
                        return false;
                    const uint16_t* list = *reinterpret_cast<const uint16_t* const*>(e + kPrereqMakers);
                    if (reinterpret_cast<uintptr_t>(list) < 0x10000)
                        return false; // stock FUN_006a0560 would fault here
                    for (int i = 0; list[i] != 0; ++i)
                    {
                        if (m->count == kMaxMakers) { m->truncated = true; break; }
                        const int k = m->count++;
                        m->id[k] = list[i];
                        m->aliasCount[k] = 0;
                        const uint8_t* le = PrereqEntry(list[i]);
                        uintptr_t node = le ? *reinterpret_cast<const uintptr_t*>(le + kPrereqAliases) : 0;
                        while (node >= 0x10000)
                        {
                            if (m->aliasCount[k] == kMaxAliases) { m->truncated = true; break; }
                            m->alias[k][m->aliasCount[k]++] = *reinterpret_cast<const uint16_t*>(node);
                            node = *reinterpret_cast<const uintptr_t*>(node + 4);
                        }
                    }
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            // Pure re-implementation of FUN_006a0560 / FUN_006a0230 over the copied lists.
            bool Matches(const MakerList& m, uint16_t producer)
            {
                for (int i = 0; i < m.count; ++i)
                {
                    if (m.id[i] == producer)
                        return true;
                    for (int j = 0; j < m.aliasCount[i]; ++j)
                        if (m.alias[i][j] == producer)
                            return true;
                }
                return false;
            }

            struct NodeCopy
            {
                int index;
                int remaining;
                unsigned type;
                int account;
                int credit;
            };

            int ReadNodes(int team, NodeCopy* out, int cap, int* total)
            {
                *total = -1;
                __try
                {
                    const uintptr_t table = *reinterpret_cast<const uintptr_t*>(g_TeamTableAddr);
                    if (table < 0x10000)
                        return 0;
                    const uintptr_t ai = reinterpret_cast<const uintptr_t*>(table)[team];
                    if (ai < 0x10000)
                        return 0;
                    const int n = *reinterpret_cast<const int*>(ai + kAiNodeCount);
                    *total = n;
                    int k = 0;
                    for (int i = 0; i < n && i < 256 && k < cap; ++i)
                    {
                        const int* node = reinterpret_cast<const int*>(ai + kAiNodes + static_cast<uintptr_t>(i) * kAiNodeStride);
                        if (node[0] <= 0)
                            continue; // FUN_00690fc0 skips nodes with nothing left
                        out[k].index = i;
                        out[k].remaining = node[0];
                        out[k].type = static_cast<unsigned>(node[1]) & 0xFFFF;
                        out[k].account = node[2];
                        out[k].credit = (node[2] >= 0 && node[2] < 32)
                            ? *reinterpret_cast<const int*>(ai + kAiCredits + static_cast<uintptr_t>(node[2]) * 4)
                            : 0;
                        ++k;
                    }
                    return k;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return 0;
                }
            }

            bool TeamIsAi(int team)
            {
                __try
                {
                    return *reinterpret_cast<const uint8_t*>(g_ControlAddr + static_cast<uintptr_t>(team) * kTeamControlStride) != 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            const char* StateName(int s)
            {
                switch (s)
                {
                case 0: return "other";
                case 1: return "free";
                case 3: return "busy";
                case 0xB: return "undeployed";
                default: return "unknown";
                }
            }

            void DumpTeam(int team, int tick)
            {
                ProducerSnap* row = g_Snaps[team];
                int producers = 0;
                for (int i = 0; i < kMaxProducersPerTeam; ++i)
                {
                    const ProducerSnap& s = row[i];
                    if (s.rec == 0)
                        continue;
                    ++producers;
                    char name[48];
                    CopyName(s.producerId, name, sizeof(name));
                    const bool scanned = ((s.infoFlags >> 1) & 1) != 0 && (s.state == 0 || s.state == 1);
                    if (LineBudget())
                        Log(L"[AIPROBE] tick=%d team=%d P rec=0x%08X obj=0x%08X handle=0x%08X pid=%u name=%hs "
                            L"state=%d(%hs) flags24=0x%08X b308=%d busy300=0x%08X deployed=%d slot68=0x%08X "
                            L"d228=%d offered=%d seen=%u lastTick=%d iterTeam=%d\n",
                            tick, team, static_cast<unsigned>(s.rec), static_cast<unsigned>(s.obj), s.handle,
                            static_cast<unsigned>(s.producerId), name, s.state, StateName(s.state), s.infoFlags,
                            s.deployable, s.busy, s.deployed, s.slot68, s.deployState, scanned ? 1 : 0, s.seen,
                            s.lastTick, s.iterTeam);
                }
                if (producers == 0 && LineBudget())
                    Log(L"[AIPROBE] tick=%d team=%d P none (iterator returned no record since last dump)\n", tick, team);

                NodeCopy nodes[kMaxNodesLogged];
                int total = 0;
                const int n = ReadNodes(team, nodes, kMaxNodesLogged, &total);
                if (total < 0)
                {
                    if (LineBudget())
                        Log(L"[AIPROBE] tick=%d team=%d N unreadable\n", tick, team);
                    return;
                }
                for (int k = 0; k < n; ++k)
                {
                    const NodeCopy& nd = nodes[k];
                    char tname[48];
                    CopyName(nd.type, tname, sizeof(tname));
                    MakerList m = {};
                    const bool haveMakers = ReadMakers(nd.type, &m);

                    char makers[512];
                    size_t at = 0;
                    makers[0] = 0;
                    if (!haveMakers)
                    {
                        _snprintf_s(makers, sizeof(makers), _TRUNCATE, "unreadable");
                    }
                    else
                    {
                        for (int i = 0; i < m.count && at < sizeof(makers) - 1; ++i)
                        {
                            int w = _snprintf_s(makers + at, sizeof(makers) - at, _TRUNCATE, "%s%u", i ? "," : "",
                                                static_cast<unsigned>(m.id[i]));
                            if (w < 0) { at = sizeof(makers) - 1; break; }
                            at += static_cast<size_t>(w);
                            for (int j = 0; j < m.aliasCount[i] && at < sizeof(makers) - 1; ++j)
                            {
                                w = _snprintf_s(makers + at, sizeof(makers) - at, _TRUNCATE, "%s%u", j ? "/" : "(",
                                                static_cast<unsigned>(m.alias[i][j]));
                                if (w < 0) { at = sizeof(makers) - 1; break; }
                                at += static_cast<size_t>(w);
                            }
                            if (m.aliasCount[i] > 0 && at < sizeof(makers) - 1)
                            {
                                makers[at++] = ')';
                                makers[at] = 0;
                            }
                        }
                        if (m.truncated && at < sizeof(makers) - 4)
                            _snprintf_s(makers + at, sizeof(makers) - at, _TRUNCATE, "...");
                    }

                    char match[256];
                    size_t mat = 0;
                    match[0] = 0;
                    for (int i = 0; i < kMaxProducersPerTeam && mat < sizeof(match) - 1; ++i)
                    {
                        const ProducerSnap& s = row[i];
                        if (s.rec == 0)
                            continue;
                        const int w = _snprintf_s(match + mat, sizeof(match) - mat, _TRUNCATE, "%s%u=%d",
                                                  mat ? "," : "", static_cast<unsigned>(s.producerId),
                                                  haveMakers ? (Matches(m, s.producerId) ? 1 : 0) : -1);
                        if (w < 0) break;
                        mat += static_cast<size_t>(w);
                    }
                    if (LineBudget())
                        Log(L"[AIPROBE] tick=%d team=%d N node=%d rem=%d type=%u name=%hs kind=%d acct=%d credit=%d "
                            L"makers=[%hs] match{pid=0/1}=[%hs]\n",
                            tick, team, nd.index, nd.remaining, nd.type, tname,
                            PrereqKind(nd.type), nd.account, nd.credit, makers, match[0] ? match : "no producers");
                }
                if (n == 0 && LineBudget())
                    Log(L"[AIPROBE] tick=%d team=%d N none pending (count=%d)\n", tick, team, total);
                if (n == kMaxNodesLogged && LineBudget())
                    Log(L"[AIPROBE] tick=%d team=%d N cap reached (%d logged, count=%d); later nodes not shown\n",
                        tick, team, n, total);
            }

            bool Install()
            {
                uint32_t fnIter = 0;
                const HookEngine::EngineRow rows[] = {
                    { "AiProducerIteratorNext", &fnIter },
                    { "AiTeamData", &g_ControlAddr },
                    { "AiTeamTable", &g_TeamTableAddr },
                    { "AiPrereqTable", &g_PrereqTableAddr },
                    { "AiPrereqCount", &g_PrereqCountAddr },
                    { "AiTickCounter", &g_TickAddr },
                };
                if (!HookEngine::BindEngineRows("AI producer probe", rows))
                    return false;
                if (!ExpectedBytesMatchAt(fnIter, kIterPrologue, sizeof(kIterPrologue)))
                {
                    Log(L"[AIPROBE] iterator bytes do not match this build; probe stands down\n");
                    return false;
                }
                // Optional: without the getter row, deployed logs -1 and slot68 carries the raw target.
                const HookEngine::EngineRow getter[] = { { "GameObjectIsDeployedGetter", &g_DeployedGetterAddr } };
                if (!HookEngine::BindEngineRows("AI producer probe (deployed getter)", getter) ||
                    !ExpectedBytesMatchAt(g_DeployedGetterAddr, kDeployedGetter, sizeof(kDeployedGetter)))
                {
                    Log(L"[AIPROBE] deployed getter not verified; deployed logs -1 with the raw slot target\n");
                    g_DeployedGetterAddr = 0;
                }
                return InstallInlineDetour32(g_IterDetour, fnIter, reinterpret_cast<void*>(IterHook),
                                             sizeof(kIterPrologue), kIterPrologue, sizeof(kIterPrologue),
                                             reinterpret_cast<void* volatile*>(&g_OrigIter));
            }
        }

        void InitializeAiProducerProbe()
        {
            if (g_Checked)
                return;
            g_Checked = true;
            wchar_t v[8] = {};
            const DWORD len = GetEnvironmentVariableW(L"OPENSHIM_AI_PRODUCER_PROBE", v, _countof(v));
            if (len != 1 || v[0] != L'1')
                return;
            g_Installed = Install();
            Log(L"[AIPROBE] AI producer probe %hs (read-only; dumps every %d AI ticks)\n",
                g_Installed ? "active" : "failed to install", kDumpIntervalTicks);
        }

        void TickAiProducerProbe()
        {
            if (!g_Installed)
                return;
            const int tick = ReadTick();
            if (tick < 0)
                return;
            if (g_LastDumpTick >= 0 && tick >= g_LastDumpTick && tick - g_LastDumpTick < kDumpIntervalTicks)
                return;
            g_LastDumpTick = tick;
            for (int team = 0; team < kTeamCount; ++team)
            {
                if (TeamIsAi(team))
                    DumpTeam(team, tick);
                for (int i = 0; i < kMaxProducersPerTeam; ++i)
                    g_Snaps[team][i] = ProducerSnap{};
            }
        }
    }
}
