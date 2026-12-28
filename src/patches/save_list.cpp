// save_list.cpp
// BZR Open Shim - longer Load and Save lists (Docs/SAVE_LIST.md).
//
// The stock Load and Save screens show ten slots, game1.sav to game10.sav, and
// nothing in the game deletes a save. Here the ten stock row buttons become a
// window over a longer list:
//
//   Load  the ten slots in their stock places, then every other .sav in the
//         save folder. Each filled row, and the AutoSave and QuickSave rows
//         (autosave_restart.cpp), gets a Delete button: the first click asks,
//         the second deletes.
//   Save  slots 1 to 100. Clicks, the Yes/No box and the overwrite question
//         stay stock; only the slot number the stock code passes on is moved
//         by the scroll position.
//
// Which file names Delete may touch is decided in save_list_policy.h.
//
// Idea and first version: OpenShim Extended by Psycho37089 (d54fb0aa5,
// ead15e43f, ada0779a8, e1b79f22f, 3da09a3dd).
//
// Engine (GOG 2.2.301, rows in scripts/patches.json):
//   cUI_Load (shell id 0x12, 0x16C bytes): the ten row buttons at +0x144.
//   cUI_Save (shell id 0x11, 0x2F8 bytes): Middle_Overlay +0x144, overwrite
//     question +0x14C, row buttons +0x150..+0x174, Yes button +0x178, picked
//     row +0x2F4. Yes saves at once when the picked row's text equals the
//     localized "empty" word and asks first otherwise, so a row must never
//     read "empty" while its file exists.
//   The save, load and delete helpers all refuse a slot above 10 with
//     cmp dword [ebp+8], 0Ah; that immediate is raised to kMaxSlots.

#include <Windows.h>

#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "openshim_l10n_text.h"
#include "patcher.h"
#include "save_list_policy.h"
#include "shell_screens.h"

// After our headers: these define `small`, a member name in bzr_string.h.
#include <objbase.h>
#include <shellapi.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

