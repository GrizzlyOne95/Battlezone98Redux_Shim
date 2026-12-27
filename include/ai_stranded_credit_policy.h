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
        // A team must go this long (game time) without a purchase, and this
        // long since its last move, before credit is moved again.
        constexpr uint64_t kStallMs = 60000;
        constexpr uint64_t kMinIntervalMs = 60000;
        // Gaps between planner ticks longer than this (pause, load) count as this much.
        // AI_Process runs once 1/60 s of TimeStep accumulates (FUN_006a3490.c:17-19),
        // so in a running game the gap stays far below 1 s and the clamp never bites.
        constexpr uint64_t kMaxTickGapMs = 1000;
        // Units per node the policy will fund (a node's remaining count is small; this
        // only bounds the arithmetic against a garbage read).
        constexpr int kMaxUnitsPerNode = 64;

        // Producer::StartBuild refuses a unit when its pilot cost exceeds the team's pilots.
        inline bool LacksPilots(int need, int have)
        {
            return need > 0 && need > have;
        }

        struct Node
        {
            int remaining = 0; // units still wanted; each purchase takes one (FUN_00690fc0.c:49)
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

        // A NUMBER_TO_HAVE row counts as met while its unit lacks pilots, so the rows
        // below it (Constructor, Barracks) are planned. Leaves room to add the
        // under-construction count.
        constexpr int kRowMetCount = 1000000;
        inline int RowCount(int count, bool lacksPilots) { return lacksPilots ? kRowMetCount : count; }

        // Orders the engine still counts as under construction although nothing is
        // coming. It never ends the count of a finished building, nor of an order
        // whose producer died, so a destroyed factory would never be ordered again.
        // An order is lost when a building of the type appeared, or when neither the
        // live count nor the order count changed for this much game time. Buildings get
        // longer: a Constructor may have a long way to the site.
        constexpr uint64_t kLostOrderMs = 120000;
        constexpr uint64_t kLostBuildingOrderMs = 240000;
        struct OrderTrack
        {
            bool seen = false;
            int count = 0;
            int ordered = 0;
            int lost = 0;
            uint64_t sinceMs = 0;
        };

        inline int LostOrders(OrderTrack& t, bool building, int count, int ordered, uint64_t nowMs)
        {
            if (!t.seen || nowMs < t.sinceMs)
            {
                t = OrderTrack{};
                t.seen = true;
                t.sinceMs = nowMs;
            }
            else if (count != t.count || ordered != t.ordered)
            {
                if (building && count > t.count)
                    t.lost += count - t.count;
                else if (building && ordered < t.ordered)
                    t.lost -= t.ordered - ordered; // ended after all (AIConstructionCounterRepair)
                t.sinceMs = nowMs;
            }
            else if (nowMs - t.sinceMs >= (building ? kLostBuildingOrderMs : kLostOrderMs))
            {
                t.lost = ordered;
            }
            t.count = count;
            t.ordered = ordered;
            if (t.lost > ordered)
                t.lost = ordered;
            if (t.lost < 0)
                t.lost = 0;
            return t.lost;
        }

        inline Plan Compute(const int (&credit)[kAccounts], const Node* nodes, int nodeCount)
        {
            Plan plan;
            bool pending[kAccounts] = {};
            for (int i = 0; i < nodeCount; ++i)
            {
                // An unbuildable node (no such type, or too few pilots) cannot spend its
                // credit now, so it does not hold it back from the nodes that can, such as
                // the barracks that would bring the pilots.
                if (nodes[i].remaining > 0 && nodes[i].cost < kUnbuildableCost && IsSpendAccount(nodes[i].account))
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

            // Receivers: walk the nodes in build-list order and, per account, fund the
            // cumulative cost of its pending units (cost x remaining, summed over the
            // account's nodes). Only whole units are funded, so every moved credit
            // pays for a purchase; a node the pool cannot fund even one unit of is
            // skipped and reserves nothing.
            int64_t need = 0;
            int64_t committed[kAccounts] = {};
            for (int i = 0; i < nodeCount; ++i)
            {
                const Node& n = nodes[i];
                if (n.remaining <= 0 || !IsSpendAccount(n.account) || n.cost <= 0 || n.cost >= kUnbuildableCost)
                    continue;
                const int a = n.account;
                const int64_t cost = n.cost;
                const int64_t have = static_cast<int64_t>(credit[a]) + plan.delta[a];
                // Largest unit count k with committed + k*cost <= have + (pool - need).
                const int64_t room = have + (pool - need) - committed[a];
                int64_t units = room > 0 ? room / cost : 0;
                const int64_t wanted = n.remaining < kMaxUnitsPerNode ? n.remaining : kMaxUnitsPerNode;
                if (units > wanted)
                    units = wanted;
                if (units <= 0)
                    continue;
                committed[a] += units * cost;
                const int64_t deficit = committed[a] - have;
                if (deficit <= 0)
                    continue;
                plan.delta[a] += static_cast<int>(deficit);
                plan.toMask |= 1u << a;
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
            uint64_t stalledMs = 0;   // game time since the last purchase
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

        // Decision log gate for a stall that expired but moved nothing. The stall
        // check then repeats every planner tick, so the line is change-only (a new
        // reason, or the first after a purchase or a move) and at most once per
        // kMinIntervalMs of game time per team.
        struct NoMoveLog
        {
            int lastReason = 0; // 0 = nothing logged since the last purchase or move
            uint64_t lastLogMs = 0;
        };

        inline bool ShouldLogNoMove(NoMoveLog& log, uint64_t nowMs, int reason)
        {
            if (reason == log.lastReason)
                return false;
            if (log.lastReason != 0 && nowMs >= log.lastLogMs && nowMs - log.lastLogMs < kMinIntervalMs)
                return false;
            log.lastReason = reason;
            log.lastLogMs = nowMs;
            return true;
        }

        // A purchase or a move ends the episode; the next no-move logs again.
        inline void ClearNoMoveLog(NoMoveLog& log)
        {
            log.lastReason = 0;
        }
    }
}
