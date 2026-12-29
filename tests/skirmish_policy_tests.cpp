#include "skirmish_policy.h"

#include <cstdio>
#include "test_check.h"

using OpenShimTest::Check;

using namespace BZROpenShim;
namespace P = SkirmishPolicy;

namespace
{
    void TestParseAi2()
    {
        Check(P::ParseAi2("off") == P::Ai2Mode::Off, "off");
        Check(P::ParseAi2("ALLY") == P::Ai2Mode::Ally, "ally, any case");
        Check(P::ParseAi2("Enemy") == P::Ai2Mode::Enemy, "enemy");
        Check(P::ParseAi2("ffa") == P::Ai2Mode::Ffa, "ffa");
        Check(P::ParseAi2("") == P::Ai2Mode::Off, "empty is off");
        Check(P::ParseAi2(nullptr) == P::Ai2Mode::Off, "null is off");
        Check(P::ParseAi2("enemies") == P::Ai2Mode::Off, "unknown is off");
        Check(P::ParseAi2("ff") == P::Ai2Mode::Off, "prefix is off");
        for (P::Ai2Mode m : { P::Ai2Mode::Off, P::Ai2Mode::Ally, P::Ai2Mode::Enemy, P::Ai2Mode::Ffa })
            Check(P::ParseAi2(P::Ai2Key(m)) == m, "key round-trips");
        Check(!P::Ai2AgainstPlayer(P::Ai2Mode::Off) && !P::Ai2AgainstPlayer(P::Ai2Mode::Ally), "off/ally not hostile");
        Check(P::Ai2AgainstPlayer(P::Ai2Mode::Enemy) && P::Ai2AgainstPlayer(P::Ai2Mode::Ffa), "enemy/ffa hostile");
    }

    void TestClamps()
    {
        Check(P::ClampAiTeam(2) == 2 && P::ClampAiTeam(15) == 15 && P::ClampAiTeam(7) == 7, "team 2..15 kept");
        Check(P::ClampAiTeam(1) == 2 && P::ClampAiTeam(0) == 2 && P::ClampAiTeam(16) == 2 && P::ClampAiTeam(-3) == 2,
              "team outside 2..15 is 2");
        Check(P::ResolveAi2Team(5, 2) == 5, "second team kept");
        Check(P::ResolveAi2Team(2, 2) == 3, "same as first AI: 3");
        Check(P::ResolveAi2Team(3, 3) == 4, "same as first AI on 3: 4");
        Check(P::ResolveAi2Team(1, 2) == 3 && P::ResolveAi2Team(16, 2) == 3, "out of range: 3");
        Check(P::ResolveAi2Team(99, 3) == 4, "out of range with first AI on 3: 4");
        Check(P::ClampStartScrap(0) == 0 && P::ClampStartScrap(1000) == 1000 && P::ClampStartScrap(75) == 75,
              "scrap 0..1000 kept");
        Check(P::ClampStartScrap(-1) == 40 && P::ClampStartScrap(1001) == 40, "scrap outside is 40");
        Check(P::ClampDifficulty(0) == 0 && P::ClampDifficulty(4) == 4, "difficulty 0..4 kept");
        Check(P::ClampDifficulty(-1) == -1 && P::ClampDifficulty(5) == -1 && P::ClampDifficulty(-7) == -1,
              "difficulty outside is the game difficulty");
    }

    void TestStartScrap()
    {
        Check(P::AiStartScrap(40, -1) == 40, "game difficulty unscaled");
        Check(P::AiStartScrap(40, 0) == 20, "very easy half");
        Check(P::AiStartScrap(40, 1) == 30, "easy 0.75");
        Check(P::AiStartScrap(40, 2) == 40, "normal x1");
        Check(P::AiStartScrap(40, 3) == 60, "hard x1.5");
        Check(P::AiStartScrap(40, 4) == 80, "very hard double");
        Check(P::AiStartScrap(5, 1) == 4, "rounds to nearest (3.75)");
        Check(P::AiStartScrap(1, 0) == 1, "rounds half up (0.5)");
        Check(P::AiStartScrap(40, 9) == 40, "out of range unscaled");
        Check(P::AiStartScrap(0, 4) == 0, "zero stays zero");
    }

