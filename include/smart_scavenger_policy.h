#pragma once
// smart_scavenger_policy.h
// Rules behind two parts of [SinglePlayer] SmartScavengerPathing ("Smarter
// Scavengers"), the engine side of which is src/patches/ai_odf_tuning.cpp.
// Ideas credited to bowz.
//
// Scrap claims (#1698). Stock RecycleTask::InitLookingForScrap picks the
// nearest scrap for each scavenger on its own, so two scavengers of a team
// often drive to the same piece. A scavenger in GotoScrap refreshes a claim
// on its scrap; the scrap score adds kClaimedScrapPenalty (metres of path)
// for scrap that another scavenger of the same team holds. A claimed piece
// is still taken when nothing else is near: the penalty orders, it never
// rejects. A claim lapses kClaimLifetimeSeconds after its last refresh
// (picked up, destroyed, new order), and a task that refreshes a new scrap
// gives up its old claim at once.
//
// Drop-off by route (#1699). Stock GetClosestScrapDropoff returns the
// deployed Recycler unless a team silo is closer in a straight line, once
// per trip. ChooseDropoff picks among the same candidates by planned route
// length instead, and keeps the stock pick unless another is clearly shorter
// (kSwitchMinGain metres and kSwitchMinRatio of the stock route). A
// candidate whose plan comes back bad is not rejected (a building's own
// cell can read as blocked) but scores kBadPathFactor times its straight
// distance. While hauling, the choice is re-checked every kRecheckSeconds;
// a scavenger within kNoRecheckDistance of its drop-off keeps it. A switch
// decided by a re-check is handed to the re-pick for kPendingPickSeconds
// (PendingPick), so the re-pick cannot land on another target and flip back.
//
// No Windows or engine calls; tests/smart_scavenger_policy_tests.cpp.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <unordered_map>

namespace BZROpenShim
{
    namespace SmartScavengerPolicy
    {
        // --- Scrap claims ---------------------------------------------------
        constexpr float kClaimLifetimeSeconds = 2.0f;
        constexpr float kClaimedScrapPenalty = 150.0f;
        constexpr size_t kClaimSweepSize = 256;
        constexpr size_t kTaskTableCap = 512;

        class ScrapClaims
        {
        public:
            // The claimant (a RecycleTask address) holds scrapHandle for its
            // team. An unexpired claim by another task of the same team is
            // kept: the first scavenger to commit keeps the piece. Claims are
            // per team, so two teams heading for one piece don't overwrite
            // each other.
            void Refresh(int scrapHandle, uintptr_t task, int team, float now)
            {
                if (scrapHandle == 0 || task == 0 || !std::isfinite(now))
                    return;
                const uint64_t key = Key(team, scrapHandle);
                auto held = m_byTask.find(task);
                if (held != m_byTask.end() && held->second != key)
                {
                    auto old = m_byScrap.find(held->second);
                    if (old != m_byScrap.end() && old->second.task == task)
                        m_byScrap.erase(old);
                }
                if (m_byTask.size() > kTaskTableCap)
                    m_byTask.clear();
                m_byTask[task] = key;
                auto it = m_byScrap.find(key);
                if (it != m_byScrap.end() && it->second.task != task && now < it->second.expires)
                    return;
                m_byScrap[key] = { task, now + kClaimLifetimeSeconds };
                if (m_byScrap.size() > kClaimSweepSize)
                    Sweep(now);
            }

            bool ClaimedByOther(int scrapHandle, uintptr_t task, int team, float now) const
            {
                if (scrapHandle == 0 || !std::isfinite(now))
                    return false;
                auto it = m_byScrap.find(Key(team, scrapHandle));
                return it != m_byScrap.end() && it->second.task != task && now < it->second.expires;
            }

            float Penalty(int scrapHandle, uintptr_t task, int team, float now) const
            {
                return ClaimedByOther(scrapHandle, task, team, now) ? kClaimedScrapPenalty : 0.0f;
            }

            void Sweep(float now)
            {
                for (auto it = m_byScrap.begin(); it != m_byScrap.end();)
                {
                    // Expired, or from a clock that has since gone back (a new mission).
                    if (!std::isfinite(now) || now >= it->second.expires ||
                        now < it->second.expires - 2.0f * kClaimLifetimeSeconds)
                    {
                        it = m_byScrap.erase(it);
                    }
                    else
                    {
                        ++it;
                    }
                }
                for (auto it = m_byTask.begin(); it != m_byTask.end();)
                {
                    auto claim = m_byScrap.find(it->second);
                    if (claim == m_byScrap.end() || claim->second.task != it->first)
                        it = m_byTask.erase(it);
                    else
                        ++it;
                }
            }

