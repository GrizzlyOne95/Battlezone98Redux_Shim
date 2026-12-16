#include "subtitles_policy.h"
#include "test_check.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

using namespace BZROpenShim::Subtitles;

namespace
{
    using OpenShimTest::Check;

    // Fixed-width stand-in for the game's text measure: 10 units a character.
    float MeasureTen(const char* text)
    {
        return static_cast<float>(std::strlen(text)) * 10.0f;
    }

    std::string LineOf(const char* text, const Layout& layout, size_t index)
    {
        return std::string(text + layout.start[index], layout.length[index]);
    }

    void TestStems()
    {
        char stem[kMaxStemChars + 1] = {};
        Check(StemFromName("misn0101.wav", kNameBufferChars, stem) && std::string_view(stem) == "misn0101",
              "extension is dropped");
        Check(StemFromName("MISNS211.WAV", kNameBufferChars, stem) && std::string_view(stem) == "misns211",
              "stem is lowercased");
        Check(StemFromName("tran0401", kNameBufferChars, stem) && std::string_view(stem) == "tran0401",
              "a name with no extension is its own stem");
        Check(StemFromName("a\\b/abetty1.wav", 32, stem) && std::string_view(stem) == "abetty1",
              "folders are dropped");
        Check(!StemFromName(nullptr, kNameBufferChars, stem), "null name rejected");
        Check(!StemFromName("", kNameBufferChars, stem), "empty name rejected");
        Check(!StemFromName(".wav", kNameBufferChars, stem), "extension alone rejected");
        Check(!StemFromName("bad name.wav", kNameBufferChars, stem) && stem[0] == '\0',
              "a space is not part of a voice file name");
        // The game's buffer is not trusted to be terminated.
        const char unterminated[kNameBufferChars] = { 'm', 'i', 's', 'n', '0', '1', '0', '1', '.', 'w', 'a', 'v',
                                                      'x', 'x', 'x', 'x' };
        Check(!StemFromName(unterminated, kNameBufferChars, stem) || std::strlen(stem) <= kMaxStemChars,
              "an unterminated buffer never overruns the stem");
    }

    void TestSanitize()
    {
        char out[kMaxTextChars + 1] = {};
        Check(SanitizeText("", out) == 0 && out[0] == '\0', "empty text gives nothing");
        Check(SanitizeText(" \r\n\t ", out) == 0, "whitespace alone gives nothing");
        Check(SanitizeText("  Hold  the line.\r\nMove out!\t", out) > 0 &&
                  std::string_view(out) == "Hold the line. Move out!",
              "line breaks and runs of spaces become single spaces");
        Check(SanitizeText("Press the <kbd>T</kbd> key.", out) > 0 && std::string_view(out) == "Press the T key.",
              "key markup is dropped");
        Check(SanitizeText("1 < 2 and <not a tag", out) > 0 && std::string_view(out) == "1 < 2 and <not a tag",
              "a lone angle bracket is kept");
        Check(SanitizeText("\xEF\xBB\xBFIt\xE2\x80\x99s \xE2\x80\x9Chere\xE2\x80\x9D\xE2\x80\xA6 ok\xE2\x80\x94yes", out) > 0 &&
                  std::string_view(out) == "It's \"here\"... ok-yes",
              "byte-order mark dropped and typographic punctuation mapped to ASCII");
        Check(SanitizeText("caf\xE9", out) == 4 && static_cast<unsigned char>(out[3]) == 0xE9,
              "a single high byte (the game's ANSI font) is kept");
        Check(SanitizeText("\xC2\xA0\xE4", out, false) == 3 && static_cast<unsigned char>(out[0]) == 0xC2,
              "Windows-1251 text keeps letters that look like UTF-8 punctuation");
        std::string cutAtSpace(kMaxTextChars - 1, 'a');
        cutAtSpace += " tail";
        Check(SanitizeText(cutAtSpace, out) == kMaxTextChars - 1 && out[kMaxTextChars - 2] == 'a' &&
                  out[kMaxTextChars - 1] == '\0',
              "a cap that lands after a space leaves no trailing space");
        const std::string longText(kMaxTextChars + 200, 'a');
        Check(SanitizeText(longText, out) == kMaxTextChars && out[kMaxTextChars] == '\0',
              "text is capped at the buffer");
    }