    void TestAlliances()
    {
        P::AllyPair pairs[1];
        Check(P::AlliancePairs(P::Ai2Mode::Off, 2, 3, pairs) == 0, "off allies nobody");
        Check(P::AlliancePairs(P::Ai2Mode::Ffa, 2, 3, pairs) == 0, "ffa allies nobody");
        Check(P::AlliancePairs(P::Ai2Mode::Ally, 2, 3, pairs) == 1 && pairs[0].a == 1 && pairs[0].b == 3,
              "ally: player with second AI");
        Check(P::AlliancePairs(P::Ai2Mode::Enemy, 2, 5, pairs) == 1 && pairs[0].a == 2 && pairs[0].b == 5,
              "enemy: first AI with second AI");

        // Full table between player 1, AI 2, AI 3.
        struct Row
        {
            P::Ai2Mode mode;
            bool p_ai, p_ai2, ai_ai2;
        };
        const Row rows[] = {
            { P::Ai2Mode::Off, false, false, false },
            { P::Ai2Mode::Ally, false, true, false },
            { P::Ai2Mode::Enemy, false, false, true },
            { P::Ai2Mode::Ffa, false, false, false },
        };
        for (const Row& r : rows)
        {
            Check(P::Allied(r.mode, 2, 3, 1, 2) == r.p_ai && P::Allied(r.mode, 2, 3, 2, 1) == r.p_ai, "player/AI");
            Check(P::Allied(r.mode, 2, 3, 1, 3) == r.p_ai2 && P::Allied(r.mode, 2, 3, 3, 1) == r.p_ai2, "player/AI2");
            Check(P::Allied(r.mode, 2, 3, 2, 3) == r.ai_ai2 && P::Allied(r.mode, 2, 3, 3, 2) == r.ai_ai2, "AI/AI2");
            Check(P::Allied(r.mode, 2, 3, 3, 3) && P::Allied(r.mode, 2, 3, 1, 1), "a team is its own ally");
        }
    }

    void TestAi2Spawn()
    {
        // Spawns on a line: 0 player, 4 first AI; 1,2,3 between. Spawn 5 sits
        // off to the side, far from both.
        //   index:          0    1    2    3    4    5
        const double toP[] = { 0, 100, 400, 900, 1600, 1300 };
        const double toA[] = { 1600, 900, 400, 100, 0, 1200 };
        Check(P::PickAi2Spawn(P::Ai2Mode::Ally, toP, toA, 6, 0, 4) == 1, "ally nearest the player");
        Check(P::PickAi2Spawn(P::Ai2Mode::Enemy, toP, toA, 6, 0, 4) == 3, "enemy nearest the first AI");
        Check(P::PickAi2Spawn(P::Ai2Mode::Ffa, toP, toA, 6, 0, 4) == 5, "ffa farthest from both");
        Check(P::PickAi2Spawn(P::Ai2Mode::Ffa, toP, toA, 5, 0, 4) == 2, "ffa: the middle when on a line");
        Check(P::PickAi2Spawn(P::Ai2Mode::Off, toP, toA, 6, 0, 4) == 6, "off: none");
        const double two[] = { 0, 100 };
        Check(P::PickAi2Spawn(P::Ai2Mode::Ffa, two, two, 2, 0, 1) == 2, "two spawns: none free");
        Check(P::PickAi2Spawn(P::Ai2Mode::Ally, nullptr, toA, 6, 0, 4) == 6, "null distances: none");
        // Ties keep the first free spawn.
        const double tieP[] = { 0, 50, 50, 10 };
        const double tieA[] = { 10, 50, 50, 0 };
        Check(P::PickAi2Spawn(P::Ai2Mode::Ffa, tieP, tieA, 4, 0, 3) == 1, "tie: first");
    }