            void Clear()
            {
                m_byScrap.clear();
                m_byTask.clear();
            }

            size_t Size() const { return m_byScrap.size(); }
            size_t TaskCount() const { return m_byTask.size(); }

        private:
            static uint64_t Key(int team, int scrapHandle)
            {
                return (static_cast<uint64_t>(static_cast<uint32_t>(team)) << 32) |
                       static_cast<uint64_t>(static_cast<uint32_t>(scrapHandle));
            }

            struct Claim
            {
                uintptr_t task = 0;
                float expires = 0.0f;
            };
            std::unordered_map<uint64_t, Claim> m_byScrap;
            std::unordered_map<uintptr_t, uint64_t> m_byTask;
        };

        // --- Drop-off by route ----------------------------------------------
        constexpr size_t kMaxCandidates = 8;
        constexpr size_t kMaxPlansPerChoice = 4;
        constexpr float kBadPathFactor = 3.0f;
        constexpr float kSwitchMinGain = 40.0f;
        constexpr float kSwitchMinRatio = 0.8f;
        constexpr float kRecheckSeconds = 4.0f;
        constexpr float kNoRecheckDistance = 60.0f;

        struct Candidate
        {
            const void* object = nullptr;
            float straight = 0.0f;  // metres, XZ
            bool planned = false;   // a route plan was made for it
            bool badPath = false;
            float pathLength = 0.0f;
        };

        inline float RouteScore(const Candidate& c)
        {
            if (!std::isfinite(c.straight) || c.straight < 0.0f)
                return INFINITY;
            if (!c.planned)
                return c.straight;
            if (c.badPath || !std::isfinite(c.pathLength) || c.pathLength <= 0.0f)
                return c.straight * kBadPathFactor;
            // A route is never shorter than the straight line it measures.
            return c.pathLength < c.straight ? c.straight : c.pathLength;
        }

        // Index of the candidate to drive to, or -1 for "keep the stock
        // pick". stockIndex is the stock answer's slot, -1 when it is not
        // among the candidates. Only planned candidates can win over it.
        inline int ChooseDropoff(const Candidate* candidates, size_t count, int stockIndex)
        {
            if (!candidates || count == 0)
                return -1;
            int best = -1;
            float bestScore = INFINITY;
            for (size_t i = 0; i < count; ++i)
            {
                if (!candidates[i].planned)
                    continue;
                const float s = RouteScore(candidates[i]);
                if (s < bestScore)
                {
                    bestScore = s;
                    best = static_cast<int>(i);
                }
            }
            if (best < 0)
                return -1;
            if (stockIndex < 0 || static_cast<size_t>(stockIndex) >= count)
                return best;
            if (best == stockIndex)
                return stockIndex;
            const float stockScore = RouteScore(candidates[stockIndex]);
            if (!std::isfinite(stockScore))
                return best;
            const bool clearlyShorter =
                stockScore - bestScore >= kSwitchMinGain &&
                bestScore <= stockScore * kSwitchMinRatio;
            return clearlyShorter ? best : stockIndex;
        }

        // Order candidates nearest first (insertion sort; count is small).
        inline void SortByStraight(Candidate* candidates, size_t count)
        {
            for (size_t i = 1; i < count; ++i)
            {
                Candidate key = candidates[i];
                size_t j = i;
                while (j > 0 && candidates[j - 1].straight > key.straight)
                {
                    candidates[j] = candidates[j - 1];
                    --j;
                }
                candidates[j] = key;
            }
        }

        constexpr float kPendingPickSeconds = 1.0f;

        // A drop-off a re-check chose, for the InitGotoRecycler re-pick that
        // its nextState = 3 triggers. Taken once.
        struct PendingPick
        {
            int handle = 0;
            float until = 0.0f;
        };

        inline bool TakePending(PendingPick& pending, float now, int& outHandle)
        {
            outHandle = 0;
            const bool live = pending.handle != 0 && std::isfinite(now) && now <= pending.until;
            if (live)
                outHandle = pending.handle;
            pending = PendingPick{};
            return live;
        }

        struct RecheckState
        {
            float nextCheck = 0.0f;
        };

        // True when a hauling scavenger should re-run the drop-off choice now.
        inline bool RecheckDue(RecheckState& state, float now, float distanceToDropoff)
        {
            if (!std::isfinite(now))
                return false;
            if (state.nextCheck <= 0.0f)
            {
                state.nextCheck = now + kRecheckSeconds;
                return false;
            }
            if (now < state.nextCheck)
                return false;
            state.nextCheck = now + kRecheckSeconds;
            return !(std::isfinite(distanceToDropoff) && distanceToDropoff <= kNoRecheckDistance);
        }
    }
}