    void TestSize()
    {
        Check(ParseSize("Large") == kLargeScale && ParseSize(" LARGE ") == kLargeScale, "Large in any case");
        Check(ParseSize("Extra Large") == kExtraLargeScale && ParseSize("extralarge") == kExtraLargeScale,
              "Extra Large with or without the space");
        Check(ParseSize("Normal") == 1.0f && ParseSize("") == 1.0f && ParseSize("larger") == 1.0f &&
                  ParseSize("1.2.3") == 1.0f && ParseSize("-2") == 1.0f && ParseSize(".") == 1.0f,
              "anything else is Normal");
        Check(ParseSize("1.25") > 1.249f && ParseSize("1.25") < 1.251f, "a plain number is the scale");
        Check(ParseSize("0.1") == kMinScale && ParseSize("9") == kMaxScale, "numbers are held to the range");
    }

    void TestLanguageAndWav()
    {
        Check(std::string_view(LanguageCode(1)).empty() && std::string_view(LanguageCode(0)).empty() &&
                  std::string_view(LanguageCode(8)).empty(),
              "English and unknown languages have no suffix");
        Check(std::string_view(LanguageCode(2)) == "fr" && std::string_view(LanguageCode(6)) == "pt" &&
                  std::string_view(LanguageCode(7)) == "ru",
              "codes follow the game's language index");

        std::vector<uint8_t> wav;
        const auto tag = [&wav](const char* text) { wav.insert(wav.end(), text, text + 4); };
        const auto u32 = [&wav](uint32_t v) {
            for (int i = 0; i < 4; ++i)
                wav.push_back(static_cast<uint8_t>(v >> (8 * i)));
        };
        tag("RIFF"); u32(0); tag("WAVE");
        tag("LIST"); u32(3); wav.insert(wav.end(), 4, 0); // odd chunk and its pad byte
        tag("fmt "); u32(16); u32(0x00010001); u32(11025); u32(11025); u32(0x00080001);
        tag("data"); u32(22050);
        const size_t header = wav.size();
        wav.resize(header + 22050);
        Check(WavDurationMs(wav.data(), wav.size(), wav.size()) == 2000, "length is data bytes over byte rate");
        Check(WavDurationMs(wav.data(), wav.size() - 11025, wav.size() - 11025) == 1000, "a short file bounds it");
        Check(WavDurationMs(wav.data(), header, header) == 0, "no samples is unknown");
        Check(WavDurationMs(wav.data(), 20, wav.size()) == 0 && WavDurationMs(nullptr, 0, 0) == 0,
              "a cut header is unknown");
        wav[0] = 'X';
        Check(WavDurationMs(wav.data(), wav.size(), wav.size()) == 0, "not a WAV is unknown");
    }

    void TestTable()
    {
        const std::string data =
            "; comment\r\n"
            "\r\n"
            "tran0401\t11714\tIn this exercise, Commander.\r\n"
            "misn0101\t20259\tWelcome to the Moon, Commander.\n"
            "broken row\n"
            "Upper01\t100\tStem must be lowercase.\n"
            "zero\t0\tNo clip length.\n"
            "misn0101\t5\tDuplicate.\n"
            "abc\t12x\tBad number.\n";
        std::vector<TableEntry> table;
        std::vector<std::string> errors;
        Check(ParseTable(data, table, &errors) == 2, "two good rows kept");
        Check(errors.size() == 5, "each bad row is reported: " + std::to_string(errors.size()));
        Check(table.size() == 2 && table[0].stem == "misn0101" && table[1].stem == "tran0401", "rows are sorted by stem");
        const TableEntry* entry = FindEntry(table, "misn0101");
        Check(entry && entry->durationMs == 20259 && entry->text == "Welcome to the Moon, Commander.",
              "first copy of a duplicated stem wins");
        Check(FindEntry(table, "tran0401") && !FindEntry(table, "tran0402") && !FindEntry(table, ""),
              "lookup finds only what is there");
        std::vector<TableEntry> empty;
        Check(ParseTable("", empty) == 0 && !FindEntry(empty, "misn0101"), "empty table");
    }