    void TestAi2UsesPlan()
    {
        Check(P::Ai2UsesPlan(true, P::Ai2Mode::Ally) && P::Ai2UsesPlan(true, P::Ai2Mode::Enemy) &&
                  P::Ai2UsesPlan(true, P::Ai2Mode::Ffa),
              "plan mode: every second AI gets its plan");
        Check(!P::Ai2UsesPlan(false, P::Ai2Mode::Ally) && !P::Ai2UsesPlan(false, P::Ai2Mode::Enemy),
              "full with aiCore: ally/enemy have no plan");
        Check(P::Ai2UsesPlan(false, P::Ai2Mode::Ffa), "full with aiCore: ffa keeps its plan");
    }

    P::Side MakeSide(int team, int producers, bool seen, bool required)
    {
        P::Side s;
        s.team = team;
        s.producers = producers;
        s.seen = seen;
        s.required = required;
        return s;
    }

    P::EndResult Decide2(int player, int ai, bool seenP = true, bool seenA = true, bool grace = true, bool deadline = false)
    {
        const P::Side sides[] = { MakeSide(1, player, seenP, true), MakeSide(2, ai, seenA, true) };
        return P::DecideEnd(sides, 2, P::Ai2Mode::Off, 2, 3, grace, deadline);
    }

    P::EndResult Decide3(P::Ai2Mode mode, int player, int ai, int ai2)
    {
        const P::Side sides[] = { MakeSide(1, player, true, true), MakeSide(2, ai, true, true),
                                  MakeSide(3, ai2, true, false) };
        return P::DecideEnd(sides, 3, mode, 2, 3, true, false);
    }

    void TestDecideEndTwoSides()
    {
        Check(Decide2(1, 1) == P::EndResult::Continue, "both alive");
        Check(Decide2(1, 0) == P::EndResult::Won, "AI out: won");
        Check(Decide2(0, 1) == P::EndResult::Lost, "player out: lost");
        Check(Decide2(0, 0) == P::EndResult::Lost, "both out: lost");
        Check(Decide2(1, 0, true, true, false) == P::EndResult::Continue, "within the grace: never ends");
        Check(Decide2(0, 0, false, false, true, true) == P::EndResult::Continue, "neither ever seen: never ends");
        Check(Decide2(1, 0, true, false) == P::EndResult::Continue, "AI never seen: wait for the deadline");
        Check(Decide2(1, 0, true, false, true, true) == P::EndResult::Won, "AI never seen, past deadline: won");
        Check(Decide2(0, 1, false, true, true, true) == P::EndResult::Lost, "player never seen, past deadline: lost");
        Check(P::DecideEnd(nullptr, 0, P::Ai2Mode::Off, 2, 3, true, true) == P::EndResult::Continue, "no sides");
    }

    void TestDecideEndThreeSides()
    {
        // Ally: the allied AI does not count either way.
        Check(Decide3(P::Ai2Mode::Ally, 1, 0, 1) == P::EndResult::Won, "ally alive, enemy out: won");
        Check(Decide3(P::Ai2Mode::Ally, 1, 0, 0) == P::EndResult::Won, "ally out, enemy out: won");
        Check(Decide3(P::Ai2Mode::Ally, 0, 1, 1) == P::EndResult::Lost, "your producers lost, ally alive: lost");
        Check(Decide3(P::Ai2Mode::Ally, 1, 1, 0) == P::EndResult::Continue, "ally out, enemy alive: on");
        // Enemy and free-for-all: both AI sides count toward the win.
        for (P::Ai2Mode mode : { P::Ai2Mode::Enemy, P::Ai2Mode::Ffa })
        {
            Check(Decide3(mode, 1, 0, 1) == P::EndResult::Continue, "second AI alive: on");
            Check(Decide3(mode, 1, 1, 0) == P::EndResult::Continue, "first AI alive: on");
            Check(Decide3(mode, 1, 0, 0) == P::EndResult::Won, "every enemy out: won");
            Check(Decide3(mode, 0, 1, 0) == P::EndResult::Lost, "player out: lost");
            Check(Decide3(mode, 0, 0, 0) == P::EndResult::Lost, "all out: lost");
        }
        // The second AI is not required to have been seen (a failed build
        // leaves it inactive and out of the sides).
        const P::Side sides[] = { MakeSide(1, 1, true, true), MakeSide(2, 0, true, true), MakeSide(3, 0, false, false) };
        Check(P::DecideEnd(sides, 3, P::Ai2Mode::Ffa, 2, 3, true, false) == P::EndResult::Won,
              "unseen second AI does not hold the end");
    }
}

