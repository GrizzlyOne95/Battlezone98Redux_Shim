#include "save_list_policy.h"
#include "test_check.h"

#include <string>
#include <vector>

using namespace BZROpenShim::SaveListPolicy;
using Names = std::vector<std::wstring>;

namespace
{
    void NameTests()
    {
        for (const wchar_t* good : { L"game1.sav", L"game10.sav", L"GAME3.SAV", L"auto.sav", L"quick.Sav",
                                     L"my save (2).sav", L"a.b.sav", L"caf\u00e9.sav", L"company.sav", L"nullity.sav",
                                     L"computer1.sav", L".x.sav" })
            CHECK(IsDeletableSaveName(good));

        for (const wchar_t* bad : {
                 L"", L".sav", L"sav", L"game1", L"game1.bzn", L"game1.sav.bak", L"game1.savx", L"game1.sav.",
                 L"game1.sav ", L"game1.sav\\", L"game1.sav:x", L"game1.sav::$DATA", L"game1:x.sav", L"x.txt:y.sav",
                 L"..\\game1.sav", L"../game1.sav", L"..game1.sav", L"a..sav", L"a...sav", L"sub\\game1.sav",
                 L"sub/game1.sav", L"\\game1.sav", L"\\\\host\\s\\game1.sav", L"C:\\game1.sav", L"C:game1.sav",
                 L"*.sav", L"game?.sav", L"game*.sav", L"a\"b.sav", L"a<b.sav", L"a>b.sav", L"a|b.sav", L"a\nb.sav",
                 L"a\x01.sav", L"game1 .sav", L" .sav", L"con.sav", L"NUL.sav", L"nul.x.sav", L"com1.sav",
                 L"LPT9.sav", L"aux .sav", L"game1.sav.openshim-objectives", L"game1.label.txt" })
        {
            CHECK(!IsDeletableSaveName(bad));
            CHECK(SideFiles(bad).empty());
        }

        // An embedded NUL would cut the path short of its extension.
        CHECK(!IsDeletableSaveName(std::wstring(L"game1\0.sav", 10)));
        CHECK(!IsDeletableSaveName(std::wstring(300, L'a') + L".sav"));
        CHECK(IsDeletableSaveName(std::wstring(196, L'a') + L".sav"));

        // Exactly three side files, none of another slot.
        CHECK((SideFiles(L"game1.sav") == Names{ L"game1.sav.openshim-objectives", L"game1.sav.openshim-rallies",
                                                 L"game1.label.txt" }));
        CHECK((SideFiles(L"auto.sav") == Names{ L"auto.sav.openshim-objectives", L"auto.sav.openshim-rallies",
                                                L"auto.label.txt" }));
        for (const std::wstring& side : SideFiles(L"game1.sav"))
        {
            CHECK(!IsDeletableSaveName(side));
            for (const std::wstring& other : SideFiles(L"game10.sav"))
                CHECK(!SameName(side, other));
        }

        CHECK(GameSlot(L"game1.sav") == 1);
        CHECK(GameSlot(L"Game10.SAV") == 10);
        CHECK(GameSlot(L"game100.sav") == 100);
        for (const wchar_t* none : { L"game0.sav", L"game101.sav", L"game01.sav", L"game.sav", L"game1", L"game1a.sav",
                                     L"game-1.sav", L"game999999999999.sav", L"gamf1.sav", L"auto.sav", L"game1.bzn" })
            CHECK(GameSlot(none) == 0);

        // 15 characters and the NUL fill the engine's name buffer.
        CHECK(IsLoadableSaveName(L"12345678901.sav"));
        CHECK(!IsLoadableSaveName(L"123456789012.sav"));
        CHECK(!IsLoadableSaveName(L"caf\u00e9.sav"));
        CHECK(!IsLoadableSaveName(L"game1.bzn"));

        CHECK(IsSaveFolder(L"C:\\Games\\Battlezone 98 Redux\\save"));
        CHECK(IsSaveFolder(L"Z:\\home\\me\\bz\\Save"));
        CHECK(IsSaveFolder(L"\\\\nas\\bz\\save"));
        for (const wchar_t* bad : { L"", L"\\save", L"save", L"C:\\Games", L"C:\\Games\\saves", L"C:\\Games\\save\\",
                                    L"C:\\G?\\save", L"C:\\Gamessave" })
            CHECK(!IsSaveFolder(bad));
    }

