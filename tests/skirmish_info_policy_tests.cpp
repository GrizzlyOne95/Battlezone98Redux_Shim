#include "skirmish_info_policy.h"
#include "test_check.h"
#include <string>
#include <vector>

using namespace BZROpenShim::SkirmishInfoPolicy;
using OpenShimTest::Check;
using Lines = std::vector<std::string>;

int main()
{
    // ---- map facts ----
    const Lines all{ "WORLD: Venus", "SIZE: Medium", "POWERUPS: No", "GEYSERS: 7", "SCRAP: 90+" };
    Check(MapFacts("WORLD: Venus\r\nSIZE: Medium\r\nPOWERUPS: No\r\nGEYSERS: 7\t\r\nSCRAP: 90+") == all, "CRLF header");
    Check(MapFacts("WORLD: Venus\nSIZE: Medium\nPOWERUPS: No\nGEYSERS: 7\t\tSCRAP: 90+") == all, "two facts on one line");
    Check(MapFacts("WORLD: Venus\rSIZE: Medium\rPOWERUPS: No\rGEYSERS: 7   SCRAP: 90+\r") == all, "lone CR, spaces between");
    Check(MapFacts("\xEF\xBB\xBF\r\n WORLD:\tVenus \r\n\r\nSIZE:  Medium\r\nPOWERUPS : No\nGEYSERS:\t7\tSCRAP:\t90+").size() == 5,
          "BOM, blank lines, tabs after the colon");
    Check(MapFacts("WORLD\t: Venus") == Lines{ "WORLD : Venus" }, "tab before the colon");
    Check(MapFacts("world: venus\nsize: medium") == Lines{ "world: venus", "size: medium" }, "any case, shown as written");

    // Placeholders are left out; a header of nothing else shows nothing.
    Check(MapFacts("WORLD: ?\r\nSIZE: ?\r\nPOWERUPS: ?\r\nGEYSERS: ?\tSCRAP: ?").empty(), "placeholder header");
    Check(MapFacts("WORLD: Venus\nSIZE: ?\nSCRAP:\n") == Lines{ "WORLD: Venus" }, "only the placeholder facts hidden");

    // Prose around the header.
    Check(MapFacts("GEYSERS: 7\nHold the ridge.\nSCRAP: 90") == Lines{ "GEYSERS: 7" }, "prose ends the header");
    Check(MapFacts("My Map\nby Someone\nWORLD: Venus\nGEYSERS: 7") == Lines{ "WORLD: Venus", "GEYSERS: 7" },
          "title lines before the header");
    Check(MapFacts("Commander: hold the ridge.\nGood luck.").empty(), "a briefing is not a header");
    Check(MapFacts("Hold the ridge until help arrives.").empty(), "no colon at all");
    Check(MapFacts("WORLD: " + std::string(200, 'x')).empty(), "a long value is prose");
    Check(MapFacts("").empty() && MapFacts("\r\n \t\r\n").empty(), "empty text");
    Check(MapFacts(std::string("WORLD: Venus\nSIZE: S\0SCRAP: 1", 29)).size() == 2, "text ends at a NUL");

    // Translated labels, with ANSI letters.
    Check(MapFacts("WELT: Venus\r\nGR\xD6SSE: Mittel\r\nPOWERUPS: Nein\r\nGEYSIRE: 7\tSCHROTT: 90").size() == 5, "translated header");
    Check(MapFacts("MONDE: V\xE9nus\nTAILLE: Moyen\nFERRAILLE: 90") ==
              Lines{ "MONDE: V\xE9nus", "TAILLE: Moyen", "FERRAILLE: 90" },
          "no known label, three facts");
    Check(MapFacts("MONDE: V\xE9nus\nTAILLE: Moyen").empty(), "two unknown labels are not a header");
    Check(MapFacts("A: 1\nB: 2\nC: 3\nD: 4\nE: 5\nF: 6").size() == kMaxFacts, "capped");

    // ---- ship description ----
    const auto fits = [](const std::string& s) { return s.size() <= 12; };
    Check(ShipLines("HULL: 1000\r\nAMMO: 500\r\n\r\n  Gun\tx2 \r\n", 6, fits) == Lines{ "HULL: 1000", "AMMO: 500", "Gun x2" },
          "blank lines skipped, tabs and ends cleaned");
    Check(ShipLines("Very Long Cannon x2\nMine", 6, fits) == Lines{ "Very Long", "Cannon x2", "Mine" }, "wrapped at a space");
    Check(ShipLines("Very Long Cannon x2\nMine", 2, fits) == Lines{ "Very Long Cannon x2", "Mine" }, "no line to spare: left whole");
    Check(ShipLines("Unbreakablelongname x2", 6, fits) == Lines{ "Unbreakablelongname x2" }, "first word too wide: left whole");
    Check(ShipLines("one two three four five six seven", 2, fits) == Lines{ "one two", "three four five six seven" },
          "wrapping stops at the cap");
    Check(ShipLines("a\nb\nc\nd\ne\nf\ng", 6, fits).size() == 6, "capped");
    Check(ShipLines("", 6, fits).empty() && ShipLines("\r\r\n\n", 6, fits).empty(), "empty text");

    return OpenShimTest::ExitCode();
}