    void TestEstimate()
    {
        Check(EstimateDurationMs(0) == kMinEstimateMs && EstimateDurationMs(10) == kMinEstimateMs, "short lines get the floor");
        Check(EstimateDurationMs(180) == 10000, "18 characters a second");
    }

    void TestWrap()
    {
        Layout layout;
        const char* text = "alpha beta gamma delta epsilon";
        WrapText(text, 110.0f, MeasureTen, layout); // 11 characters a line
        Check(layout.count == 3, "three lines: " + std::to_string(layout.count));
        Check(LineOf(text, layout, 0) == "alpha beta" && LineOf(text, layout, 1) == "gamma delta" &&
                  LineOf(text, layout, 2) == "epsilon",
              "greedy wrap breaks between words");

        WrapText("short", 1000.0f, MeasureTen, layout);
        Check(layout.count == 1 && layout.length[0] == 5, "a short line is one line");

        const char* wide = "tiny supercalifragilistic end";
        WrapText(wide, 60.0f, MeasureTen, layout);
        Check(layout.count == 3 && LineOf(wide, layout, 1) == "supercalifragilistic",
              "a word wider than the line gets its own line");

        WrapText("", 100.0f, MeasureTen, layout);
        Check(layout.count == 0, "empty text has no lines");
        WrapText(nullptr, 100.0f, MeasureTen, layout);
        Check(layout.count == 0, "null text has no lines");

        // A word longer than a line buffer is cut, and every character is kept.
        const std::string run(kMaxLineChars * 2 + 10, 'x');
        WrapText(run.c_str(), 100000.0f, MeasureTen, layout);
        size_t covered = 0;
        for (size_t i = 0; i < layout.count; ++i)
            covered += layout.length[i];
        Check(layout.count == 3 && covered == run.size(), "an unbroken run is cut into line buffers");

        // More lines than the layout holds: the rest is dropped, not overrun.
        std::string many;
        for (size_t i = 0; i < kMaxLines + 20; ++i)
            many += "word ";
        many.resize((std::min)(many.size(), kMaxTextChars));
        WrapText(many.c_str(), 40.0f, MeasureTen, layout);
        Check(layout.count == kMaxLines, "line count is capped");
    }

    void TestPaging()
    {
        Layout layout;
        Paging paging;
        const char* text = "aaaaaaaaaa bbbbbbbbbb cccccccccc dddddddddd eeeeeeeeee ffffffffff";
        WrapText(text, 100.0f, MeasureTen, layout); // six lines of ten
        Check(layout.count == 6, "six lines");
        BuildPaging(layout, 12000, paging);
        Check(paging.count == 3, "two lines a page");
        Check(paging.endMs[0] == 4000 && paging.endMs[1] == 8000 && paging.endMs[2] == 12000,
              "equal pages share the clip equally");
        Check(PageAt(paging, 0) == 0 && PageAt(paging, 3999) == 0 && PageAt(paging, 4000) == 1 &&
                  PageAt(paging, 8000) == 2,
              "page follows elapsed time");
        Check(PageAt(paging, 999999) == 2, "the last page stays until the line ends");

        // A clip too short for the minimum page time still shows every page.
        BuildPaging(layout, 3000, paging);
        Check(paging.count == 3 && paging.endMs[0] == 1000 && paging.endMs[2] == 3000,
              "short clip squeezes the pages into its length");

        // Uneven pages: the longer page gets more time, the short one its floor.
        const char* uneven = "aaaaaaaaaa bbbbbbbbbb cc";
        WrapText(uneven, 100.0f, MeasureTen, layout);
        BuildPaging(layout, 20000, paging);
        Check(paging.count == 2 && paging.endMs[0] > 15000 && paging.endMs[1] - paging.endMs[0] >= kMinPageMs,
              "time follows the share of characters, with a floor");

        Layout none;
        BuildPaging(none, 5000, paging);
        Check(paging.count == 0 && PageAt(paging, 100) == 0, "no lines, no pages");
    }