using BZROpenShim::L10n::ShimText;

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            namespace Shell = ShellScreens;
            namespace Policy = SaveListPolicy;

            constexpr uint32_t kSaveScreenId = 0x11;
            constexpr uint32_t kLoadScreenId = 0x12;
            constexpr size_t kMiddleOffset = 0x144;     // cUI_Save
            constexpr size_t kQuestionOffset = 0x14C;   // cUI_Save
            constexpr size_t kSaveRowsOffset = 0x150;   // cUI_Save
            constexpr size_t kYesButtonOffset = 0x178;  // cUI_Save
            constexpr size_t kLoadRowsOffset = 0x144;   // cUI_Load
            constexpr size_t kLayoutParentOffset = 0x13C;

            constexpr int kRows = Policy::kRows;
            constexpr int kPinnedRows = 2;  // AutoSave and QuickSave, below the ten
            constexpr int kDeleteRows = kRows + kPinnedRows;
            static_assert(Policy::kMaxSlots <= 127, "the engine compares with a signed byte");

            // 1440x1080 design space. Stock rows end at x 1235; Load rows start
            // at y 180 + 68 * row, 58 high; the Save rows start at y 400.
            constexpr float kDeleteX = 1250.0f;
            constexpr float kDeleteW = 160.0f;
            constexpr float kLoadRowY = 180.0f;
            constexpr float kLoadRowStep = 68.0f;
            constexpr float kLoadRowH = 58.0f;
            constexpr float kLoadArrowsY = 114.0f;
            constexpr float kSaveArrowsY = 340.0f;
            constexpr float kFilledTextScale = 0.75f;  // what the stock screens give a filled row
            constexpr float kEmptyTextScale = 1.0f;    // and what an empty one keeps
            const Shell::ButtonSkin kSkin{ "MultiplayerModeButton_off.png", "MultiplayerModeButton_over.png",
                                           "MultiplayerModeButton_on.png" };

            using FnSaveSlot = int(__cdecl*)(int slot, const char* title);
            using FnDeleteSlot = int(__cdecl*)(int slot);
            using FnLoadSlot = void(__thiscall*)(void* screen, int row);
            using FnSetEnabled = void(__thiscall*)(void* button, uint8_t enabled);
            using FnLocalize = const char*(__cdecl*)(const char* section, const char* key);

            uint32_t g_FolderAddr = 0;
            uint32_t g_SaveSlotAddr = 0;
            uint32_t g_DeleteSlotAddr = 0;
            uint32_t g_LoadSlotAddr = 0;
            uint32_t g_SetEnabledAddr = 0;
            uint32_t g_LocalizeAddr = 0;
            bool g_Installed = false;
            bool g_GaveUp = false;

            // One list row. `name` is empty for a slot with no save.
            struct Entry
            {
                std::wstring name;
                std::string label;
            };

            struct LoadState
            {
                void* screen = nullptr;
                void* rows[kRows] = {};
                void* deletes[kDeleteRows] = {};
                void* range = nullptr;
                std::vector<Entry> entries;
                bool pinned = false;  // AutoSave and QuickSave live in this same folder
                int scroll = 0;
                Policy::DeleteArm arm;
                std::wstring failed;  // the save the last Delete could not remove
            };
            LoadState g_Load;

            struct SaveState
            {
                void* screen = nullptr;
                void* rows[kRows] = {};
                void* range = nullptr;
                int scroll = 0;
            };
            SaveState g_Save;

            template <typename T>
            T& Field(void* base, size_t offset)
            {
                return *reinterpret_cast<T*>(static_cast<uint8_t*>(base) + offset);
            }

            // ---- files ----------------------------------------------------

            // The folder the engine saves to and loads from, or empty.
            std::wstring SaveFolder()
            {
                const char* const raw = reinterpret_cast<const char*>(static_cast<uintptr_t>(g_FolderAddr));
                const int length = static_cast<int>(strnlen(raw, MAX_PATH));
                wchar_t wide[MAX_PATH] = {};
                const int count = length < MAX_PATH ? MultiByteToWideChar(CP_ACP, 0, raw, length, wide, MAX_PATH) : 0;
                const std::wstring folder(wide, static_cast<size_t>(count > 0 ? count : 0));
                return Policy::IsSaveFolder(folder) ? folder : std::wstring();
            }

            // Only a plain "not found" counts as gone: any other error may
            // hide a file that is still there.
            bool FileGone(const std::wstring& path)
            {
                if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES)
                    return false;
                const DWORD error = GetLastError();
                return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
            }

            // A regular file of exactly this name in `folder`: no folder, no
            // link or junction, and not another file reached by its 8.3 name.
            bool IsPlainFile(const std::wstring& folder, const std::wstring& name)
            {
                WIN32_FIND_DATAW data = {};
                const HANDLE find = FindFirstFileW((folder + L"\\" + name).c_str(), &data);
                if (find == INVALID_HANDLE_VALUE)
                    return false;
                FindClose(find);
                return (data.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == 0 &&
                       Policy::SameName(data.cFileName, name);
            }

            // Runs apart from the game thread: the shell needs its own COM
            // setup and may pump messages.
            DWORD WINAPI RecycleThread(void* param)
            {
                const std::unique_ptr<std::wstring> from(static_cast<std::wstring*>(param));
                const HMODULE shell = LoadLibraryExW(L"shell32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
                const auto operation = shell ? reinterpret_cast<decltype(&SHFileOperationW)>(
                                                   GetProcAddress(shell, "SHFileOperationW"))
                                             : nullptr;
                if (!operation)
                    return 0;
                const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                SHFILEOPSTRUCTW op = {};
                op.wFunc = FO_DELETE;
                op.pFrom = from->c_str();
                op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI |
                            FOF_NO_CONNECTED_ELEMENTS;
                operation(&op);
                if (SUCCEEDED(com))
                    CoUninitialize();
                return 0;
            }

            // A delete that outlived its wait. Until it ends it could still take
            // whatever is at its path, so no save may be written to that name
            // (SaveDeletePending) and no other delete starts.
            HANDLE g_Recycling = nullptr;
            std::wstring g_RecyclingName;

            bool RecycleRunning(DWORD waitMs)
            {
                if (!g_Recycling)
                    return false;
                if (WaitForSingleObject(g_Recycling, waitMs) == WAIT_TIMEOUT)
                    return true;
                CloseHandle(g_Recycling);
                g_Recycling = nullptr;
                return false;
            }

            // Moves one file to the Recycle Bin; true once it is gone from the
            // folder. The thread's own result is not trusted, only the disk.
            bool Recycle(const std::wstring& folder, const std::wstring& name)
            {
                const std::wstring path = folder + L"\\" + name;
                if (path.size() >= MAX_PATH || RecycleRunning(0) || !IsPlainFile(folder, name))
                    return false;
                auto from = std::make_unique<std::wstring>(path);
                from->push_back(L'\0');  // the list of files ends with a second NUL
                g_RecyclingName = name;
                g_Recycling = CreateThread(nullptr, 0, &RecycleThread, from.get(), 0, nullptr);
                if (!g_Recycling)
                    return false;
                (void)from.release();  // the thread frees it
                if (RecycleRunning(5000))
                    Log(L"[SAVELIST] the Recycle Bin is slow; %ls is still being deleted\n", name.c_str());
                return FileGone(path);
            }

            bool DeleteSave(const std::wstring& name)
            {
                const std::wstring folder = SaveFolder();
                if (folder.empty() || !Policy::IsDeletableSaveName(name) || !Recycle(folder, name))
                {
                    Log(L"[SAVELIST] could not delete %ls\n", name.c_str());
                    return false;
                }
                Log(L"[SAVELIST] deleted %ls\n", name.c_str());
                for (const std::wstring& side : Policy::SideFiles(name))
                    if (!FileGone(folder + L"\\" + side))
                        Log(L"[SAVELIST] %ls %ls\n", Recycle(folder, side) ? L"deleted" : L"could not delete",
                            side.c_str());
                return true;
            }

            // The word stock shows for a slot without a save.
            const char* EmptyText()
            {
                return reinterpret_cast<FnLocalize>(static_cast<uintptr_t>(g_LocalizeAddr))("multi_error", "empty");
            }

            std::string LabelFor(const std::wstring& folder, const std::wstring& name)
            {
                const std::wstring path = folder + L"\\" + name;
                char file[MAX_PATH * 2] = {};
                WideCharToMultiByte(CP_ACP, 0, name.c_str(), -1, file, sizeof(file) - 1, nullptr, nullptr);

                std::string head(1024, '\0');
                std::ifstream input(std::filesystem::path(path), std::ios::binary);
                input.read(&head[0], static_cast<std::streamsize>(head.size()));
                head.resize(static_cast<size_t>(input.gcount()));
                const std::string title = Policy::SaveTitle(head);
                const char* const empty = EmptyText();
                if (!title.empty() && (!empty || _stricmp(title.c_str(), empty) != 0))
                    return Policy::GameSlot(name) ? title : std::string(file) + " - " + title;

                std::string label = file;
                WIN32_FILE_ATTRIBUTE_DATA data = {};
                SYSTEMTIME utc = {};
                SYSTEMTIME local = {};
                if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data) &&
                    FileTimeToSystemTime(&data.ftLastWriteTime, &utc) &&
                    SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local))
                {
                    char when[48] = {};
                    _snprintf_s(when, _TRUNCATE, " - %04u-%02u-%02u %02u:%02u", local.wYear, local.wMonth,
                                local.wDay, local.wHour, local.wMinute);
                    label += when;
                }
                return label;
            }

            // ---- widgets --------------------------------------------------

            void SetRow(void* row, const std::string& label)
            {
                const char* const empty = EmptyText();
                g_BzrFn_SetButtonLabel(row, !label.empty() ? label.c_str() : empty ? empty : "");
                g_BzrFn_SetButtonTextScale(row, label.empty() ? kEmptyTextScale : kFilledTextScale);
            }

            void SetEnabled(void* button, bool enabled)
            {
                reinterpret_cast<FnSetEnabled>(static_cast<uintptr_t>(g_SetEnabledAddr))(button, enabled ? 1 : 0);
            }

            void* AddArrows(void* parent, float y, void(__cdecl* up)(), void(__cdecl* down)())
            {
                void* const range = Shell::AddLabel(parent, parent, "OpenShimSaveList_Range",
                                                    { 1060.0f, y, 180.0f, 48.0f }, "");
                Shell::AddButton(parent, parent, "OpenShimSaveList_Up", { 1250.0f, y, 72.0f, 48.0f }, "^", kSkin,
                                 1.0f, 0.0f, up);
                Shell::AddButton(parent, parent, "OpenShimSaveList_Down", { 1330.0f, y, 72.0f, 48.0f }, "v", kSkin,
                                 1.0f, 0.0f, down);
                return range;
            }

            void SetRange(void* label, int scroll, int total)
            {
                if (!label)
                    return;
                char text[48] = {};
                _snprintf_s(text, _TRUNCATE, "%d-%d / %d", scroll + 1, scroll + kRows, total);
                Shell::SetLabelText(label, text);
            }

            // ---- Load screen ----------------------------------------------

            // AutoSave and QuickSave go by the game folder, the engine by its
            // start folder. If those ever differ, their rows get no Delete.
            bool PinnedFile(int index, std::wstring& name)
            {
                return g_Load.pinned && PinnedLoadRowFile(index, g_Load.screen, name);
            }

            // The save shown on a row; rows 10 and 11 are AutoSave and QuickSave.
            bool RowFile(int row, std::wstring& name)
            {
                if (row >= kRows)
                    return PinnedFile(row - kRows, name);
                const size_t index = static_cast<size_t>(g_Load.scroll + row);
                if (index >= g_Load.entries.size())
                    return false;
                name = g_Load.entries[index].name;
                return !name.empty();
            }

            void RefreshLoadRows()
            {
                const int total = static_cast<int>(g_Load.entries.size());
                g_Load.scroll = Policy::ClampScroll(g_Load.scroll, total);
                for (int row = 0; row < kDeleteRows; ++row)
                {
                    std::wstring name;
                    const bool filled = RowFile(row, name);
                    if (row < kRows)
                    {
                        const size_t index = static_cast<size_t>(g_Load.scroll + row);
                        SetRow(g_Load.rows[row], filled ? g_Load.entries[index].label : std::string());
                        SetEnabled(g_Load.rows[row], filled && Policy::IsLoadableSaveName(name));
                    }
                    void* const button = g_Load.deletes[row];
                    if (!button)
                        continue;
                    const char* text = "";
                    if (filled && Policy::SameName(name, g_Load.failed))
                        text = ShimText("openshim_ui:save_list_failed", "FAILED");
                    else if (filled && Policy::SameName(name, g_Load.arm.name))
                        text = ShimText("openshim_ui:save_list_confirm", "CONFIRM?");
                    else if (filled)
                        text = ShimText("openshim_ui:save_list_delete", "DELETE");
                    g_BzrFn_SetButtonLabel(button, text);
                    SetEnabled(button, filled);
                    g_BzrFn_UiSetActive(button, filled ? 1 : 0);
                }
                SetRange(g_Load.range, g_Load.scroll, total);
            }

            void ReadSaves()
            {
                g_Load.arm = Policy::DeleteArm();
                g_Load.entries.clear();
                const std::wstring folder = SaveFolder();
                std::vector<std::wstring> files;
                WIN32_FIND_DATAW data = {};
                const HANDLE find = folder.empty() ? INVALID_HANDLE_VALUE
                                                   : FindFirstFileW((folder + L"\\*.sav").c_str(), &data);
                if (find != INVALID_HANDLE_VALUE)
                {
                    do
                    {
                        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
                            files.push_back(data.cFileName);
                    } while (FindNextFileW(find, &data));
                    FindClose(find);
                }

                for (int slot = 1; slot <= kRows; ++slot)
                {
                    Entry entry;
                    for (const std::wstring& file : files)
                        if (Policy::GameSlot(file) == slot)
                            entry = { file, LabelFor(folder, file) };
                    g_Load.entries.push_back(entry);
                }
                std::vector<std::wstring> pinned;
                for (int i = 0; i < kPinnedRows; ++i)
                {
                    std::wstring name;
                    if (PinnedFile(i, name))
                        pinned.push_back(name);
                }
                for (const std::wstring& file : Policy::ExtraSaves(files, pinned))
                    g_Load.entries.push_back({ file, LabelFor(folder, file) });
            }

            void LoadRow(int row)
            {
                std::wstring name;
                if (!RowFile(row, name) || !Policy::IsLoadableSaveName(name))
                    return;
                const std::wstring folder = SaveFolder();
                if (folder.empty() || FileGone(folder + L"\\" + name))
                {
                    ReadSaves();
                    RefreshLoadRows();
                    return;
                }
                g_Load.arm = Policy::DeleteArm();
                Log(L"[SAVELIST] load %ls\n", name.c_str());
                if (const int slot = Policy::GameSlot(name))
                {
                    reinterpret_cast<FnLoadSlot>(static_cast<uintptr_t>(g_LoadSlotAddr))(g_Load.screen, slot - 1);
                    return;
                }
                std::string path = reinterpret_cast<const char*>(static_cast<uintptr_t>(g_FolderAddr));
                path += '\\';
                for (const wchar_t ch : name)
                    path += static_cast<char>(ch);  // ASCII, IsLoadableSaveName
                LoadSaveFileFromLoadScreen(g_Load.screen, path.c_str(), "Save list");
            }

            void DeleteRow(int row)
            {
                std::wstring name;
                if (!RowFile(row, name))
                    return;
                g_Load.failed.clear();
                if (Policy::ConfirmDelete(g_Load.arm, name, GetTickCount64()))
                {
                    if (!DeleteSave(name))
                        g_Load.failed = name;
                    else if (row >= kRows)
                        RefreshPinnedLoadRow(row - kRows);
                    ReadSaves();
                }
                RefreshLoadRows();
            }

            void ScrollLoad(int delta)
            {
                g_Load.arm = Policy::DeleteArm();
                g_Load.failed.clear();
                g_Load.scroll += delta;
                RefreshLoadRows();
            }

            template <int Row>
            void __cdecl OnLoadRow()
            {
                LoadRow(Row);
            }

            template <int Row>
            void __cdecl OnDeleteRow()
            {
                DeleteRow(Row);
            }

            void __cdecl OnLoadUp()
            {
                ScrollLoad(-Policy::kScrollStep);
            }

            void __cdecl OnLoadDown()
            {
                ScrollLoad(Policy::kScrollStep);
            }

            using ClickFn = void(__cdecl*)();
            const ClickFn kLoadClicks[kRows] = { &OnLoadRow<0>, &OnLoadRow<1>, &OnLoadRow<2>, &OnLoadRow<3>,
                                                 &OnLoadRow<4>, &OnLoadRow<5>, &OnLoadRow<6>, &OnLoadRow<7>,
                                                 &OnLoadRow<8>, &OnLoadRow<9> };
            const ClickFn kDeleteClicks[kDeleteRows] = {
                &OnDeleteRow<0>, &OnDeleteRow<1>, &OnDeleteRow<2>, &OnDeleteRow<3>,
                &OnDeleteRow<4>, &OnDeleteRow<5>, &OnDeleteRow<6>, &OnDeleteRow<7>,
                &OnDeleteRow<8>, &OnDeleteRow<9>, &OnDeleteRow<10>, &OnDeleteRow<11> };

            // False leaves the screen stock.
            bool TakeRows(void* screen, const char* rtti, size_t offset, void* (&rows)[kRows])
            {
                bool enabled = true;
                TryGetUserConfigBool("Features", "SaveList", enabled);
                if (!enabled || !IsSinglePlayerSession())
                    return false;
                if (!VtableTypeNameMatches(Field<uint32_t>(screen, 0), rtti) || SaveFolder().empty())
                {
                    Log(L"[SAVELIST] unexpected screen or save folder; %hs stays stock\n", rtti);
                    return false;
                }
                for (int row = 0; row < kRows; ++row)
                {
                    rows[row] = Field<void*>(screen, offset + static_cast<size_t>(row) * sizeof(void*));
                    if (!rows[row])
                        return false;
                }
                return true;
            }

            void OnLoadScreenBuilt(void* screen)
            {
                g_Load = LoadState();
                void* rows[kRows] = {};
                if (!TakeRows(screen, ".?AVcUI_Load@@", kLoadRowsOffset, rows))
                    return;
                // Every row button was built with Middle_Overlay as its parent.
                void* const middle = Field<void*>(rows[0], kLayoutParentOffset);
                if (!middle)
                    return;
                g_Load.screen = screen;
                std::error_code error;
                g_Load.pinned = std::filesystem::equivalent(SaveFolder(), GetMainModuleDirectory() / L"Save", error);
                for (int row = 0; row < kRows; ++row)
                {
                    g_Load.rows[row] = rows[row];
                    g_BzrFn_SetOnClick(rows[row], reinterpret_cast<void*>(kLoadClicks[row]));
                }
                for (int row = 0; row < kDeleteRows; ++row)
                {
                    char name[40] = {};
                    _snprintf_s(name, _TRUNCATE, "OpenShimSaveList_Delete%d", row);
                    g_Load.deletes[row] = Shell::AddButton(
                        middle, middle, name,
                        { kDeleteX, kLoadRowY + kLoadRowStep * static_cast<float>(row), kDeleteW, kLoadRowH }, "",
                        kSkin, kFilledTextScale, 0.0f, kDeleteClicks[row]);
                }
                ReadSaves();
                if (g_Load.entries.size() > static_cast<size_t>(kRows))
                    g_Load.range = AddArrows(middle, kLoadArrowsY, &OnLoadUp, &OnLoadDown);
                RefreshLoadRows();
                Log(L"[SAVELIST] load screen: %u rows\n", static_cast<unsigned>(g_Load.entries.size()));
            }

            // ---- Save screen ----------------------------------------------

            void ScrollSave(int delta)
            {
                // The Yes/No box and the overwrite question act on the picked
                // row, so the rows must not move under them.
                if (Field<void*>(g_Save.screen, kYesButtonOffset) || Field<void*>(g_Save.screen, kQuestionOffset))
                    return;
                const std::wstring folder = SaveFolder();
                if (folder.empty())
                    return;
                g_Save.scroll = Policy::ClampScroll(g_Save.scroll + delta, Policy::kMaxSlots);
                for (int row = 0; row < kRows; ++row)
                {
                    const std::wstring name = Policy::SlotName(Policy::SlotForRow(row + 1, g_Save.scroll));
                    SetRow(g_Save.rows[row],
                           FileGone(folder + L"\\" + name) ? std::string() : LabelFor(folder, name));
                }
                SetRange(g_Save.range, g_Save.scroll, Policy::kMaxSlots);
            }

            void __cdecl OnSaveUp()
            {
                ScrollSave(-Policy::kScrollStep);
            }

            void __cdecl OnSaveDown()
            {
                ScrollSave(Policy::kScrollStep);
            }

            void OnSaveScreenBuilt(void* screen)
            {
                g_Save = SaveState();  // scroll 0: the stock slot numbers pass unchanged
                void* rows[kRows] = {};
                if (!TakeRows(screen, ".?AVcUI_Save@@", kSaveRowsOffset, rows))
                    return;
                void* const middle = Field<void*>(screen, kMiddleOffset);
                if (!middle)
                    return;
                g_Save.screen = screen;
                std::memcpy(g_Save.rows, rows, sizeof(rows));
                g_Save.range = AddArrows(middle, kSaveArrowsY, &OnSaveUp, &OnSaveDown);
                SetRange(g_Save.range, 0, Policy::kMaxSlots);
            }

            // The three calls cUI_Save makes with "picked row + 1" as the slot.
            // cdecl, like the helpers they replace. 0 is the helpers' own
            // "failed" result.
            int __cdecl SaveSlotFromRow(int rowSlot, const char* title)
            {
                const int slot = Policy::SlotForRow(rowSlot, g_Save.scroll);
                Log(L"[SAVELIST] save to slot %d\n", slot);
                if (slot && Policy::SameName(g_RecyclingName, Policy::SlotName(slot)) && RecycleRunning(30000))
                    return 0;
                return slot ? reinterpret_cast<FnSaveSlot>(static_cast<uintptr_t>(g_SaveSlotAddr))(slot, title) : 0;
            }

            int __cdecl DeleteSlotFromRow(int rowSlot)
            {
                const int slot = Policy::SlotForRow(rowSlot, g_Save.scroll);
                return slot ? reinterpret_cast<FnDeleteSlot>(static_cast<uintptr_t>(g_DeleteSlotAddr))(slot) : 0;
            }
        }

        bool SaveDeletePending(const std::filesystem::path& savePath)
        {
            return RecycleRunning(0) && Policy::SameName(g_RecyclingName, savePath.filename().wstring());
        }

        void InstallSaveListIfPossible()
        {
            if (g_Installed || g_GaveUp)
                return;
            if (EnvFlagEnabled("OPENSHIM_DISABLE_SAVE_LIST"))
            {
                g_GaveUp = true;
                Log(L"[SAVELIST] disabled by OPENSHIM_DISABLE_SAVE_LIST\n");
                return;
            }
            // Shared UI bindings resolve later on some launches.
            if (!g_BzrFn_ButtonCtor || !g_BzrFn_LabelCtor || !g_BzrFn_AddChild || !g_BzrFn_UiSetActive ||
                !g_BzrFn_SetOnClick || !g_BzrFn_SetOnHover || !g_BzrFn_SetButtonLabel || !g_BzrFn_SetButtonTextScale)
                return;

            g_GaveUp = true;  // every early return below is final
            uint32_t saveLimit = 0, loadLimit = 0, deleteLimit = 0;
            uint32_t saveCall = 0, failedCall = 0, overwriteCall = 0;
            const HookEngine::EngineRow rows[] = {
                { "SaveFolderPath", &g_FolderAddr },
                { "SaveSlotGame", &g_SaveSlotAddr },
                { "SaveSlotDelete", &g_DeleteSlotAddr },
                { "SaveSlotGameLimit", &saveLimit },
                { "SaveSlotLoadLimit", &loadLimit },
                { "SaveSlotDeleteLimit", &deleteLimit },
                { "LoadScreenLoadSlot", &g_LoadSlotAddr },
                { "SaveScreenSaveCall", &saveCall },
                { "SaveScreenFailedDeleteCall", &failedCall },
                { "SaveScreenOverwriteDeleteCall", &overwriteCall },
                { "UiButtonSetEnabled", &g_SetEnabledAddr },
                { "UiLocalize", &g_LocalizeAddr },
            };
            if (!HookEngine::BindEngineRows("Save list", rows) || !Shell::IsAvailable())
                return;

            // The Load side first: without it a save past slot 10 could not be
            // loaded again, so the Save side is only put on top of it. A raised
            // limit alone changes nothing, as stock only passes 1 to 10.
            const uint8_t limit = static_cast<uint8_t>(Policy::kMaxSlots);
            if (!WritePatchBytes(loadLimit + 3, &limit, 1) ||
                !Shell::ObserveStockScreen(kLoadScreenId, &OnLoadScreenBuilt))
            {
                Log(L"[SAVELIST] not installed\n");
                return;
            }
            g_Installed = true;
            // Until the observer runs the scroll stays 0, where the redirected
            // calls do what stock did, so a partial install is harmless.
            const bool save =
                WritePatchBytes(saveLimit + 3, &limit, 1) && WritePatchBytes(deleteLimit + 3, &limit, 1) &&
                RedirectCallTarget(saveCall, g_SaveSlotAddr, reinterpret_cast<uintptr_t>(&SaveSlotFromRow)) &&
                RedirectCallTarget(failedCall, g_DeleteSlotAddr, reinterpret_cast<uintptr_t>(&DeleteSlotFromRow)) &&
                RedirectCallTarget(overwriteCall, g_DeleteSlotAddr, reinterpret_cast<uintptr_t>(&DeleteSlotFromRow)) &&
                Shell::ObserveStockScreen(kSaveScreenId, &OnSaveScreenBuilt);
            Log(L"[SAVELIST] installed: Load list%hs\n", save ? " and Save slots" : " only");
        }
    }
}
