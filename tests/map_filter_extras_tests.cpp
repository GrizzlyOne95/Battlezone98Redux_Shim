#include "map_filter_extras.h"

#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "test_check.h"

namespace
{
    using namespace BZROpenShim::MapFilterExtras;

    void TestKeysRoundTripAndStockKeysAreNotExtras()
    {
        for (const ExtraFilterInfo& info : kExtraFilters)
            CHECK(ExtraFromKey(info.key) == info.extra);
        // Stock keys, and anything else, stay with the stock predicate.
        for (const char* key : {"All Maps", "2", "8", "D", "S", "", "OpenShim:"})
            CHECK(ExtraFromKey(key) == Extra::None);
        CHECK(ExtraFromKey(nullptr) == Extra::None);
    }

    void TestFivePlusUsesTheMaximum()
    {
        CHECK(MatchesExtra(Extra::FivePlusPlayers, 2, 8, "0"));
        CHECK(MatchesExtra(Extra::FivePlusPlayers, 5, 5, "0"));
        CHECK(!MatchesExtra(Extra::FivePlusPlayers, 2, 4, "0"));
        CHECK(!MatchesExtra(Extra::FivePlusPlayers, 1, 1, "0"));
    }

    void TestStockMeansWorkshopIdZero()
    {
        CHECK(MatchesExtra(Extra::StockOnly, 2, 8, "0"));
        CHECK(!MatchesExtra(Extra::StockOnly, 2, 8, "1234567890"));
        CHECK(!MatchesExtra(Extra::StockOnly, 2, 8, ""));
        CHECK(!MatchesExtra(Extra::StockOnly, 2, 8, "00"));
        CHECK(!MatchesExtra(Extra::StockOnly, 2, 8, nullptr));
    }

    void TestStockBz98AndTroSplit()
    {
        CHECK(MatchesExtra(Extra::StockBz98, 2, 8, "0", "multst01.bzn", 'S'));
        CHECK(!MatchesExtra(Extra::StockBz98, 2, 8, "0", "evolve_01.bzn", 'S'));
        CHECK(!MatchesExtra(Extra::StockBz98, 2, 8, "0", "EVOLVE_dm.bzn", 'D'));
        CHECK(!MatchesExtra(Extra::StockBz98, 2, 8, "999999", "multst01.bzn", 'S'));

        CHECK(MatchesExtra(Extra::StockTro, 2, 8, "0", "evolve_01.bzn", 'S'));
        CHECK(MatchesExtra(Extra::StockTro, 2, 8, "0", "EVOLVE_02.BZN", 'D'));
        CHECK(!MatchesExtra(Extra::StockTro, 2, 8, "0", "multst01.bzn", 'S'));
        CHECK(!MatchesExtra(Extra::StockTro, 2, 8, "999999", "evolve_01.bzn", 'S'));
    }

    void TestCrCoopMeansCrWorkshopId()
    {
        CHECK(MatchesExtra(Extra::CrCoop, 2, 4, "3686673790", "bd01cr.bzn", 'S'));
        CHECK(MatchesExtra(Extra::CrCoop, 2, 4, "3686673790", "misn15.bzn", 'S'));
        CHECK(!MatchesExtra(Extra::CrCoop, 2, 4, "0", "bd01cr.bzn", 'S'));
        CHECK(!MatchesExtra(Extra::CrCoop, 2, 4, "36866737900", "bd01cr.bzn", 'S'));
        CHECK(!MatchesExtra(Extra::CrCoop, 2, 4, "", "bd01cr.bzn", 'S'));
        CHECK(!MatchesExtra(Extra::CrCoop, 2, 4, nullptr));
    }

    void TestMpiFilters()
    {
        CHECK(MatchesExtra(Extra::MissionMpi, 2, 4, "0", "mp01.bzn", 'M'));
        CHECK(MatchesExtra(Extra::MissionMpi, 2, 4, "123", "mp01.bzn", 'm'));
        CHECK(!MatchesExtra(Extra::MissionMpi, 2, 4, "0", "mp01.bzn", 'A'));
        CHECK(!MatchesExtra(Extra::MissionMpi, 2, 4, "0", "mp01.bzn", 'S'));

        CHECK(MatchesExtra(Extra::ActionMpi, 2, 4, "0", "ampi01.bzn", 'A'));
        CHECK(MatchesExtra(Extra::ActionMpi, 2, 4, "123", "ampi01.bzn", 'a'));
        CHECK(!MatchesExtra(Extra::ActionMpi, 2, 4, "0", "ampi01.bzn", 'M'));
        CHECK(!MatchesExtra(Extra::ActionMpi, 2, 4, "0", "ampi01.bzn", 'D'));
    }

