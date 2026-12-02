#pragma once

// Pure policy for AIStrandedCredit ([Fixes], src/patches/ai_stranded_credit.cpp).
//
// The AIP planner buys a build-list node only from that node's own account
// (cost <= credit[account]). Income is split across accounts 1..31 by budget, so
// accounts whose wants are met pile up credit while the accounts that still want
// something can stay below cost forever once team scrap sits at its cap. Plan()
// moves credit from accounts with no pending node to the pending nodes that the
// moved credit makes affordable, in build-list order. Account 0 is the team total
// and is never read as a donor nor written.

#include <cstdint>

namespace BZROpenShim
{
    namespace AiStrandedCreditPolicy
    {
        constexpr int kAccounts = 32;
        // AIBuild_CostOfObject returns this for a type that is neither unit nor building.
        constexpr int kUnbuildableCost = 1000000000;
        // A team must go this long (planner-active time) without a purchase, and this
        // long since its last move, before credit is moved again.
        constexpr uint64_t kStallMs = 60000;
        constexpr uint64_t kMinIntervalMs = 60000;
        // Gaps between planner ticks longer than this (pause, load, alt-tab) count as
        // this much, so a paused game does not run the stall clock.
        constexpr uint64_t kMaxTickGapMs = 1000;

        struct Node
        {
            int remaining = 0; // > 0: still wanted after this planner tick
            int account = 0;
            int cost = 0;
        };

        struct Plan
        {
            int delta[kAccounts] = {}; // added to credit[a]; delta[0] is always 0
            int moved = 0;             // total credit moved (sum of positive deltas)
            uint32_t fromMask = 0;     // bit a: account a gave credit
            uint32_t toMask = 0;       // bit a: account a received credit
        };

        inline bool IsSpendAccount(int a)
        {
            return a >= 1 && a < kAccounts;
        }

        inline Plan Compute(const int (&credit)[kAccounts], const Node* nodes, int nodeCount)
        {
            Plan plan;
            bool pending[kAccounts] = {};
            for (int i = 0; i < nodeCount; ++i)
            {
                if (nodes[i].remaining > 0 && IsSpendAccount(nodes[i].account))
                    pending[nodes[i].account] = true;
            }

            int64_t pool = 0;
            for (int a = 1; a < kAccounts; ++a)
            {
                if (!pending[a] && credit[a] > 0)
                    pool += credit[a];
            }
            if (pool <= 0)
                return plan;

            // Receivers: fund each unaffordable node in build-list order, only when the
            // pool covers its whole deficit, so every moved credit enables a purchase.
            int64_t need = 0;
            for (int i = 0; i < nodeCount; ++i)
            {
                const Node& n = nodes[i];
                if (n.remaining <= 0 || !IsSpendAccount(n.account) || n.cost <= 0 || n.cost >= kUnbuildableCost)
                    continue;
                const int64_t have = static_cast<int64_t>(credit[n.account]) + plan.delta[n.account];
                const int64_t deficit = static_cast<int64_t>(n.cost) - have;
                if (deficit <= 0 || deficit > pool - need)
                    continue;
                plan.delta[n.account] += static_cast<int>(deficit);
                plan.toMask |= 1u << n.account;
                need += deficit;
            }
            if (need <= 0)
                return plan;

            // Donors: richest first (ties to the lower account).
            int64_t left = need;
            while (left > 0)
            {
                int best = -1;
                for (int a = 1; a < kAccounts; ++a)
                {
                    if (pending[a])
                        continue;
                    const int avail = credit[a] + plan.delta[a];
                    if (avail > 0 && (best < 0 || avail > credit[best] + plan.delta[best]))
                        best = a;
                }
                if (best < 0)
                    break; // unreachable: need <= pool
                const int avail = credit[best] + plan.delta[best];
                const int take = static_cast<int>(left < avail ? left : avail);
                plan.delta[best] -= take;
                plan.fromMask |= 1u << best;
                left -= take;
            }
            plan.moved = static_cast<int>(need - left);
            return plan;
        }

        // Per-team stall clock, fed once per planner tick.
        struct TeamClock
        {
            bool seen = false;
            uint64_t lastTickMs = 0;
            uint64_t stalledMs = 0;   // planner-active time since the last purchase
            uint64_t sinceMoveMs = kMinIntervalMs;
        };

        // Returns true when this tick may move credit.
        inline bool OnPlannerTick(TeamClock& clock, uint64_t nowMs, bool purchased)
        {
            uint64_t dt = 0;
            if (clock.seen && nowMs > clock.lastTickMs)
            {
                dt = nowMs - clock.lastTickMs;
                if (dt > kMaxTickGapMs)
                    dt = kMaxTickGapMs;
            }
            clock.seen = true;
            clock.lastTickMs = nowMs;
            clock.sinceMoveMs += dt;
            clock.stalledMs = purchased ? 0 : clock.stalledMs + dt;
            return clock.stalledMs >= kStallMs && clock.sinceMoveMs >= kMinIntervalMs;
        }

        inline void OnMoved(TeamClock& clock)
        {
            clock.sinceMoveMs = 0;
        }
    }
}
