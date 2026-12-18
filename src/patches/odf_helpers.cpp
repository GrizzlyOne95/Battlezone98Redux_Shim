// odf_helpers.cpp
// BZR Open Shim - content root and ODF helpers: the addon/mods/
// packaged_mods/Workshop content root candidates, the ODF search path,
// ODF token normalisation and file resolution, and the float/bool ODF
// value parsers, split out of bzr_hooks.cpp.
#include "bzr_hooks.h"
#include "env_switch_table.h"
#include "bool_token.h"
#include "bzr_object_layout.h"
#include "bzr_hooks_internal.h"
#include "odf_item_hooks.h"
#include "engine_globals.h"
#include "game_state.h"
#include "openshim_ini.h"
#include "openshim_preset_migration.h"
#include "openshim_assets.h"
#include "terrain_proxy.h"
#include "terrain_tile_blend.h"
#include "bzr_options_ui.h"
#include "remembered_mesh_bounds_table.h"
#include "patches.h"
#include "patcher.h"
#include "fog_wake_feature.h"
#include "mp_vehicle_preview_fix.h"
#include "shim_log.h"
#include "x86_length.h"
#include "ogre_shader_cache.h"
#include "ogre_enhanced_light_selection.h"
#include "render_effect_intent.h"
#include "render_profile_runtime.h"
#include "native_ui.h"
#include "../engine/native_ui_validation.h"
#include "ogre_animation_profiler.h"
#include "ogre_profiler_algorithms.h"
#include "weapon_convergence.h"
#include "headlight_falloff.h"
#include "shadow_far_distance.h"
#include "sun_flash.h"
#include "chunk_batch_invalidation.h"
#include "ai_range_policy.h"
#include "lcbench_safety_policy.h"
#include "hook_engine.h"
#include "memory_access.h"
#include "ui_performance.h"
#include "openshim_events.h"
#include "player_kill_trace.h"
#include "net_optimizer.h"
#include "pond_class_label.h"
#include "odf_search_path.h"
#include "des_reader.h"
#include "briefing_pages_policy.h"

#include <Windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <array>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <intrin.h>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <climits>
#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <unordered_set>
#include <unordered_map>
#include <vector>

namespace BZROpenShim
{
    namespace Hooks
    {
        void AppendUniquePath(std::vector<std::filesystem::path>& paths, const std::filesystem::path& candidate)
        {
            if (candidate.empty())
                return;

            if (std::find(paths.begin(), paths.end(), candidate) != paths.end())
                return;

            paths.push_back(candidate);
        }

        static std::filesystem::path TryGetWorkshopContentDirectory(const std::filesystem::path& gameDir)
        {
            if (gameDir.empty())
                return {};

            const auto normalized = gameDir.lexically_normal().string();
            std::string lower = normalized;
            std::transform(lower.begin(), lower.end(), lower.begin(),
                [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });

            constexpr const char* kSteamCommonMarker = "\\steamapps\\common\\";
            const size_t markerPos = lower.find(kSteamCommonMarker);
            if (markerPos == std::string::npos)
                return {};

            return std::filesystem::path(normalized.substr(0, markerPos)) /
                "steamapps" / "workshop" / "content" / "301650";
        }

        static void AppendImmediateSubdirectories(
            const std::filesystem::path& parent,
            std::vector<std::filesystem::path>& results)
        {
            if (parent.empty())
                return;

            std::error_code ec;
            if (!std::filesystem::exists(parent, ec) || ec)
                return;

            for (std::filesystem::directory_iterator it(parent, ec), end;
                 !ec && it != end;
                 it.increment(ec))
            {
                if (ec)
                    break;

                const auto& entry = *it;
                if (entry.is_directory(ec) && !ec)
                    AppendUniquePath(results, entry.path());
            }
        }

        std::vector<std::filesystem::path> GetCampaignContentRootCandidates(
            const std::filesystem::path& gameDir)
        {
            std::vector<std::filesystem::path> candidates;
            if (gameDir.empty())
                return candidates;

            AppendImmediateSubdirectories(gameDir / "addon", candidates);
            AppendImmediateSubdirectories(gameDir / "mods", candidates);
            AppendImmediateSubdirectories(gameDir / "packaged_mods", candidates);
            AppendImmediateSubdirectories(TryGetWorkshopContentDirectory(gameDir), candidates);
            return candidates;
        }