    void TestElapsed()
    {
        Check(AdvanceElapsed(100, 1000, 1016) == 116, "a normal frame adds its length");
        Check(AdvanceElapsed(100, 1000, 9000) == 100 + kMaxFrameStepMs, "a stall adds one capped step");
        Check(AdvanceElapsed(100, 1000, 900) == 100, "a clock that went backwards adds nothing");
    }

    void TestBox()
    {
        const Box one = ComputeBox(1920, 1080, 600.0f, 20.0f, 1);
        const Box two = ComputeBox(1920, 1080, 600.0f, 20.0f, 2);
        Check(one.textX == 960 && two.textX == 960, "text is centred");
        Check(one.x1 < 960 - 300 && one.x2 > 960 + 300, "panel is wider than the text");
        Check(one.y2 == two.y2 && one.y2 == (1080 * 955) / 1000, "bottom edge is fixed");
        Check(two.y1 < one.y1, "a second line grows the panel upwards");
        Check(two.textY > two.y1 && two.textY + two.lineStep + 20 <= two.y2, "both lines sit inside the panel");
        const Box narrow = ComputeBox(640, 480, 5000.0f, 16.0f, 2);
        Check(narrow.x1 >= 8 && narrow.x2 <= 640 - 8, "panel never leaves the view");
        Check(MaxLineWidth(1920) == 1075.0f && MaxLineWidth(320) == 240.0f, "wrap width is 56% of the view, with a floor");
    }

#ifdef OPENSHIM_SUBTITLE_TABLE
    // The shipped table parses clean and wraps inside the layout at the
    // narrowest width the painter uses.
    void TestShippedTable()
    {
        std::ifstream file(OPENSHIM_SUBTITLE_TABLE, std::ios::binary);
        const std::string data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        Check(!data.empty(), "shipped table is readable");
        std::vector<TableEntry> table;
        std::vector<std::string> errors;
        const size_t rows = ParseTable(data, table, &errors);
        Check(errors.empty(), "shipped table has no bad rows" + (errors.empty() ? std::string() : ": " + errors[0]));
        Check(rows >= 700, "shipped table holds the stock lines: " + std::to_string(rows));
        const TableEntry* entry = FindEntry(table, "misn0101");
        Check(entry && entry->text.rfind("Welcome to the Moon", 0) == 0, "misn0101 is the first training line");
        Check(FindEntry(table, "tran0406") && FindEntry(table, "tran0406")->text.find('<') == std::string_view::npos,
              "key markup is gone from the shipped text");

        size_t truncated = 0;
        for (const TableEntry& row : table)
        {
            char text[kMaxTextChars + 1] = {};
            const size_t length = SanitizeText(row.text, text);
            if (length != row.text.size())
                ++truncated;
            Layout layout;
            // 24 characters a line is narrower than a 640-wide view gives at Large.
            WrapText(text, 240.0f, MeasureTen, layout);
            // Every non-space character is on some line.
            size_t nonSpace = 0, coveredNonSpace = 0;
            for (size_t i = 0; i < length; ++i)
                if (text[i] != ' ')
                    ++nonSpace;
            for (size_t i = 0; i < layout.count; ++i)
                for (size_t j = 0; j < layout.length[i]; ++j)
                    if (text[static_cast<size_t>(layout.start[i]) + j] != ' ')
                        ++coveredNonSpace;
            if (nonSpace != coveredNonSpace)
                ++truncated;
        }
        Check(truncated == 0,
              "every shipped line survives sanitizing and wrapping whole, lost: " + std::to_string(truncated));
    }
#endif
}

int main()
{
    TestStems();
    TestSanitize();
    TestSize();
    TestLanguageAndWav();
    TestTable();
    TestEstimate();
    TestWrap();
    TestPaging();
    TestElapsed();
    TestBox();
#ifdef OPENSHIM_SUBTITLE_TABLE
    TestShippedTable();
#endif
    std::printf("subtitles_policy_tests: %s\n", OpenShimTest::ExitCode() == 0 ? "ok" : "FAILED");
    return OpenShimTest::ExitCode();
}