static void TestStrategyGameType()
{
    for (const char* type : { "S", "s", " S", "" })
        Check(SkirmishPolicy::IsStrategyGameType(type), "strategy or absent gameType is offered");
    Check(SkirmishPolicy::IsStrategyGameType(nullptr), "null gameType is offered");
    for (const char* type : { "M", "D", "A", "K", " m" })
        Check(!SkirmishPolicy::IsStrategyGameType(type), "other gameTypes are left out");
}

static void TestScrapScout()
{
    namespace P = SkirmishPolicy;
    P::ScrapScout scout;
    const auto pass = [&](float now, double x1, double x2, bool atCap = false) {
        scout.BeginPass(now, atCap);
        const bool a = scout.Observe(1, x1, 0.0);
        const bool b = scout.Observe(2, x2, 0.0);
        scout.EndPass();
        return a || b;
    };
    Check(!pass(100.0f, 0.0, 0.0), "first sight is not parked");
    Check(!pass(109.0f, 1.0, 50.0), "9 s still is not parked");
    Check(pass(110.0f, 2.0, 100.0), "10 s within 3 m is parked");
    Check(scout.ShouldReveal(true), "a parked scavenger below the cap reveals");
    Check(!scout.ShouldReveal(false), "no reveal while all are moving");
    scout.Revealed();
    Check(pass(115.0f, 2.0, 200.0), "still parked");
    Check(!scout.ShouldReveal(true), "no second reveal within the interval");
    Check(pass(120.0f, 2.0, 300.0) && scout.ShouldReveal(true), "reveals again after the interval");
    Check(!pass(121.0f, 40.0, 400.0), "moving ends the park");
    Check(!pass(5.0f, 40.0, 400.0), "a clock that went back starts over");
    Check(scout.ShouldReveal(true), "and forgets the last reveal");

    // Waiting at the scrap cap is not being parked.
    scout.Clear();
    Check(!pass(300.0f, 0.0, 0.0), "first sight");
    Check(!pass(360.0f, 0.0, 0.0, true), "a minute at the cap is not parked");
    Check(!scout.ShouldReveal(true), "no reveal at the scrap cap");
    Check(!pass(361.0f, 0.0, 0.0), "just below the cap is not parked yet");
    Check(pass(370.0f, 0.0, 0.0) && scout.ShouldReveal(true), "10 s after the cap is");

    // A scavenger that is gone is forgotten: its address may be reused.
    scout.Clear();
    scout.BeginPass(200.0f, false);
    scout.Observe(7, 0.0, 0.0);
    scout.EndPass();
    scout.BeginPass(201.0f, false);
    scout.EndPass();
    scout.BeginPass(230.0f, false);
    Check(!scout.Observe(7, 0.0, 0.0), "a new unit at an old address starts fresh");

    P::NearestScrap nearest;
    int items[25];
    for (int i = 0; i < 25; ++i)
        nearest.Offer(&items[i], static_cast<double>((i * 7) % 25));
    Check(nearest.Count() == P::kScoutRevealCount, "keeps the limit");
    bool ordered = true;
    for (size_t i = 0; i < nearest.Count(); ++i)
        ordered = ordered && nearest.DistSq(i) == static_cast<double>(i) &&
                  (static_cast<int*>(nearest.Object(i)) - items) * 7 % 25 == static_cast<int>(i);
    Check(ordered, "keeps the nearest, in order, with their objects");
}

