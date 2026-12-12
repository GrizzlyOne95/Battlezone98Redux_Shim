#include "engine_flame_color.h"
#include "test_check.h"

using namespace BZROpenShim::EngineFlameColor;
using OpenShimTest::Check;

int main()
{
    Check(ReadOdf("[HoverCraftClass]\nflameColor = \"red\"\n") == 2,
          "canonical stock HoverCraftClass section is supported");
    Check(ReadOdf("[HoverCraft]\r\nflameColor = \"GrEeN\" // custom\r\n") == 3,
          "section, key and value ignore case and accept quotes/comments");
    Check(ReadOdf("[hovercraft]\nFLAMECOLOR='blackdog' ; blood red") == 5,
          "blackdog is available through the ODF");
    Check(ReadOdf("[HoverCraft]\nflameColor=orange\n[Other]\nflameColor=red") == 4,
          "other sections cannot override HoverCraft");
    Check(ReadOdf("flameColor=blue\n[GameObjectClass]\nflameColor=red") == Unspecified,
          "only HoverCraft keys apply");
    for (const char* value : {"purple", "#ff0000", "blue extra", "\"blue", "6", ""})
        Check(Parse(value) == Unspecified, "unsupported colors retain faction fallback");
    Check(ReadOdf("[HoverCraft]\nflameColor=default") == 0,
          "explicit stock is distinct from missing or invalid");
    constexpr char terminated[] = "[HoverCraftClass]\nflameColor=blue\0ignored";
    Check(ReadOdf(std::string_view(terminated, sizeof(terminated) - 1)) == 1,
          "engine item terminator is not part of the value");
    Check(Parse("blue") == 1 && Parse("red") == 2 && Parse("green") == 3 &&
          Parse("orange") == 4 && Parse("blackdog") == 5, "all texture choices");
    const int pink = RgbTag | 0xFF3399;
    Check(Parse("\"1.0 0.2 0.6\"") == pink &&
          ReadOdf("[HoverCraftClass]\nflameColor=\"1.0 0.2 0.6\" ; pink") == pink,
          "normalized RGB produces the requested pink");
    Check(Parse("0 0 0") == RgbTag && Parse("1 1 1") == (RgbTag | 0xFFFFFF),
          "black and white are explicit RGB choices");
    for (const char* bad : {"1 0", "1 0 0 0", "1.1 0 0", "-0.1 0 0", "nan 0 1",
                            "1 inf 0", "1.0.2.6", "1,0,1", "1 0 1 extra"})
        Check(Parse(bad) == Unspecified, "malformed or out-of-range RGB falls back");
    Check(Select(0, pink, false, 'a') == pink && Select(2, pink, true, 'a') == 2,
          "RGB works independently of faction coloring and retains EXU priority");
    Check(TintVertex(0xA0ABCDEF, 0xFF3399) == 0xA0FF3399,
          "RGB tint retains native sprite alpha");
    Check(TintVertex(0x60000000, 0xFF0000) == 0x60FF0000 &&
          TintVertex(0xFF000000, 0x003300) == 0xFF003300 &&
          TintVertex(0xFF000000, 0x000099) == 0xFF000099,
          "additive channel passes isolate red green and blue");
    Check(Select(2, 3, true, 'a') == 2, "EXU beats ODF and faction");
    Check(Select(0, 3, false, 's') == 3, "ODF applies with faction coloring disabled");
    Check(Select(0, 0, true, 'a') == 0, "explicit default suppresses faction tint");
    Check(Select(0, Unspecified, true, 'a') == 1 &&
          Select(0, Unspecified, true, 's') == 4 &&
          Select(0, Unspecified, true, 'c') == 3 &&
          Select(0, Unspecified, true, 'b') == 5, "faction mapping is preserved");
    Check(Select(0, Unspecified, false, 'a') == 0 &&
          Select(0, Unspecified, true, 'x') == 0, "stock fallbacks");

    size_t count = 0;
    const char* const* names = CandidateNames(1, count);
    Check(count == 4 && std::string_view(names[0]) == "exhaust_b.0" &&
          std::string_view(names[1]) == "exhaust_b", "blue tries the stock exhaust_b sprites first");
    names = CandidateNames(4, count);
    Check(count == 6 && std::string_view(names[0]) == "cr_exhaust_cca.0", "orange prefers CR's CCA sheet");
    names = CandidateNames(5, count);
    Check(count == 6 && std::string_view(names[0]) == "cr_exhaust_blackdog.0", "Black Dog prefers CR's sheet");
    names = CandidateNames(pink, count);
    Check(count == 4 && std::string_view(names[0]) == "exhaust_r.0", "RGB's first pass is the red manager");
    Check(CandidateNames(0, count) == nullptr && count == 0 &&
          CandidateNames(Unspecified, count) == nullptr, "stock has no candidates");

    FlameCheck nsdf;
    nsdf.finalColor = 1;
    nsdf.odfColor = Unspecified;
    nsdf.factionEnabled = true;
    nsdf.faction = 'a';
    nsdf.sprite = "exhaust_b.0";
    nsdf.expected = "exhaust_b.0";
    Check(FlameCheckPasses(nsdf), "handle naming the expected sprite passes");
    nsdf.sprite = "EXHAUST_B.0";
    Check(FlameCheckPasses(nsdf), "sprite names compare without case");
    nsdf.sprite = "exhaust_r.0";
    Check(!FlameCheckPasses(nsdf), "#1124: right colour id, stale handle naming exhaust_r.0 fails");
    nsdf.sprite = nullptr;
    Check(!FlameCheckPasses(nsdf), "handle outside the live table fails");
    nsdf.expected = nullptr;
    nsdf.usedStockManager = true;
    Check(FlameCheckPasses(nsdf), "no candidate in the table: designed stock fallback passes");

    // Orange/blood-red without a mod sprite fall back to an RGB tint over stock sprites.
    Check(IsRgb(FallbackRgb(4)) && FallbackRgb(4) == Rgb(255, 106, 20), "CCA orange falls back to an RGB tint");
    Check(IsRgb(FallbackRgb(5)) && FallbackRgb(5) == Rgb(184, 16, 16), "Black Dog falls back to a blood-red tint");
    Check(FallbackRgb(1) == 1 && FallbackRgb(2) == 2 && FallbackRgb(0) == 0, "stock-sprite colours are unchanged");
    {
        size_t n = 0;
        const char* const* tint = CandidateNames(FallbackRgb(4), n);
        Check(n > 0 && Equal(tint[0], "exhaust_r.0"), "the tint draws through the stock red sprite first");
    }
    nsdf.usedStockManager = false;
    Check(!FlameCheckPasses(nsdf), "no candidate in the table but a variant manager drew: fails");

    FlameCheck stock;
    stock.finalColor = 0;
    stock.factionEnabled = true;
    for (char faction : {'a', 'c', 'b'})
    {
        stock.faction = faction;
        Check(!FlameCheckPasses(stock), "faction VFX on, no override, a/c/b on stock fails");
    }
    stock.faction = 'a';
    stock.odfColor = 0;
    Check(FlameCheckPasses(stock), "explicit ODF default keeps stock");
    stock.odfColor = Unspecified;
    stock.exuColor = 2;
    Check(FlameCheckPasses(stock), "an EXU colour counts as an override");
    stock.exuColor = 0;
    stock.factionEnabled = false;
    Check(FlameCheckPasses(stock), "faction VFX off keeps stock");
    stock.factionEnabled = true;
    stock.faction = 'x';
    Check(FlameCheckPasses(stock), "unknown prefixes stay stock");

    Check(!FlameHandleStale(true, "EXHAUST_B.0", "exhaust_b.0"), "handle still naming its sprite is kept");
    Check(FlameHandleStale(true, "exhaust_r.0", "exhaust_b.0"), "#1124: blue handle now naming exhaust_r.0 is stale");
    Check(FlameHandleStale(true, nullptr, "exhaust_b.0"), "handle outside the live table is stale");
    Check(!FlameHandleStale(false, nullptr, "exhaust_b.0"), "unreadable sprite table keeps the handle");
    Check(!FlameHandleStale(true, "exhaust_r.0", nullptr), "no recorded name: nothing to validate");
    return OpenShimTest::ExitCode();
}
