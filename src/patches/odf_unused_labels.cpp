// odf_unused_labels.cpp
// BZR Open Shim - opt-in modder diagnostic that logs ODF labels present in an
// ODF file that were never requested under their section (#1522).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Off by default ([ODF] LogUnusedOdfLabels = 0). When disabled, no detours are
// installed and runtime cost is zero.

#include "odf_unused_labels.h"
#include "odf_unused_labels_policy.h"

#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "odf_compat.h"
#include "odf_item_hooks.h"
#include "openshim_events.h"
#include "shim_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace BZROpenShim::OdfUnusedLabels
{
    namespace
    {
        constexpr const char* kComponent = "ODFDIAG";
        constexpr int32_t kMaxTotalLogLines = 512;
        constexpr size_t kMaxLinesPerOdf = 16;

        // ParameterDB::OpenScope returns `this` in EAX (used by Lua OpenODF).
        using FnOpenScope = void*(__fastcall*)(void* scope, void* edx, const char* file);
        using FnPopScope = void(__fastcall*)(void* scope, void* edx);
        using FnRawGet = const char*(__fastcall*)(void* scope, void* edx, uint32_t sectionHash, uint32_t keyHash);

        FnOpenScope g_StockOpenScope = nullptr;
        FnPopScope g_StockPopScope = nullptr;
        FnRawGet g_StockRawGet = nullptr;

        InlineDetour32 g_OpenScopeDetour;
        InlineDetour32 g_PopScopeDetour;
        InlineDetour32 g_RawGetDetour;

        std::atomic<bool> g_Active{ false };
        bool g_LegacyRemapEnabled = true;

        struct OdfLookupRecord
        {
            std::string displayName;
            std::unordered_set<uint64_t> requestedPairs;
            std::unordered_map<uint32_t, std::vector<uint32_t>> requestedSectionsByKey;
            OdfParsedDocument parsedDoc;
            bool docLoadAttempted = false;
            bool docLoaded = false;
        };

        struct ActiveDbState
        {
            std::string lowerName;
            uint32_t openDepth = 0;
        };

        SRWLOCK g_Lock = SRWLOCK_INIT;
        std::unordered_map<void*, ActiveDbState> g_ActiveDbs;
        std::unordered_map<std::string, OdfLookupRecord> g_RecordsByOdf;
        std::vector<std::string> g_OdfOrder;
        std::unordered_set<std::string> g_ReportedOdfs;
        std::unordered_map<uint32_t, std::string> g_KnownSectionNames;
        volatile LONG g_LogBudget = kMaxTotalLogLines;

        bool IsEnabled()
        {
            bool enabled = false;
            TryGetUserConfigBool("ODF", "LogUnusedOdfLabels", enabled);
            if (EnvFlagEnabled("OPENSHIM_LOG_UNUSED_ODF_LABELS") || EnvFlagEnabled("BZR_LOG_UNUSED_ODF_LABELS"))
                enabled = true;
            return enabled;
        }

        void RollbackInlineDetour32(InlineDetour32& detour)
        {
            if (!detour.trampoline || !detour.target || detour.patchLen < 5)
                return;
            HookEngine::CodePatchLock lock;
            HookEngine::WriteMemory(static_cast<uint32_t>(detour.target),
                                    detour.original.data(), detour.patchLen);
        }

        void RecordLookupLocked(const std::string& lowerName, uint32_t sectionHash, uint32_t keyHash)
        {
            OdfLookupRecord& rec = g_RecordsByOdf[lowerName];
            rec.requestedPairs.insert(PackSectionKey(sectionHash, keyHash));
            auto& sections = rec.requestedSectionsByKey[keyHash];
            if (std::find(sections.begin(), sections.end(), sectionHash) == sections.end())
                sections.push_back(sectionHash);
        }

        void MergeInheritedLookupsLocked(
            const std::vector<std::string>& parentNames,
            std::unordered_set<std::string>& visited,
            std::unordered_set<uint64_t>& outPairs,
            std::unordered_map<uint32_t, std::vector<uint32_t>>& outByKey)
        {
            for (const std::string& parent : parentNames)
            {
                if (!visited.insert(parent).second)
                    continue;
                const auto it = g_RecordsByOdf.find(parent);
                if (it == g_RecordsByOdf.end())
                    continue;
                outPairs.insert(it->second.requestedPairs.begin(), it->second.requestedPairs.end());
                for (const auto& kv : it->second.requestedSectionsByKey)
                {
                    auto& dst = outByKey[kv.first];
                    for (uint32_t sh : kv.second)
                    {
                        if (std::find(dst.begin(), dst.end(), sh) == dst.end())
                            dst.push_back(sh);
                    }
                }
                if (it->second.docLoaded && !it->second.parsedDoc.parentOdfNames.empty())
                {
                    MergeInheritedLookupsLocked(it->second.parsedDoc.parentOdfNames,
                                                visited, outPairs, outByKey);
                }
            }
        }

        // Reads and parses an ODF once while the engine item archive is live.
        // Applies legacy section remapping to match what ParameterDB actually
        // parsed when [ODF] LegacySectionRemap is enabled.
        void EnsureOdfDocumentCached(const std::string& lowerName, const std::string& displayName)
        {
            if (!OdfItemHooksInstalled())
                return;

            std::string odfText;
            if (!OdfReadItemText(displayName.c_str(), odfText) || odfText.empty())
                return;

            if (g_LegacyRemapEnabled)
            {
                OdfCompat::Options opt;
                opt.remapLegacySections = true;
                opt.logUnknownSections = false;
                opt.guardCrashValues = false;
                const OdfCompat::ProcessResult normalized =
                    OdfCompat::ProcessOdfText(displayName.c_str(), odfText.data(), odfText.size(), opt);
                if (normalized.changed)
                    odfText = normalized.text;
            }

            OdfParsedDocument doc = ParseOdfDocument(odfText);

            AcquireSRWLockExclusive(&g_Lock);
            auto it = g_RecordsByOdf.find(lowerName);
            if (it != g_RecordsByOdf.end() && !it->second.docLoaded)
            {
                it->second.parsedDoc = std::move(doc);
                it->second.docLoaded = true;
            }
            ReleaseSRWLockExclusive(&g_Lock);
        }

        void* __fastcall OpenScopeHook(void* scope, void* edx, const char* file)
        {
            void* const ret = g_StockOpenScope(scope, edx, file);
            if (!g_Active.load(std::memory_order_acquire) || !scope || !file || !file[0])
                return ret;

            void* const db = *reinterpret_cast<void* const*>(scope);
            if (!db)
                return ret;

            const std::string display(file);
            const std::string lower = ToLowerAscii(display);

            AcquireSRWLockExclusive(&g_Lock);
            ActiveDbState& st = g_ActiveDbs[db];
            st.lowerName = lower;
            ++st.openDepth;
            const auto ins = g_RecordsByOdf.emplace(lower, OdfLookupRecord{});
            if (ins.second)
                g_OdfOrder.push_back(lower);
            if (ins.first->second.displayName.empty())
                ins.first->second.displayName = display;
            ReleaseSRWLockExclusive(&g_Lock);
            return ret;
        }

        const char* __fastcall RawGetHook(void* scope, void* edx, uint32_t sectionHash, uint32_t keyHash)
        {
            const char* const value = g_StockRawGet(scope, edx, sectionHash, keyHash);
            if (!g_Active.load(std::memory_order_acquire) || !scope)
                return value;

            void* const db = *reinterpret_cast<void* const*>(scope);
            if (!db)
                return value;

            AcquireSRWLockExclusive(&g_Lock);
            const auto it = g_ActiveDbs.find(db);
            if (it != g_ActiveDbs.end() && !it->second.lowerName.empty())
                RecordLookupLocked(it->second.lowerName, sectionHash, keyHash);
            ReleaseSRWLockExclusive(&g_Lock);
            return value;
        }

        void __fastcall PopScopeHook(void* scope, void* edx)
        {
            void* const db = scope ? *reinterpret_cast<void* const*>(scope) : nullptr;
            g_StockPopScope(scope, edx);
            if (!g_Active.load(std::memory_order_acquire) || !db)
                return;

            std::string cacheLower;
            std::string cacheDisplay;
            {
                AcquireSRWLockExclusive(&g_Lock);
                const auto it = g_ActiveDbs.find(db);
                if (it != g_ActiveDbs.end())
                {
                    if (it->second.openDepth > 0)
                        --it->second.openDepth;
                    if (it->second.openDepth == 0)
                    {
                        const std::string lower = it->second.lowerName;
                        g_ActiveDbs.erase(it);
                        if (!lower.empty())
                        {
                            auto recIt = g_RecordsByOdf.find(lower);
                            if (recIt != g_RecordsByOdf.end() && !recIt->second.docLoadAttempted)
                            {
                                recIt->second.docLoadAttempted = true;
                                cacheLower = lower;
                                cacheDisplay = !recIt->second.displayName.empty()
                                    ? recIt->second.displayName
                                    : lower;
                            }
                        }
                    }
                }
                ReleaseSRWLockExclusive(&g_Lock);
            }

            if (!cacheLower.empty())
                EnsureOdfDocumentCached(cacheLower, cacheDisplay);
        }

        void SessionEventSink(const OpenShimEvent& event, void* /*user*/)
        {
            if (event.type == static_cast<uint32_t>(OpenShimEventType::SimSessionEnded))
                FlushOdfUnusedLabelDiag("mission-end");
        }
    } // namespace

    void FlushOdfUnusedLabelDiag(const char* reason)
    {
        if (!g_Active.load(std::memory_order_acquire))
            return;

        struct PendingReport
        {
            std::string displayName;
            OdfParsedDocument doc;
            std::unordered_set<uint64_t> mergedPairs;
            std::unordered_map<uint32_t, std::vector<uint32_t>> mergedByKey;
            std::unordered_map<uint32_t, std::string> sectionNames;
        };

        std::vector<PendingReport> batch;
        {
            AcquireSRWLockExclusive(&g_Lock);
            for (const std::string& lower : g_OdfOrder)
            {
                if (g_ReportedOdfs.count(lower) != 0)
                    continue;
                const auto recIt = g_RecordsByOdf.find(lower);
                if (recIt == g_RecordsByOdf.end() || !recIt->second.docLoaded)
                    continue;
                if (recIt->second.parsedDoc.entries.empty())
                {
                    g_ReportedOdfs.insert(lower);
                    continue;
                }

                g_ReportedOdfs.insert(lower);

                PendingReport item;
                item.displayName = !recIt->second.displayName.empty() ? recIt->second.displayName : lower;
                item.doc = recIt->second.parsedDoc;
                item.mergedPairs = recIt->second.requestedPairs;
                item.mergedByKey = recIt->second.requestedSectionsByKey;
                item.sectionNames = g_KnownSectionNames;

                std::unordered_set<std::string> visited;
                visited.insert(lower);
                MergeInheritedLookupsLocked(item.doc.parentOdfNames, visited, item.mergedPairs, item.mergedByKey);

                for (const OdfParsedEntry& e : item.doc.entries)
                    item.sectionNames.emplace(e.sectionHash, e.section);

                batch.push_back(std::move(item));
            }
            ReleaseSRWLockExclusive(&g_Lock);
        }

        if (batch.empty())
            return;

        size_t totalFindings = 0;
        size_t emittedLines = 0;
        std::vector<std::vector<OdfUnusedLabelFinding>> findingsByOdf;
        findingsByOdf.reserve(batch.size());
        for (const PendingReport& item : batch)
        {
            findingsByOdf.push_back(FindUnusedOdfLabels(
                item.doc, item.mergedPairs, item.mergedByKey, item.sectionNames));
            totalFindings += findingsByOdf.back().size();
        }

        const auto odfCounts = CountOdfsPerUnusedLabel(findingsByOdf);
        std::unordered_set<uint32_t> summarized;
        for (size_t i = 0; i < batch.size(); ++i)
        {
            const PendingReport& item = batch[i];
            std::vector<OdfUnusedLabelFinding> findings;
            for (OdfUnusedLabelFinding& f : findingsByOdf[i])
            {
                const uint32_t hash = HashParameterName(f.label);
                const size_t odfs = odfCounts.at(hash);
                if (odfs < kRepeatedLabelOdfCount)
                {
                    findings.push_back(std::move(f));
                    continue;
                }
                if (!summarized.insert(hash).second || InterlockedDecrement(&g_LogBudget) < 0)
                    continue;
                LogShimA(LogLevel::Info, kComponent,
                         "[ODFDIAG] %s was never read in %zu ODFs (first: %s:%u [%s])",
                         f.label.c_str(), odfs, item.displayName.c_str(), f.lineNumber, f.section.c_str());
                ++emittedLines;
            }
            if (findings.empty())
                continue;

            size_t emittedForOdf = 0;
            for (const OdfUnusedLabelFinding& f : findings)
            {
                if (emittedForOdf >= kMaxLinesPerOdf)
                {
                    if (InterlockedDecrement(&g_LogBudget) >= 0)
                    {
                        LogShimA(LogLevel::Info, kComponent,
                                 "[ODFDIAG] %s: %zu additional unused label(s) omitted (per-ODF cap %zu)",
                                 item.displayName.c_str(), findings.size() - emittedForOdf, kMaxLinesPerOdf);
                    }
                    break;
                }
                if (InterlockedDecrement(&g_LogBudget) < 0)
                    break;

                const std::string line = FormatUnusedOdfLabelFinding(item.displayName, f);
                LogShimA(LogLevel::Info, kComponent, "[ODFDIAG] %s", line.c_str());
                ++emittedForOdf;
                ++emittedLines;
            }
        }

        LogShimA(LogLevel::Info, kComponent,
                 "[ODFDIAG] flush (%s): scanned %zu ODF(s), wrote %zu line(s) for %zu unused label(s)",
                 reason ? reason : "manual", batch.size(), emittedLines, totalFindings);
    }

    void InstallOdfUnusedLabelDiag()
    {
        static bool done = false;
        if (done)
            return;
        done = true;

        if (!IsEnabled())
            return;

        bool remapLegacy = true;
        TryGetUserConfigBool("ODF", "LegacySectionRemap", remapLegacy);
        g_LegacyRemapEnabled = remapLegacy;

        const uint32_t openScopeAddr = HookEngine::ResolveNamedAddress("ParameterDB::OpenScope");
        const uint32_t popScopeAddr = HookEngine::ResolveNamedAddress("WeaponPresentation::PopScope");
        const uint32_t rawGetAddr = HookEngine::ResolveNamedAddress("WeaponPresentation::RawGet");
        if (!openScopeAddr || !popScopeAddr || !rawGetAddr)
        {
            LogShimA(LogLevel::Warn, kComponent,
                     "[ODFDIAG] disabled: ParameterDB resolves unavailable (open=0x%08X pop=0x%08X raw=0x%08X)",
                     openScopeAddr, popScopeAddr, rawGetAddr);
            return;
        }

        static constexpr uint8_t kOpenScopePrologue[5] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF };
        static constexpr uint8_t kPopScopePrologue[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x28 };
        static constexpr uint8_t kRawGetPrologue[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x18 };

        if (std::memcmp(reinterpret_cast<const void*>(static_cast<uintptr_t>(openScopeAddr)),
                        kOpenScopePrologue, sizeof(kOpenScopePrologue)) != 0 ||
            std::memcmp(reinterpret_cast<const void*>(static_cast<uintptr_t>(popScopeAddr)),
                        kPopScopePrologue, sizeof(kPopScopePrologue)) != 0 ||
            std::memcmp(reinterpret_cast<const void*>(static_cast<uintptr_t>(rawGetAddr)),
                        kRawGetPrologue, sizeof(kRawGetPrologue)) != 0)
        {
            LogShimA(LogLevel::Warn, kComponent,
                     "[ODFDIAG] disabled: ParameterDB prologue byte guard mismatch; leaving stock");
            return;
        }

        {
            AcquireSRWLockExclusive(&g_Lock);
            g_KnownSectionNames = BuildKnownSectionNameMap();
            ReleaseSRWLockExclusive(&g_Lock);
        }

        const bool openOk = InstallInlineDetour32(
            g_OpenScopeDetour, openScopeAddr, reinterpret_cast<void*>(&OpenScopeHook),
            sizeof(kOpenScopePrologue), kOpenScopePrologue, sizeof(kOpenScopePrologue),
            PublishTrampolineSlot(g_StockOpenScope));
        const bool popOk = openOk && InstallInlineDetour32(
            g_PopScopeDetour, popScopeAddr, reinterpret_cast<void*>(&PopScopeHook),
            sizeof(kPopScopePrologue), kPopScopePrologue, sizeof(kPopScopePrologue),
            PublishTrampolineSlot(g_StockPopScope));
        const bool rawOk = popOk && InstallInlineDetour32(
            g_RawGetDetour, rawGetAddr, reinterpret_cast<void*>(&RawGetHook),
            sizeof(kRawGetPrologue), kRawGetPrologue, sizeof(kRawGetPrologue),
            PublishTrampolineSlot(g_StockRawGet));

        if (!openOk || !popOk || !rawOk)
        {
            if (rawOk)
                RollbackInlineDetour32(g_RawGetDetour);
            if (popOk)
                RollbackInlineDetour32(g_PopScopeDetour);
            if (openOk)
                RollbackInlineDetour32(g_OpenScopeDetour);
            LogShimA(LogLevel::Warn, kComponent,
                     "[ODFDIAG] partial/failed install (open=%d pop=%d raw=%d); rolled back, diagnostic inactive",
                     openOk ? 1 : 0, popOk ? 1 : 0, rawOk ? 1 : 0);
            return;
        }

        g_Active.store(true, std::memory_order_release);
        SubscribeEvents(&SessionEventSink, nullptr);

        LogShimA(LogLevel::Info, kComponent,
                 "[ODFDIAG] installed: collecting ParameterDB lookups across opens and reporting when the next mission starts or the game exits "
                 "([ODF] LogUnusedOdfLabels = 1; budget=%d lines; legacyRemap=%d)",
                 kMaxTotalLogLines, g_LegacyRemapEnabled ? 1 : 0);
    }
} // namespace BZROpenShim::OdfUnusedLabels