void TestLoadedGame()
{
    using namespace SkirmishPolicy;
    Check(ClassifyMissionPath("multst32.bzn") == MissionSource::Map, "a map file is a new game");
    Check(ClassifyMissionPath("MULTST32.BZN") == MissionSource::Map, "in either case");
    Check(ClassifyMissionPath("Save\\game1.sav") == MissionSource::Save, "a save slot is a save");
    Check(ClassifyMissionPath("Save\\auto.SAV") == MissionSource::Save, "and so is the autosave");
    Check(ClassifyMissionPath(nullptr) == MissionSource::Unknown, "no path is unknown");
    Check(ClassifyMissionPath("sav") == MissionSource::Unknown, "a short path is unknown");
    Check(ClassifyMissionPath("map.txt") == MissionSource::Unknown, "another file is unknown");

    Check(!IsLoadedGame(false, MissionSource::Map, 0.5f), "a new game spawns");
    Check(!IsLoadedGame(false, MissionSource::Map, 15.0f), "also when the map took 15 s to load");
    Check(IsLoadedGame(false, MissionSource::Save, 300.0f), "a save whose AI lost every producer does not spawn");
    Check(IsLoadedGame(false, MissionSource::Save, 5.0f), "nor does an early save");
    Check(IsLoadedGame(true, MissionSource::Map, 0.5f), "a map with an enemy base keeps it");
    Check(IsLoadedGame(false, MissionSource::Unknown, 15.0f), "without the loader hook the clock decides");
    Check(!IsLoadedGame(false, MissionSource::Unknown, 0.5f), "in both directions");
}

static void TestBonus()
{
    namespace P = SkirmishPolicy;
    Check(P::BonusFor(0).scrap == 0 && P::BonusFor(1).pilots == 0, "nothing below Medium");
    Check(P::BonusFor(2).scrap == 20 && P::BonusFor(2).pilots == 5, "Medium pays 20 scrap and 5 pilots");
    Check(P::BonusFor(-1).scrap == 20, "the game difficulty counts as Medium");
    Check(P::BonusFor(4).scrap == 40 && P::BonusFor(4).interval == 65.0f, "Very Hard pays double, twice as often");

    Check(P::AiCoreRunsTeam(true, false, false, P::Ai2Mode::Off), "aiCore pays the first AI");
    Check(P::AiCoreRunsTeam(true, false, true, P::Ai2Mode::Enemy), "aiCore pays an enemy second AI");
    Check(!P::AiCoreRunsTeam(true, false, true, P::Ai2Mode::Ffa), "aiCore leaves out a free-for-all AI");
    Check(!P::AiCoreRunsTeam(false, false, false, P::Ai2Mode::Off), "no CR, no aiCore");
    Check(!P::AiCoreRunsTeam(true, true, false, P::Ai2Mode::Off), "aip mode keeps aiCore off");

    P::BonusTimer timer;
    Check(!timer.Tick(50.0f, 130.0f), "nothing at once");
    Check(timer.Tick(60.0f, 130.0f), "first payment after 10 s");
    Check(!timer.Tick(189.0f, 130.0f), "then a full interval");
    Check(timer.Tick(190.0f, 130.0f), "second payment");
    Check(!timer.Tick(5.0f, 130.0f) && timer.Tick(15.0f, 130.0f), "a clock that went back starts over");
    timer.StartLoaded();
    Check(!timer.Tick(500.0f, 65.0f) && !timer.Tick(564.0f, 65.0f) && timer.Tick(565.0f, 65.0f),
          "a loaded save waits a full interval of its difficulty");
}

int main()
{
    TestParseAi2();
    TestClamps();
    TestStartScrap();
    TestAlliances();
    TestAi2Spawn();
    TestAi2UsesPlan();
    TestDecideEndTwoSides();
    TestDecideEndThreeSides();
    TestStrategyGameType();
    TestScrapScout();
    TestLoadedGame();
    TestBonus();
    if (OpenShimTest::ExitCode() != 0)
        return 1;
    std::printf("skirmish_policy_tests: all checks passed\n");
    return 0;
}