    void TestFavoritesParsingAndMatching()
    {
        FavoritesList favs;
        CHECK(favs.Empty());
        favs.ParseText(
            "# Comment line\n"
            "\n"
            "0\tmultdm18\n"
            "0   MULTST01.BZN   # inline comment\r\n"
            "737650359\t*\n"
            "badline_no_map\n"
            "   # indented comment\n");
        CHECK(favs.Size() == 3);

        CHECK(favs.Matches("0", "multdm18.bzn"));
        CHECK(favs.Matches("0", "MULTDM18"));
        CHECK(favs.Matches("0", "multst01.bzn"));
        CHECK(favs.Matches("0", "multst01.ini"));
        CHECK(!favs.Matches("0", "multst02.bzn"));
        CHECK(favs.Matches("737650359", "anything_at_all.bzn"));
        CHECK(!favs.Matches("111111111", "multdm18.bzn"));

        CHECK(MatchesExtra(Extra::Favorites, 2, 8, "0", "multdm18.bzn", 'D', &favs));
        CHECK(MatchesExtra(Extra::Favorites, 2, 8, "737650359", "custom.bzn", 'S', &favs));
        CHECK(!MatchesExtra(Extra::Favorites, 2, 8, "0", "other.bzn", 'S', &favs));
        CHECK(!MatchesExtra(Extra::Favorites, 2, 8, "0", "multdm18.bzn", 'D', nullptr));
    }

    void TestModeColors()
    {
        CHECK(MapListModeColorRgb('S') != 0);
        CHECK(MapListModeColorRgb('s') == MapListModeColorRgb('S'));
        CHECK(MapListModeColorRgb('D') != 0);
        CHECK(MapListModeColorRgb('K') != 0);
        CHECK(MapListModeColorRgb('M') != 0);
        CHECK(MapListModeColorRgb('A') != 0);
        CHECK(MapListModeColorRgb('S') != MapListModeColorRgb('D'));
        CHECK(MapListModeColorRgb('?') == 0);
        CHECK(MapListModeColorRgb('\0') == 0);
    }

    void TestUnknownLobbyMapFormatting()
    {
        char out[64] = {};
        CHECK(FormatUnknownLobbyMapName("2785474808", "bccomm14.bzn", out, sizeof(out)));
        CHECK(std::strcmp(out, "2785474808/bccomm14.bzn") == 0);

        CHECK(FormatUnknownLobbyMapName("0", "multst01.bzn", out, sizeof(out)));
        CHECK(std::strcmp(out, "multst01.bzn") == 0);

        CHECK(FormatUnknownLobbyMapName("", "custom.bzn", out, sizeof(out)));
        CHECK(std::strcmp(out, "custom.bzn") == 0);

        CHECK(FormatUnknownLobbyMapName(nullptr, "custom.bzn", out, sizeof(out)));
        CHECK(std::strcmp(out, "custom.bzn") == 0);

        CHECK(!FormatUnknownLobbyMapName("2785474808", "", out, sizeof(out)));
        CHECK(out[0] == '\0');
        CHECK(!FormatUnknownLobbyMapName("2785474808", nullptr, out, sizeof(out)));
        CHECK(!FormatUnknownLobbyMapName("2785474808", "map.bzn", nullptr, 0));
    }

    void TestNoneKeepsEverything()
    {
        CHECK(MatchesExtra(Extra::None, 0, 0, nullptr));
    }

    void TestSearch()
    {
        CHECK(ContainsIgnoreCase("Achilles Heel", "achilles"));
        CHECK(ContainsIgnoreCase("Achilles Heel", "HEEL"));
        CHECK(ContainsIgnoreCase("Achilles Heel", "s h"));
        CHECK(!ContainsIgnoreCase("Achilles Heel", "Heels"));
        CHECK(ContainsIgnoreCase("abc", ""));
        CHECK(ContainsIgnoreCase("abc", nullptr));
        CHECK(ContainsIgnoreCase(nullptr, ""));
        CHECK(!ContainsIgnoreCase(nullptr, "a"));
        CHECK(ContainsIgnoreCase("aab", "ab")); // restarts after a partial match

        CHECK(MatchesSearch("Achilles Heel", "mpach01.bzn", "mpach"));
        CHECK(MatchesSearch("Achilles Heel", "mpach01.bzn", "heel"));
        CHECK(!MatchesSearch("Achilles Heel", "mpach01.bzn", "titan"));
    }
}

int main()
{
    TestKeysRoundTripAndStockKeysAreNotExtras();
    TestFivePlusUsesTheMaximum();
    TestStockMeansWorkshopIdZero();
    TestStockBz98AndTroSplit();
    TestMpiFilters();
    TestFavoritesParsingAndMatching();
    TestModeColors();
    TestUnknownLobbyMapFormatting();
    TestCrCoopMeansCrWorkshopId();
    TestNoneKeepsEverything();
    TestSearch();
    if (OpenShimTest::FailureCount())
    {
        std::printf("%d failure(s)\n", OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("map_filter_extras_tests: ok\n");
    return 0;
}
