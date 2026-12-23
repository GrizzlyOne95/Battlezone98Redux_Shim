#pragma once

// Pure rules for the native skirmish (src/patches/skirmish.cpp, issue #1227):
// the [Skirmish] config clamps, the AI start-scrap scale, the team alliance
// table, where a second AI starts and the won/lost decision. No engine or
// Windows calls, so tests/skirmish_policy_tests.cpp runs them on Linux.

#include <cctype>
#include <cstddef>

namespace BZROpenShim
{
    namespace SkirmishPolicy
    {
        constexpr int kPlayerTeam = 1;
        constexpr int kMinAiTeam = 2;
        constexpr int kMaxAiTeam = 15;
        constexpr int kDefaultAiTeam = 2;
        constexpr int kDefaultAi2Team = 3;
        constexpr int kDefaultStartScrap = 40;
        constexpr int kMaxStartScrap = 1000;
        // -1 follows the game difficulty; 0..4 = Very Easy .. Very Hard.
        constexpr int kGameDifficulty = -1;
        constexpr int kMaxDifficulty = 4;

        // [Skirmish] Ai2: a second AI team.
        //   off   = none;
        //   ally  = allied with the player;
        //   enemy = allied with the first AI, against the player;
        //   ffa   = free-for-all: enemy of the player and of the first AI.
        enum class Ai2Mode
        {
            Off,
            Ally,
            Enemy,
            Ffa
        };

        inline bool EqualsNoCase(const char* a, const char* b)
        {
            if (!a || !b)
                return false;
            for (; *a && *b; ++a, ++b)
                if (std::tolower(static_cast<unsigned char>(*a)) != std::tolower(static_cast<unsigned char>(*b)))
                    return false;
            return *a == *b;
        }

        // Unknown or empty values are off, as before.
        inline Ai2Mode ParseAi2(const char* value)
        {
            if (EqualsNoCase(value, "ally"))
                return Ai2Mode::Ally;
            if (EqualsNoCase(value, "enemy"))
                return Ai2Mode::Enemy;
            if (EqualsNoCase(value, "ffa"))
                return Ai2Mode::Ffa;
            return Ai2Mode::Off;
        }

        inline const char* Ai2Key(Ai2Mode mode)
        {
            switch (mode)
            {
            case Ai2Mode::Ally: return "ally";
            case Ai2Mode::Enemy: return "enemy";
            case Ai2Mode::Ffa: return "ffa";
            default: return "off";
            }
        }

        // The second AI fights the player (enemy or free-for-all).
        inline bool Ai2AgainstPlayer(Ai2Mode mode) { return mode == Ai2Mode::Enemy || mode == Ai2Mode::Ffa; }

        // ---- config clamps ---------------------------------------------------

        inline int ClampAiTeam(int team)
        {
            return (team >= kMinAiTeam && team <= kMaxAiTeam) ? team : kDefaultAiTeam;
        }

        // Ai2Team: 2..15 and never the first AI's team; else 3 (4 when the
        // first AI is on 3). CR's CRSkirmish.TeamsFromIni resolves it the same way.
        inline int ResolveAi2Team(int requested, int aiTeam)
        {
            if (requested >= kMinAiTeam && requested <= kMaxAiTeam && requested != aiTeam)
                return requested;
            return aiTeam == kDefaultAi2Team ? kDefaultAi2Team + 1 : kDefaultAi2Team;
        }

        inline int ClampStartScrap(int scrap)
        {
            return (scrap >= 0 && scrap <= kMaxStartScrap) ? scrap : kDefaultStartScrap;
        }

        inline int ClampDifficulty(int difficulty)
        {
            return (difficulty >= 0 && difficulty <= kMaxDifficulty) ? difficulty : kGameDifficulty;
        }

        // Start scrap by difficulty (as DiffUtils' enemy scale): Very Easy
        // half, Very Hard double; the game difficulty (-1) is unscaled.
        inline int AiStartScrap(int startScrap, int difficulty)
        {
            static const float kScale[] = { 0.5f, 0.75f, 1.0f, 1.5f, 2.0f };
            if (difficulty < 0 || difficulty > kMaxDifficulty)
                return startScrap;
            return static_cast<int>(static_cast<float>(startScrap) * kScale[difficulty] + 0.5f);
        }

        // ---- alliances ---------------------------------------------------------

        struct AllyPair
        {
            int a = 0;
            int b = 0;
        };

        // The pairs to pass to stock Ally (both ways) after the spawn. Teams
        // start as enemies of each other, so free-for-all allies nobody.
        // Returns the number of pairs written (0 or 1).
        inline size_t AlliancePairs(Ai2Mode mode, int aiTeam, int ai2Team, AllyPair (&out)[1])
        {
            switch (mode)
            {
            case Ai2Mode::Ally:
                out[0] = { kPlayerTeam, ai2Team };
                return 1;
            case Ai2Mode::Enemy:
                out[0] = { aiTeam, ai2Team };
                return 1;
            default:
                return 0;
            }
        }

