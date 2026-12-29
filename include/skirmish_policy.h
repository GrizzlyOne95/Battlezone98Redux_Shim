#pragma once

// Pure rules for the native skirmish (src/patches/skirmish.cpp, issue #1227):
// the [Skirmish] config clamps, the AI start-scrap scale, the team alliance
// table, where a second AI starts and the won/lost decision. No engine or
// Windows calls, so tests/skirmish_policy_tests.cpp runs them on Linux.

#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>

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

        // What the engine's mission loader was last given: a new game and a
        // restart load the map's .bzn, Load Game a .sav.
        enum class MissionSource
        {
            Unknown, // the loader is not hooked on this build
            Map,
            Save
        };

        inline MissionSource ClassifyMissionPath(const char* path)
        {
            size_t length = 0;
            while (path && path[length])
                ++length;
            if (length < 4)
                return MissionSource::Unknown;
            const char* const extension = path + length - 4;
            if (EqualsNoCase(extension, ".sav"))
                return MissionSource::Save;
            return EqualsNoCase(extension, ".bzn") ? MissionSource::Map : MissionSource::Unknown;
        }

        // Mission time past this at the first tick means a loaded save when the
        // source is not known. The mission clock runs while the map loads, so a
        // slow load alone can pass it.
        constexpr float kLoadedGameTime = 10.0f;

        // Whether the first tick belongs to a game that already has its
        // Recyclers and scrap.
        inline bool IsLoadedGame(bool enemyHasProducer, MissionSource source, float gameTime)
        {
            if (enemyHasProducer || source == MissionSource::Save)
                return true;
            return source == MissionSource::Unknown && gameTime > kLoadedGameTime;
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

        // ---- scrap scouting ----------------------------------------------------------

        // Stock scavengers only drive to scrap their own team's radar has seen
        // (Recycler 500 m, scavenger 200 m), and a scavenger with nothing to
        // fetch never moves, so it never sees more. A player scouts; the AI
        // plans don't, and their economy stopped with most of the map's scrap
        // left. ScrapScout says when a team's scavenger has been parked long
        // enough that the nearest unseen scrap should be shown to the team.
        constexpr float kScoutParkedSeconds = 10.0f;   // longer than the stock 5 s WAIT
        constexpr float kScoutIntervalSeconds = 10.0f; // between reveals, time to drive off
        constexpr double kScoutMovedMetres = 3.0;
        constexpr size_t kScoutRevealCount = 10;
        constexpr size_t kScoutMaxScavengers = 64;

        // ---- AI bonus --------------------------------------------------------------------
        // Scrap and pilots over time for an AI on a build plan, as CR's aiCore
        // pays (UpdateResourceBoosting): Medium and up, more and more often with
        // difficulty. CR pays the teams it runs; this covers the ones it does not.
        constexpr float kBonusFirstSeconds = 10.0f;
        constexpr float kBonusIntervalSeconds = 130.0f; // aiCore: 120 plus -20..40

        struct Bonus
        {
            int scrap = 0;
            int pilots = 0;
            float interval = 0.0f;
        };

        // -1 means the game difficulty; the caller resolves it. Unresolved counts as Medium.
        inline Bonus BonusFor(int difficulty)
        {
            static const float kAmount[] = { 0.0f, 0.0f, 1.0f, 1.5f, 2.0f };
            static const float kTimer[] = { 1.5f, 1.25f, 1.0f, 0.75f, 0.5f };
            const int d = (difficulty >= 0 && difficulty <= kMaxDifficulty) ? difficulty : 2;
            return { static_cast<int>(20.0f * kAmount[d]), static_cast<int>(5.0f * kAmount[d]),
                     kBonusIntervalSeconds * kTimer[d] };
        }

        // Whether CR's aiCore runs (and so pays) the team. It stays off in aip
        // mode and never takes a free-for-all second AI.
        inline bool AiCoreRunsTeam(bool scriptsServed, bool aipMode, bool secondAi, Ai2Mode ai2)
        {
            return scriptsServed && !aipMode && !(secondAi && ai2 == Ai2Mode::Ffa);
        }

        class BonusTimer
        {
        public:
            void Clear() { m_started = m_loaded = false; }

            // A loaded save waits a full interval, so reloading earns nothing.
            void StartLoaded()
            {
                m_started = false;
                m_loaded = true;
            }

            // True when a payment is due.
            bool Tick(float now, float interval)
            {
                if (!std::isfinite(now))
                    return false;
                // First call, or the game clock went back.
                if (!m_started || now < m_now)
                {
                    m_started = true;
                    m_due = now + (m_loaded ? interval : kBonusFirstSeconds);
                    m_loaded = false;
                }
                m_now = now;
                if (now < m_due)
                    return false;
                m_due = now + interval;
                return true;
            }

        private:
            bool m_started = false;
            bool m_loaded = false;
            float m_now = 0.0f;
            float m_due = 0.0f;
        };

        class ScrapScout
        {
        public:
            void Clear()
            {
                m_count = 0;
                m_lastReveal = 0.0f;
                m_hasRevealed = false;
            }

            // Call once per pass, before the team's Observe calls. A team at its
            // scrap cap parks its scavengers on purpose, so that time does not
            // count: below the cap again, they get the full wait to drive off.
            void BeginPass(float now, bool atCap)
            {
                m_atCap = atCap;
                // The game clock went back: another mission or a loaded save.
                if (!std::isfinite(now) || now < m_now)
                    Clear();
                m_now = std::isfinite(now) ? now : 0.0f;
                for (size_t i = 0; i < m_count; ++i)
                    m_units[i].seen = false;
            }

            // One living scavenger of the team. True when it has not moved for
            // kScoutParkedSeconds.
            bool Observe(uintptr_t id, double x, double z)
            {
                for (size_t i = 0; i < m_count; ++i)
                {
                    Unit& u = m_units[i];
                    if (u.id != id)
                        continue;
                    u.seen = true;
                    const double dx = x - u.x, dz = z - u.z;
                    if (m_atCap || dx * dx + dz * dz > kScoutMovedMetres * kScoutMovedMetres)
                    {
                        u.x = x;
                        u.z = z;
                        u.since = m_now;
                    }
                    return m_now - u.since >= kScoutParkedSeconds;
                }
                if (m_count < kScoutMaxScavengers)
                    m_units[m_count++] = { id, x, z, m_now, true };
                return false;
            }

            // Call after the team's Observe calls: forgets scavengers that are gone.
            void EndPass()
            {
                size_t kept = 0;
                for (size_t i = 0; i < m_count; ++i)
                    if (m_units[i].seen)
                        m_units[kept++] = m_units[i];
                m_count = kept;
            }

            bool ShouldReveal(bool anyParked) const
            {
                return anyParked && !m_atCap &&
                       (!m_hasRevealed || m_now - m_lastReveal >= kScoutIntervalSeconds);
            }

            void Revealed()
            {
                m_lastReveal = m_now;
                m_hasRevealed = true;
            }

        private:
            struct Unit
            {
                uintptr_t id;
                double x, z;
                float since;
                bool seen;
            };
            Unit m_units[kScoutMaxScavengers] = {};
            size_t m_count = 0;
            float m_now = 0.0f;
            float m_lastReveal = 0.0f;
            bool m_hasRevealed = false;
            bool m_atCap = false;
        };

        // Keeps the kScoutRevealCount nearest candidates offered to it.
        class NearestScrap
        {
        public:
            void Offer(void* object, double distSq)
            {
                size_t at = m_count;
                while (at > 0 && distSq < m_distSq[at - 1])
                    --at;
                if (at >= kScoutRevealCount)
                    return;
                const size_t last = m_count < kScoutRevealCount ? m_count++ : kScoutRevealCount - 1;
                for (size_t i = last; i > at; --i)
                {
                    m_objects[i] = m_objects[i - 1];
                    m_distSq[i] = m_distSq[i - 1];
                }
                m_objects[at] = object;
                m_distSq[at] = distSq;
            }

            size_t Count() const { return m_count; }
            void* Object(size_t i) const { return m_objects[i]; }
            double DistSq(size_t i) const { return m_distSq[i]; }

        private:
            void* m_objects[kScoutRevealCount] = {};
            double m_distSq[kScoutRevealCount] = {};
            size_t m_count = 0;
        };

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