        std::vector<std::filesystem::path> GetProducerOdfDirectoryCandidates()
        {
            std::vector<std::filesystem::path> candidates;

            const auto moduleDir = GetMainModuleDirectory();
            if (moduleDir.empty())
                return candidates;

            return OdfSearchPath::BuildOdfDirectoryCandidates(
                GetCampaignContentRootCandidates(moduleDir), moduleDir);
        }

        bool TryParseFloatValue(const char* value, float& out)
        {
            if (!value || !*value)
                return false;

            char* end = nullptr;
            const float parsed = std::strtof(value, &end);
            if (end == value)
                return false;

            while (end && *end && std::isspace(static_cast<unsigned char>(*end)))
                ++end;

            if (end && *end == 'f' && end[1] == '\0')
                ++end;

            if (end && *end != '\0')
                return false;

            out = parsed;
            return std::isfinite(out);
        }

        bool TryParseBoolValue(const char* value, bool& out)
        {
            return BZROpenShim::BoolToken::TryParse(value, out);
        }

        bool TryGetObjectOdfToken(void* objectPtr, char (&outToken)[kProducerBuildMenuTokenLen + 1])
        {
            outToken[0] = '\0';
            if (!objectPtr)
                return false;

            // Use the same GameObject -> class virtual lookup as the validated
            // engine-flame ODF path. The tempting raw object+0xF8/class+0x20
            // chain identifies a different class record for Craft instances
            // and produces plausible-looking garbage instead of the ODF name.
            char rawOdf[kGameObjectClassOdfNameMax + 1] = {};
            if (!TryGetCraftOdfName(objectPtr, rawOdf, sizeof(rawOdf)))
                return false;

            const ProducerBuildMenuEntry entry = NormalizeProducerBuildMenuToken(rawOdf);
            if (!entry.hasValue)
                return false;

            strncpy_s(outToken, entry.token, _TRUNCATE);
            return true;
        }

        bool TryNormalizeQuotedStringValue(const char* value,
                                                  char* out,
                                                  size_t outSize)
        {
            if (!value || !out || outSize == 0)
                return false;

            out[0] = '\0';

            const char* start = value;
            while (*start && std::isspace(static_cast<unsigned char>(*start)))
                ++start;

            const char* end = start + std::strlen(start);
            while (end > start && std::isspace(static_cast<unsigned char>(end[-1])))
                --end;

            if (end <= start)
                return false;

            if ((*start == '"' || *start == '\'') && end > start + 1 && end[-1] == *start)
            {
                ++start;
                --end;
            }

            size_t outIndex = 0;
            while (start < end && outIndex + 1 < outSize)
            {
                out[outIndex++] = static_cast<char>(
                    std::tolower(static_cast<unsigned char>(*start++)));
            }
            out[outIndex] = '\0';

            return outIndex > 0;
        }

        ProducerBuildMenuEntry NormalizeQuotedOdfToken(const char* value)
        {
            char normalized[64] = {};
            if (!TryNormalizeQuotedStringValue(value, normalized, sizeof(normalized)))
                return {};

            return NormalizeProducerBuildMenuToken(normalized);
        }

        // Resolving an ODF used to enumerate every addon/mods/packaged_mods/
        // Workshop root and then stat two names in each candidate directory.
        // AI tuning does that for each craft, weapon and ordnance it meets for
        // the first time, so the first engagements of a mission paid it on
        // the game thread. The directories are now snapshotted once and
        // re-snapshotted off-thread whenever a world goes live, so a mod
        // change between missions is still picked up.
        static SRWLOCK g_OdfIndexLock = SRWLOCK_INIT;
        static std::shared_ptr<const OdfSearchPath::OdfDirectoryIndex> g_OdfIndex;
        static volatile long g_OdfIndexRebuildInFlight = 0;
        // Bumped on every publish. Caches of values parsed from ODF files
        // compare it and drop their entries when it moves: the index is
        // rebuilt off-thread when a world goes live, so an entry (a miss
        // included) resolved against the previous mission's snapshot would
        // otherwise stick for the rest of the process.
        static volatile long g_OdfIndexGeneration = 0;

        static std::shared_ptr<const OdfSearchPath::OdfDirectoryIndex> BuildOdfIndexSnapshot()
        {
            return std::make_shared<const OdfSearchPath::OdfDirectoryIndex>(
                OdfSearchPath::BuildOdfDirectoryIndex(GetProducerOdfDirectoryCandidates()));
        }

