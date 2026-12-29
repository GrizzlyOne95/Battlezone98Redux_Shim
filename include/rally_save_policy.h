// rally_save_policy.h
// BZR Open Shim - rally points that survive a save: the side file and the
// restore after a load (no engine access). See producer_rally_points.cpp and
// save_side_data.cpp.
#pragma once

#include "save_side_data_policy.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace BZROpenShim
{
    namespace RallySave
    {
        inline constexpr size_t kOdfSize = 16;
        inline constexpr size_t kMaxRallies = 256;
        inline constexpr char kMagic[8] = { 'O', 'S', 'R', 'A', 'L', 'Y', '0', '1' };

        // Object handles change when a save is loaded, so a rally is kept with
        // what its producer is and where it stands.
        struct SavedRally
        {
            char odf[kOdfSize] = {};
            float producer[3] = {};
            float rally[3] = {};
        };

        inline bool IsFinite(const float (&v)[3])
        {
            return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
        }

        inline std::string Encode(const SaveSideData::SaveId& id, const std::vector<SavedRally>& rallies)
        {
            std::string out(kMagic, sizeof(kMagic));
            SaveSideData::Detail::Put(out, id.size);
            SaveSideData::Detail::Put(out, id.hash);
            SaveSideData::Detail::Put(out, static_cast<uint32_t>(rallies.size()));
            for (const SavedRally& entry : rallies)
            {
                out.append(entry.odf, kOdfSize);
                for (const float value : entry.producer)
                    SaveSideData::Detail::Put(out, value);
                for (const float value : entry.rally)
                    SaveSideData::Detail::Put(out, value);
            }
            return out;
        }

        // False, with `rallies` empty, for anything that is not a whole, valid
        // file.
        inline bool Decode(const std::string& in, SaveSideData::SaveId& id, std::vector<SavedRally>& rallies)
        {
            using SaveSideData::Detail::Take;
            rallies.clear();
            size_t at = sizeof(kMagic);
            uint32_t count = 0;
            if (in.size() < at || std::memcmp(in.data(), kMagic, sizeof(kMagic)) != 0 || !Take(in, at, id.size) ||
                !Take(in, at, id.hash) || !Take(in, at, count) || count > kMaxRallies)
                return false;
            for (uint32_t i = 0; i < count; ++i)
            {
                SavedRally entry;
                bool ok = in.size() - at >= kOdfSize;
                if (ok)
                {
                    std::memcpy(entry.odf, in.data() + at, kOdfSize);
                    at += kOdfSize;
                    ok = entry.odf[0] != '\0' && entry.odf[kOdfSize - 1] == '\0';
                }
                for (float& value : entry.producer)
                    ok = ok && Take(in, at, value);
                for (float& value : entry.rally)
                    ok = ok && Take(in, at, value);
                if (!ok || !IsFinite(entry.producer) || !IsFinite(entry.rally))
                {
                    rallies.clear();
                    return false;
                }
                rallies.push_back(entry);
            }
            if (at != in.size())
                rallies.clear();
            return at == in.size();
        }

        // A producer of the loaded world.
        struct Candidate
        {
            void* object = nullptr;
            char odf[kOdfSize] = {};
            float position[3] = {};
        };

        inline bool SameOdf(const char* a, const char* b)
        {
            for (;; ++a, ++b)
            {
                const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
                if (lower(*a) != lower(*b))
                    return false;
                if (*a == '\0')
                    return true;
            }
        }

        // A producer that was driving when the game was saved has moved a
        // little by the first tick; two producers never stand this close.
        inline constexpr float kMatchDistance = 8.0f;

        // The producer a saved rally belongs to: same ODF, nearest to where it
        // stood. Null when none is close enough.
        inline void* FindProducer(const SavedRally& saved, const std::vector<Candidate>& candidates)
        {
            void* best = nullptr;
            float bestSq = kMatchDistance * kMatchDistance;
            for (const Candidate& candidate : candidates)
            {
                if (!SameOdf(saved.odf, candidate.odf))
                    continue;
                const float dx = candidate.position[0] - saved.producer[0];
                const float dz = candidate.position[2] - saved.producer[2];
                const float distanceSq = dx * dx + dz * dz;
                if (distanceSq <= bestSq)
                {
                    bestSq = distanceSq;
                    best = candidate.object;
                }
            }
            return best;
        }

        // The rallies of the save being loaded, until they are back. The
        // mission's own start-up clears every rally (EXU's mission reset), so
        // for a while after the first playable tick a clear puts them back in
        // the queue instead of losing them.
        class Restore
        {
        public:
            static constexpr uint64_t kWindowMs = 20000;
            static constexpr uint64_t kRetryMs = 250;

            // Every mission load, with the rallies of its save or with none.
            void Load(std::vector<SavedRally> rallies)
            {
                m_rows.clear();
                for (SavedRally& rally : rallies)
                    m_rows.push_back({ rally, false });
                m_started = false;
                m_lastTry = 0;
            }

            // The player set or cleared a rally: what they see now stands.
            void Drop() { m_rows.clear(); }

            void OnTableCleared()
            {
                for (Row& row : m_rows)
                    row.applied = false;
            }

            bool Waiting() const { return !m_rows.empty(); }

            // Once per playable tick. True when it is time to look for
            // producers that have no rally yet.
            bool Due(uint64_t now)
            {
                if (m_rows.empty())
                    return false;
                if (!m_started)
                {
                    m_started = true;
                    m_start = now;
                }
                else if (now - m_start > kWindowMs)
                {
                    m_rows.clear();
                    return false;
                }
                else if (now - m_lastTry < kRetryMs)
                {
                    return false;
                }
                m_lastTry = now;
                for (const Row& row : m_rows)
                    if (!row.applied)
                        return true;
                return false;
            }

            // Calls apply(rally), which returns whether it was set, for each
            // rally still missing. Returns how many were set.
            template <typename Apply>
            int Try(Apply&& apply)
            {
                int applied = 0;
                for (Row& row : m_rows)
                {
                    if (row.applied || !apply(row.rally))
                        continue;
                    row.applied = true;
                    ++applied;
                }
                return applied;
            }

        private:
            struct Row
            {
                SavedRally rally;
                bool applied = false;
            };
            std::vector<Row> m_rows;
            bool m_started = false;
            uint64_t m_start = 0;
            uint64_t m_lastTry = 0;
        };
    }
}