    void ListTests()
    {
        const Names files = { L"zeta.sav", L"game12.sav", L"game2.sav", L"quick.sav", L"auto.sav", L"auto2.sav",
                              L"Alpha.sav", L"game11.sav", L"game101.sav", L"game10.sav", L"notes.txt" };
        CHECK((ExtraSaves(files, { L"AUTO.sav", L"quick.sav" }) ==
               Names{ L"game11.sav", L"game12.sav", L"Alpha.sav", L"auto2.sav", L"game101.sav", L"zeta.sav" }));
        // With no AutoSave row the file is listed like any other.
        CHECK(ExtraSaves({ L"auto.sav" }, {}).size() == 1);
        CHECK(ExtraSaves({}, {}).empty());

        CHECK(ClampScroll(-5, 40) == 0);
        CHECK(ClampScroll(35, 40) == 30);
        CHECK(ClampScroll(5, 10) == 0);
        CHECK(ClampScroll(5, 0) == 0);

        CHECK(SlotForRow(1, 0) == 1);
        CHECK(SlotForRow(10, 0) == 10);
        CHECK(SlotForRow(3, 15) == 18);
        CHECK(SlotForRow(10, kMaxSlots - kRows) == kMaxSlots);
        CHECK(SlotForRow(0, 5) == 0);
        CHECK(SlotForRow(11, 0) == 0);
        CHECK(SlotForRow(1, -1) == 0);
        CHECK(SlotForRow(1, kMaxSlots - kRows + 1) == 0);
    }

    void DeleteTests()
    {
        DeleteArm arm;
        CHECK(!ConfirmDelete(arm, L"game1.sav", 1000));
        CHECK(!ConfirmDelete(arm, L"game1.sav", 1100));  // a double click
        CHECK(arm.at == 1000);
        CHECK(ConfirmDelete(arm, L"GAME1.sav", 1000 + kDeleteGapMs));
        CHECK(arm.name.empty());
        CHECK(!ConfirmDelete(arm, L"game1.sav", 1500));  // spent: a third click asks again

        // Another save never inherits the arm, whatever row it is on.
        CHECK(!ConfirmDelete(arm, L"game10.sav", 2500));
        CHECK(!ConfirmDelete(arm, L"game1.sav", 3500));
        CHECK(ConfirmDelete(arm, L"game1.sav", 3500 + kDeleteWindowMs));

        CHECK(!ConfirmDelete(arm, L"game1.sav", 10000));
        CHECK(!ConfirmDelete(arm, L"game1.sav", 10001 + kDeleteWindowMs));  // too late: asks again
        CHECK(ConfirmDelete(arm, L"game1.sav", 11000 + kDeleteWindowMs));

        CHECK(!ConfirmDelete(arm, L"game1.sav", 20000));
        arm = DeleteArm();  // what a scroll or a list refresh does
        CHECK(!ConfirmDelete(arm, L"game1.sav", 21000));
        CHECK(!ConfirmDelete(arm, L"", 22000));
        CHECK(!ConfirmDelete(arm, L"", 23000));
    }

    std::string Record(char type, const std::string& data)
    {
        return std::string{ type, '\x7f', static_cast<char>(data.size() & 0xFF),
                            static_cast<char>(data.size() >> 8) } + data;
    }

    std::string Padded(std::string text, size_t size)
    {
        text.resize(size, '\0');
        return text;
    }

    void TitleTests()
    {
        const std::string title = "Stars and Stripes 12/24/2026 10:35:30 PM";
        const std::string start = "version [1] =\r\n2016\r\nbinarySave [1] =\r\n";
        const std::string binary = start + "true\r\n" + Record(2, Padded("misn02b.bzn", 16)) +
                                   Record(4, Padded("", 4)) + Record(1, Padded("", 1)) + Record(4, Padded("", 4)) +
                                   Record(0, Padded(title, 256));
        CHECK(SaveTitle(binary + "rest") == title);
        for (size_t size = 0; size < binary.size(); ++size)
            CHECK(SaveTitle(binary.substr(0, size)).empty());

        std::string wrong = binary;
        wrong[start.size() + 6] = 3;
        CHECK(SaveTitle(wrong).empty());

        const std::string text = start + "false\r\nmsn_filename = misn02b.bzn\r\nsaveGameDesc = ";
        CHECK(SaveTitle(text + "4F6b20310000000000\r\n") == "Ok 1");
        CHECK(SaveTitle(text + "4F6").compare("O") == 0);
        CHECK(SaveTitle(text).empty());

        const std::string tabbed = start + "true\r\n" + Record(2, Padded("", 16)) + Record(4, Padded("", 4)) +
                                   Record(1, Padded("", 1)) + Record(4, Padded("", 4)) +
                                   Record(0, Padded("a\tb  ", 256));
        CHECK(SaveTitle(tabbed) == "a b");
        CHECK(SaveTitle("").empty());
        CHECK(SaveTitle("PK\x03\x04").empty());
    }
}

int main()
{
    NameTests();
    ListTests();
    DeleteTests();
    TitleTests();
    return OpenShimTest::ExitCode();
}