        static void PublishOdfIndex(std::shared_ptr<const OdfSearchPath::OdfDirectoryIndex> index)
        {
            AcquireSRWLockExclusive(&g_OdfIndexLock);
            g_OdfIndex = std::move(index);
            ReleaseSRWLockExclusive(&g_OdfIndexLock);
            InterlockedIncrement(&g_OdfIndexGeneration);
        }

        long OdfIndexGeneration()
        {
            return InterlockedCompareExchange(&g_OdfIndexGeneration, 0, 0);
        }

        static std::shared_ptr<const OdfSearchPath::OdfDirectoryIndex> GetOdfIndex()
        {
            AcquireSRWLockShared(&g_OdfIndexLock);
            std::shared_ptr<const OdfSearchPath::OdfDirectoryIndex> index = g_OdfIndex;
            ReleaseSRWLockShared(&g_OdfIndexLock);
            if (index)
                return index;

            // First lookup before any background build finished.
            index = BuildOdfIndexSnapshot();
            PublishOdfIndex(index);
            return index;
        }

        static DWORD WINAPI OdfIndexRebuildThreadProc(LPVOID)
        {
            try
            {
                PublishOdfIndex(BuildOdfIndexSnapshot());
            }
            catch (...)
            {
                // Keep the previous snapshot; a lookup builds one if none exists.
            }
            InterlockedExchange(&g_OdfIndexRebuildInFlight, 0);
            return 0;
        }

        void RequestOdfIndexRebuild()
        {
            if (InterlockedCompareExchange(&g_OdfIndexRebuildInFlight, 1, 0) != 0)
                return;

            HANDLE thread = CreateThread(nullptr, 0, OdfIndexRebuildThreadProc, nullptr, 0, nullptr);
            if (!thread)
            {
                InterlockedExchange(&g_OdfIndexRebuildInFlight, 0);
                return;
            }
            CloseHandle(thread);
        }

        void TickOdfIndexWorldEdge()
        {
            static bool s_WorldWasLive = false;
            const bool live = SatelliteWorldIsLive();
            if (live == s_WorldWasLive)
                return;
            s_WorldWasLive = live;
            if (live)
                RequestOdfIndexRebuild();
        }

        bool TryResolveOdfFilePath(const char* odfToken, std::filesystem::path& outPath)
        {
            outPath.clear();

            const ProducerBuildMenuEntry odfKey = NormalizeQuotedOdfToken(odfToken);
            if (!odfKey.hasValue)
                return false;

            return FindIndexedOdfFile(odfKey.token, outPath);
        }

        bool ReadOdfTextForToken(const char* odfToken, std::string& out, std::string* source)
        {
            out.clear();
            const ProducerBuildMenuEntry odfKey = NormalizeQuotedOdfToken(odfToken);
            if (!odfKey.hasValue)
                return false;
            // Callers pass names that often are not ODFs (a weapon's baseName
            // usually names its model), and the engine logs "Couldn't find
            // file" for every miss (#1607). Ask silently first. The silent
            // lookup refuses names over kMaxNameLength, so a longer ODF name
            // (b_XnukeGND_b.odf) skips it and the game answers, as before.
            const std::string odfName = std::string(odfKey.token) + ".odf";
            if (odfName.size() <= BriefingPagesPolicy::kMaxNameLength &&
                OdfItemHooksInstalled() && DesReader::Bind() &&
                !DesReader::ResourceExists(odfName))
                return false;
            if (OdfReadItemText((std::string(odfKey.token) + ".odf").c_str(), out))
            {
                if (source)
                    *source = "game";
                return true;
            }
            // The game could have answered and has no such ODF. A file from a mod
            // it is not using would be the wrong one.
            if (OdfItemHooksInstalled())
                return false;
            std::filesystem::path path;
            if (!FindIndexedOdfFile(odfKey.token, path))
                return false;
            std::ifstream file(path, std::ios::binary);
            if (!file)
                return false;
            out.assign(std::istreambuf_iterator<char>(file), {});
            if (source)
                *source = path.string();
            return true;
        }

        bool FindIndexedOdfFile(const std::string& token, std::filesystem::path& outPath)
        {
            outPath.clear();
            const auto index = GetOdfIndex();
            return index && OdfSearchPath::FindOdfFileInIndex(*index, token, outPath);
        }
    }

}
