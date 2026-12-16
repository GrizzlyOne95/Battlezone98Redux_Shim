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
#include "odf_item_hooks.h"
#include "shim_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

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

        using FnOpenScope = void(__fastcall*)(void* scope, void* edx, const char* file);
        using FnPopScope = void(__fastcall*)(void* scope, void* edx);
        using FnRawGet = const char*(__fastcall*)(void* scope, void* edx, uint32_t sectionHash, uint32_t keyHash);

        FnOpenScope g_StockOpenScope = nullptr;
        FnPopScope g_StockPopScope = nullptr;
        FnRawGet g_StockRawGet = nullptr;

        InlineDetour32 g_OpenScopeDetour;
        InlineDetour32 g_PopScopeDetour;
        InlineDetour32 g_RawGetDetour;

        struct OdfLookupRecord
        {
            std::string displayName;
            std::unordered_set<uint64_t> requestedPairs;
            std::unordered_map<uint32_t, std::vector<uint32_t>> requestedSectionsByKey;
        };

        struct ActiveDbState
        {
            std::string lowerName;
            uint32_t openDepth = 0;
        };

        SRWLOCK g_Lock = SRWLOCK_INIT;
        std::unordered_map<void*, ActiveDbState> g_ActiveDbs;
        std::unordered_map<std::string, OdfLookupRecord> g_RecordsByOdf;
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
            }
        }

        void ReportUnusedLabelsForOdf(const std::string& lowerName, const std::string& displayName)
        {
            if (g_LogBudget <= 0 || !OdfItemHooksInstalled())
                return;

            std::string odfText;
            if (!OdfReadItemText(displayName.c_str(), odfText) || odfText.empty())
                return;

            const OdfParsedDocument doc = ParseOdfDocument(odfText);
            if (doc.entries.empty())
                return;

            std::unordered_set<uint64_t> mergedPairs;
            std::unordered_map<uint32_t, std::vector<uint32_t>> mergedByKey;
            std::unordered_map<uint32_t, std::string> sectionNames;

            {
                AcquireSRWLockShared(&g_Lock);
                const auto it = g_RecordsByOdf.find(lowerName);
                if (it != g_RecordsByOdf.end())
                {
                    mergedPairs = it->second.requestedPairs;
                    mergedByKey = it->second.requestedSectionsByKey;
                }
                std::unordered_set<std::string> visited;
                visited.insert(lowerName);
                MergeInheritedLookupsLocked(doc.parentOdfNames, visited, mergedPairs, mergedByKey);
                sectionNames = g_KnownSectionNames;
                ReleaseSRWLockShared(&g_Lock);
            }

            // Include sections declared in this ODF itself so custom section
            // names also resolve cleanly.
            for (const OdfParsedEntry& e : doc.entries)
                sectionNames.emplace(e.sectionHash, e.section);

            const auto findings = FindUnusedOdfLabels(doc, mergedPairs, mergedByKey, sectionNames);
            if (findings.empty())
                return;

            size_t emitted = 0;
            for (const OdfUnusedLabelFinding& f : findings)
            {
                if (emitted >= kMaxLinesPerOdf)
                {
                    if (InterlockedDecrement(&g_LogBudget) >= 0)
                    {
                        LogShimA(LogLevel::Info, kComponent,
                                 "[ODFDIAG] %s: %zu additional unused label(s) omitted (per-ODF cap %zu)",
                                 displayName.c_str(), findings.size() - emitted, kMaxLinesPerOdf);
                    }
                    break;
                }
                if (InterlockedDecrement(&g_LogBudget) < 0)
                    break;

                const std::string line = FormatUnusedOdfLabelFinding(displayName, f);
                LogShimA(LogLevel::Info, kComponent, "[ODFDIAG] %s", line.c_str());
                ++emitted;
            }
        }

        void __fastcall OpenScopeHook(void* scope, void* edx, const char* file)
        {
            g_StockOpenScope(scope, edx, file);
            if (!scope || !file || !file[0])
                return;

            void* const db = *reinterpret_cast<void* const*>(scope);
            if (!db)
                return;

            const std::string display(file);
            const std::string lower = ToLowerAscii(display);

            AcquireSRWLockExclusive(&g_Lock);
            ActiveDbState& st = g_ActiveDbs[db];
            st.lowerName = lower;
            ++st.openDepth;
            auto& rec = g_RecordsByOdf[lower];
            if (rec.displayName.empty())
                rec.displayName = display;
            ReleaseSRWLockExclusive(&g_Lock);
        }

        const char* __fastcall RawGetHook(void* scope, void* edx, uint32_t sectionHash, uint32_t keyHash)
        {
            const char* const value = g_StockRawGet(scope, edx, sectionHash, keyHash);
            if (!scope)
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
            if (!db)
                return;

            std::string reportLower;
            std::string reportDisplay;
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
                        if (!lower.empty() && g_ReportedOdfs.insert(lower).second)
                        {
                            reportLower = lower;
                            const auto recIt = g_RecordsByOdf.find(lower);
                            reportDisplay = (recIt != g_RecordsByOdf.end() && !recIt->second.displayName.empty())
                                ? recIt->second.displayName
                                : lower;
                        }
                    }
                }
                ReleaseSRWLockExclusive(&g_Lock);
            }

            if (!reportLower.empty())
                ReportUnusedLabelsForOdf(reportLower, reportDisplay);
        }
    } // namespace

    void InstallOdfUnusedLabelDiag()
    {
        static bool done = false;
        if (done)
            return;
        done = true;

        if (!IsEnabled())
            return;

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
        const bool popOk = InstallInlineDetour32(
            g_PopScopeDetour, popScopeAddr, reinterpret_cast<void*>(&PopScopeHook),
            sizeof(kPopScopePrologue), kPopScopePrologue, sizeof(kPopScopePrologue),
            PublishTrampolineSlot(g_StockPopScope));
        const bool rawOk = InstallInlineDetour32(
            g_RawGetDetour, rawGetAddr, reinterpret_cast<void*>(&RawGetHook),
            sizeof(kRawGetPrologue), kRawGetPrologue, sizeof(kRawGetPrologue),
            PublishTrampolineSlot(g_StockRawGet));

        if (!openOk || !popOk || !rawOk)
        {
            LogShimA(LogLevel::Warn, kComponent,
                     "[ODFDIAG] partial/failed install (open=%d pop=%d raw=%d); unused-label diagnostic inactive",
                     openOk ? 1 : 0, popOk ? 1 : 0, rawOk ? 1 : 0);
            return;
        }

        LogShimA(LogLevel::Info, kComponent,
                 "[ODFDIAG] installed: logging ODF labels never read under their section "
                 "([ODF] LogUnusedOdfLabels = 1; budget=%d lines)",
                 kMaxTotalLogLines);
    }
} // namespace BZROpenShim::OdfUnusedLabels