        // The alliance table those calls produce between the skirmish teams
        // (a team is always allied with itself).
        inline bool Allied(Ai2Mode mode, int aiTeam, int ai2Team, int teamA, int teamB)
        {
            if (teamA == teamB)
                return true;
            AllyPair pairs[1];
            const size_t n = AlliancePairs(mode, aiTeam, ai2Team, pairs);
            for (size_t i = 0; i < n; ++i)
                if ((pairs[i].a == teamA && pairs[i].b == teamB) || (pairs[i].a == teamB && pairs[i].b == teamA))
                    return true;
            return false;
        }

        // ---- where the second AI starts -------------------------------------------

        // distSqToPlayer / distSqToAi: squared distance of each spawn point to
        // the player's spawn (ownIdx) and to the first AI's (aiIdx). An ally
        // starts at the free spawn nearest the player, a second enemy at the
        // one nearest the first AI, a free-for-all AI at the one farthest from
        // both (largest of the two smaller distances). Returns count when
        // there is no free spawn (the map needs 3).
        inline size_t PickAi2Spawn(Ai2Mode mode, const double* distSqToPlayer, const double* distSqToAi, size_t count,
                                   size_t ownIdx, size_t aiIdx)
        {
            if (mode == Ai2Mode::Off || !distSqToPlayer || !distSqToAi)
                return count;
            size_t best = count;
            double bestScore = 0.0;
            for (size_t i = 0; i < count; ++i)
            {
                if (i == ownIdx || i == aiIdx)
                    continue;
                double score;
                bool better;
                if (mode == Ai2Mode::Ffa)
                {
                    score = distSqToPlayer[i] < distSqToAi[i] ? distSqToPlayer[i] : distSqToAi[i];
                    better = best == count || score > bestScore;
                }
                else
                {
                    score = mode == Ai2Mode::Ally ? distSqToPlayer[i] : distSqToAi[i];
                    better = best == count || score < bestScore;
                }
                if (better)
                {
                    best = i;
                    bestScore = score;
                }
            }
            return best;
        }

        // ---- maps --------------------------------------------------------------------

        // Whether a map ini's gameType names a strategy map. The letters are
        // D, S, A, M (MPI) and K; an ini without the key passes, since the map's
        // mission class is checked too.
        inline bool IsStrategyGameType(const char* gameType)
        {
            if (!gameType)
                return true;
            while (*gameType == ' ' || *gameType == '\t')
                ++gameType;
            return *gameType == '\0' || *gameType == 'S' || *gameType == 's';
        }

        // ---- plans ------------------------------------------------------------------

        // Whether the second AI gets its native plan. It follows the first AI
        // (full mode with CR's scripts served runs no plan), except free-for-all:
        // CR's aiCore picks up a second AI team only for ally/enemy
        // (CRSkirmish.TeamsFromIni), so a free-for-all team keeps its plan or
        // it would never build.
        inline bool Ai2UsesPlan(bool firstAiUsesPlan, Ai2Mode mode)
        {
            return firstAiUsesPlan || mode == Ai2Mode::Ffa;
        }

        // ---- won or lost ----------------------------------------------------------------

        struct Side
        {
            int team = 0;
            int producers = 0;     // Recyclers + Factories now
            bool seen = false;     // had one at some point since the spawn
            bool required = false; // must have been seen before the game may end early
        };

        enum class EndResult
        {
            Continue,
            Won,
            Lost
        };

        // sides[0] is the player; the rest are the AI sides. A side allied with
        // the player (Allied) does not count either way: losing your own
        // producers loses. Won when every enemy side has none and you still
        // have one.
        //   pastGrace:     the end grace after the spawn has run out;
        //   neverDeadline: long enough after the spawn that a required side
        //                  that never had a producer (it failed to build)
        //                  counts as having had one.
        // Never ends when no required side was ever seen (the class read is
        // wrong, not the game over).
        inline EndResult DecideEnd(const Side* sides, size_t count, Ai2Mode mode, int aiTeam, int ai2Team,
                                   bool pastGrace, bool neverDeadline)
        {
            if (!sides || count == 0 || !pastGrace)
                return EndResult::Continue;
            bool anyRequiredSeen = false;
            bool allRequiredSeen = true;
            for (size_t i = 0; i < count; ++i)
            {
                if (!sides[i].required)
                    continue;
                anyRequiredSeen = anyRequiredSeen || sides[i].seen;
                allRequiredSeen = allRequiredSeen && sides[i].seen;
            }
            if (!anyRequiredSeen)
                return EndResult::Continue;
            if (!allRequiredSeen && !neverDeadline)
                return EndResult::Continue;
            const Side& player = sides[0];
            int enemyProducers = 0;
            for (size_t i = 1; i < count; ++i)
                if (!Allied(mode, aiTeam, ai2Team, player.team, sides[i].team))
                    enemyProducers += sides[i].producers;
            if (player.producers > 0 && enemyProducers > 0)
                return EndResult::Continue;
            return (enemyProducers == 0 && player.producers > 0) ? EndResult::Won : EndResult::Lost;
        }
    }
}
