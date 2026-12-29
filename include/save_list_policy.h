// save_list_policy.h
// BZR Open Shim - engine-independent rules for the longer Load and Save lists
// (src/patches/save_list.cpp, Docs/SAVE_LIST.md): which save a row shows, the
// scroll range, the two-click delete, and above all which file names Delete
// may touch. Tested in tests/save_list_policy_tests.cpp.
#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace BZROpenShim::SaveListPolicy
{
    // The ten row buttons of the stock Load and Save screens. The first ten
    // list entries are always the stock slots game1..game10, in place.
    inline constexpr int kRows = 10;
    // Highest slot the Save screen offers. The engine's own check is a signed
    // 8-bit immediate, so this must stay at or below 127.
    inline constexpr int kMaxSlots = 100;
    inline constexpr int kScrollStep = 5;

    // The second Delete click counts from kDeleteGapMs (so a double click only
    // arms) to kDeleteWindowMs after the first.
    inline constexpr unsigned long long kDeleteGapMs = 400;
    inline constexpr unsigned long long kDeleteWindowMs = 5000;

    // ---- names ------------------------------------------------------------

    inline wchar_t Fold(wchar_t ch)
    {
        return ch >= L'A' && ch <= L'Z' ? static_cast<wchar_t>(ch - L'A' + L'a') : ch;
    }

    inline std::wstring Fold(std::wstring name)
    {
        for (wchar_t& ch : name)
            ch = Fold(ch);
        return name;
    }

    inline bool SameName(const std::wstring& a, const std::wstring& b)
    {
        return Fold(a) == Fold(b);
    }

    inline bool HasSaveExtension(const std::wstring& name)
    {
        return name.size() > 4 && SameName(name.substr(name.size() - 4), L".sav");
    }

    inline std::wstring Stem(const std::wstring& saveName)
    {
        return HasSaveExtension(saveName) ? saveName.substr(0, saveName.size() - 4) : saveName;
    }

    inline std::wstring SlotName(int slot)
    {
        return L"game" + std::to_wstring(slot) + L".sav";
    }

    // The slot the engine writes this file for, or 0. The engine formats the
    // number with %d, so "game07.sav" is not slot 7.
    inline int GameSlot(const std::wstring& name)
    {
        if (!HasSaveExtension(name) || name.size() < 9 || name.size() > 11)
            return 0;
        int slot = 0;
        for (size_t i = 4; i < name.size() - 4; ++i)
        {
            if (name[i] < L'0' || name[i] > L'9')
                return 0;
            slot = slot * 10 + (name[i] - L'0');
        }
        return slot >= 1 && slot <= kMaxSlots && SameName(name, SlotName(slot)) ? slot : 0;
    }

    // The loader copies the file name into the 16-byte mission name buffer
    // without a bound, so a longer name must not be loaded. ASCII only: the
    // engine opens the file through the ANSI code page.
    inline bool IsLoadableSaveName(const std::wstring& name)
    {
        return HasSaveExtension(name) && name.size() <= 15 &&
               std::all_of(name.begin(), name.end(), [](wchar_t ch) { return ch >= 32 && ch < 127; });
    }

    // The engine's save folder: an absolute path ending in \save.
    inline bool IsSaveFolder(const std::wstring& folder)
    {
        const bool absolute = folder.size() > 7 && (folder[1] == L':' || folder.compare(0, 2, L"\\\\") == 0);
        return absolute && SameName(folder.substr(folder.size() - 5), L"\\save") &&
               folder.find_first_of(L"*?") == std::wstring::npos;
    }

    // True for a bare "<something>.sav" that can only mean a file directly in
    // the Save folder. Refuses separators, drive and stream colons, wildcards,
    // "..", control characters, stems ending in a dot or space (Windows drops
    // those at the end of a path part) and DOS device names.
    inline bool IsDeletableSaveName(const std::wstring& name)
    {
        if (!HasSaveExtension(name) || name.size() > 200)
            return false;
        for (const wchar_t ch : name)
            if (ch < 32 || std::wstring(L"\\/:*?\"<>|").find(ch) != std::wstring::npos)
                return false;
        if (name.find(L"..") != std::wstring::npos)
            return false;
        const std::wstring stem = Fold(Stem(name));
        if (stem.back() == L' ' || stem.back() == L'.')
            return false;
        // "con.sav" and "con.x.sav" both open the console.
        const std::wstring base = stem.substr(0, stem.find_first_of(L". "));
        for (const wchar_t* device : { L"con", L"prn", L"aux", L"nul", L"conin$", L"conout$" })
            if (base == device)
                return false;
        if (base.size() == 4 && (base.compare(0, 3, L"com") == 0 || base.compare(0, 3, L"lpt") == 0))
            return false;
        return true;
    }

    // The files that belong to one save and go with it: the objective texts,
    // the rally points and the AutoSave/QuickSave label. Stock DeleteSaveSlot
    // removes only the .sav. Empty when the save itself may not be deleted.
    inline std::vector<std::wstring> SideFiles(const std::wstring& saveName)
    {
        if (!IsDeletableSaveName(saveName))
            return {};
        return { saveName + L".openshim-objectives", saveName + L".openshim-rallies",
                 Stem(saveName) + L".label.txt" };
    }

    // ---- the list ---------------------------------------------------------

    // Names of the entries after the ten stock slots: further slots by number,
    // then every other .sav by name. `pinned` are the saves the AutoSave and
    // QuickSave buttons already show.
    inline std::vector<std::wstring> ExtraSaves(const std::vector<std::wstring>& files,
                                                const std::vector<std::wstring>& pinned)
    {
        std::vector<std::wstring> out;
        for (const std::wstring& file : files)
        {
            const int slot = GameSlot(file);
            if (!HasSaveExtension(file) || (slot >= 1 && slot <= kRows) ||
                std::any_of(pinned.begin(), pinned.end(),
                            [&](const std::wstring& name) { return SameName(name, file); }))
                continue;
            out.push_back(file);
        }
        std::sort(out.begin(), out.end(), [](const std::wstring& a, const std::wstring& b) {
            const int slotA = GameSlot(a);
            const int slotB = GameSlot(b);
            if (slotA != slotB)
                return slotA != 0 && (slotB == 0 || slotA < slotB);
            const std::wstring foldA = Fold(a);
            const std::wstring foldB = Fold(b);
            return foldA != foldB ? foldA < foldB : a < b;
        });
        return out;
    }

    inline int ClampScroll(int scroll, int total)
    {
        return (std::max)(0, (std::min)(scroll, total - kRows));
    }

    // The slot the Save screen's row button `rowSlot` (1..10, what the stock
    // code passes) stands for, or 0 when it stands for none. The caller must
    // then do nothing: falling back to rowSlot would overwrite another save.
    inline int SlotForRow(int rowSlot, int scroll)
    {
        if (rowSlot < 1 || rowSlot > kRows || scroll < 0 || scroll > kMaxSlots - kRows)
            return 0;
        return scroll + rowSlot;
    }

    // ---- delete confirmation ----------------------------------------------

    // Armed by file name, so whatever happens to the rows between the clicks,
    // the second click can only confirm the save the first one named.
    struct DeleteArm
    {
        std::wstring name;
        unsigned long long at = 0;
    };

    // True when this click confirms the delete of `name`; the arm is then
    // spent. Otherwise `name` is armed.
    inline bool ConfirmDelete(DeleteArm& arm, const std::wstring& name, unsigned long long now)
    {
        if (!name.empty() && !arm.name.empty() && SameName(arm.name, name) && now >= arm.at)
        {
            const unsigned long long elapsed = now - arm.at;
            if (elapsed < kDeleteGapMs)
                return false;
            if (elapsed <= kDeleteWindowMs)
            {
                arm = DeleteArm();
                return true;
            }
        }
        arm.name = name;
        arm.at = now;
        return false;
    }

    // ---- row text ---------------------------------------------------------

    namespace Detail
    {
        inline int HexDigit(char ch)
        {
            if (ch >= '0' && ch <= '9')
                return ch - '0';
            const char lower = static_cast<char>(ch | 0x20);
            return lower >= 'a' && lower <= 'f' ? lower - 'a' + 10 : -1;
        }

        inline std::string CleanTitle(const std::string& raw)
        {
            std::string out;
            const std::string text = raw.substr(0, raw.find('\0'));
            for (const char ch : text)
                out += static_cast<unsigned char>(ch) < 32 ? ' ' : ch;
            const size_t last = out.find_last_not_of(' ');
            out.resize(last == std::string::npos ? 0 : last + 1);
            return out.substr(0, 96);
        }
    }

    // The title the Save screen stored in a save ("<mission> <date> <time>"),
    // from the first bytes of the file; empty when it is not where SaveGame
    // writes it. The file starts as text up to "binarySave", then follows
    // either as text ("saveGameDesc = <hex>") or as records of a type byte, a
    // pad byte, a 16-bit size and the data: mission file name, sequence
    // number, missionSave, runType, title.
    inline std::string SaveTitle(const std::string& head)
    {
        if (head.compare(0, 7, "version") != 0)
            return {};
        const size_t flag = head.find("binarySave");
        const size_t value = flag == std::string::npos ? flag : head.find('\n', flag);
        const size_t body = value == std::string::npos ? value : head.find('\n', value + 1);
        if (body == std::string::npos)
            return {};
        if (head.compare(value + 1, 4, "true") != 0)
        {
            const std::string key = "\nsaveGameDesc = ";
            size_t at = head.find(key, body);
            if (at == std::string::npos)
                return {};
            std::string raw;
            for (at += key.size(); at + 1 < head.size(); at += 2)
            {
                const int high = Detail::HexDigit(head[at]);
                const int low = Detail::HexDigit(head[at + 1]);
                if (high < 0 || low < 0 || (high == 0 && low == 0))
                    break;
                raw += static_cast<char>(high * 16 + low);
            }
            return Detail::CleanTitle(raw);
        }
        struct Record
        {
            unsigned char type;
            size_t size;
        };
        size_t at = body + 1;
        for (const Record& record : { Record{ 2, 16 }, Record{ 4, 4 }, Record{ 1, 1 }, Record{ 4, 4 },
                                      Record{ 0, 256 } })
        {
            if (at + 4 + record.size > head.size())
                return {};
            const size_t size = static_cast<unsigned char>(head[at + 2]) +
                                256u * static_cast<unsigned char>(head[at + 3]);
            if (static_cast<unsigned char>(head[at]) != record.type || size != record.size)
                return {};
            at += 4 + size;
        }
        return Detail::CleanTitle(head.substr(at - 256));
    }
}
