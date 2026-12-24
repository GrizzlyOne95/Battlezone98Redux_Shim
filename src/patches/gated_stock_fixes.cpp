// gated_stock_fixes.cpp
// BZR Open Shim - fixes for confirmed stock defects that change the simulation,
// so every machine in a network game must agree on them. Each is a small byte
// edit that is written in and taken out as the session changes.
//
//   Launch spread (#1828), always on: the Dispenser and Radar Launcher add the
//     x part of the random offset to y and z too. Single player, and network
//     games where every peer runs the same OpenShim with the gates lifted.
//   [Fixes] AiMapCellSpots (#1834, #1837, #1838), off by default: the AI map
//     search returns the cell it found, not the one it started from; cell
//     centres use the 80 m cell; clearing a claim clears the unit's own bit.
//   [Fixes] AiSkipUnbuildableItems (#1839), off by default: an AI build plan
//     moves on when the only thing missing in a level cannot be built.
// The options run in single player; co-op follows the host.
//
// Sites were read on exact GOG Redux 2.2.301.
#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "coop_gameplay_gate.h"
#include "hook_engine.h"
#include "os_version_handshake.h"
#include "patcher.h"
#include "stock_bug_fix_policy.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            constexpr size_t kMaxEdit = StockBugFix::kPlanBlockSize;

            struct Edit
            {
                const char* row; // engine_addresses row of the first byte
                uint8_t size;
                uint8_t stock[kMaxEdit];
                uint8_t patched[kMaxEdit];
                uint32_t address;
                const char* operandRow = nullptr; // data row whose address the last 4 bytes become
            };

            enum class State
            {
                Unbound,
                Stock,
                Patched,
                Failed,
            };

            // cvtss2sd xmm0,[x] for the y and z sums -> [y], [z].
            Edit g_SpreadEdits[] = {
                { "DispenserSpreadY", 5, { 0xF3, 0x0F, 0x5A, 0x45, 0xD4 }, { 0xF3, 0x0F, 0x5A, 0x45, 0xD8 }, 0 },
                { "DispenserSpreadZ", 5, { 0xF3, 0x0F, 0x5A, 0x45, 0xD4 }, { 0xF3, 0x0F, 0x5A, 0x45, 0xDC }, 0 },
                { "RadarLauncherSpreadY", 5, { 0xF3, 0x0F, 0x5A, 0x45, 0xC8 }, { 0xF3, 0x0F, 0x5A, 0x45, 0xCC }, 0 },
                { "RadarLauncherSpreadZ", 5, { 0xF3, 0x0F, 0x5A, 0x45, 0xC8 }, { 0xF3, 0x0F, 0x5A, 0x45, 0xD0 }, 0 },
            };

            Edit g_CellEdits[] = {
                // Result x and z: the loop's index -> the best index.
                { "AiCellSearchResultX", 3, { 0x8B, 0x45, 0xCC }, { 0x8B, 0x45, 0xC4 }, 0 },
                { "AiCellSearchResultZ", 3, { 0x8B, 0x55, 0xCC }, { 0x8B, 0x55, 0xC4 }, 0 },
                // Cell size 16.0 -> the engine's own 80.0.
                // movss xmm0,[operand]; the row checks the stock operand.
                { "AiCellCentreSizeA", 8, {}, {}, 0, "AiCellSize" },
                { "AiCellCentreSizeB", 8, {}, {}, 0, "AiCellSize" },
                // id << id -> 1 << id. The next instruction still loads ecx
                // from [ecx+0x20].
                { "AiCellClaimClear", 9, { 0x8B, 0x45, 0xEC, 0x8B, 0x4D, 0xEC, 0x8B, 0x50, 0x20 },
                  { 0xBA, 0x01, 0x00, 0x00, 0x00, 0x8B, 0x4D, 0xEC, 0x90 }, 0 },
            };

            // Filled from the bytes in memory: the block holds two relative
            // calls (StockBugFix::ReorderPlanBlock).
            Edit g_PlanEdits[] = {
                { "AiPlanMinimumsCheck", StockBugFix::kPlanBlockSize, {}, {}, 0 },
                { "AiPlanSatisfiedCheck", StockBugFix::kPlanBlockSize, {}, {}, 0 },
            };

            class EditGroup
            {
            public:
                template <size_t N>
                EditGroup(const wchar_t* name, Edit (&edits)[N])
                    : name_(name), edits_(edits), count_(N)
                {
                }

                void Refresh(bool want)
                {
                    if (state_ == State::Failed || (!want && state_ != State::Patched) ||
                        (want && state_ == State::Patched))
                        return;
                    if (state_ == State::Unbound && !Bind())
                    {
                        state_ = State::Failed;
                        Log(L"[STOCKGATE] %s: the code is not as expected; left stock\n", name_);
                        return;
                    }
                    if (!Write(want))
                    {
                        // Never leave half a group in place.
                        const bool restored = Write(false);
                        state_ = State::Failed;
                        Log(L"[STOCKGATE] %s: write failed; %s\n", name_,
                            restored ? L"left stock" : L"stock bytes could not be put back");
                        return;
                    }
                    state_ = want ? State::Patched : State::Stock;
                    Log(L"[STOCKGATE] %s %s\n", name_, want ? L"on" : L"off (stock)");
                }

            private:
                bool Bind()
                {
                    for (size_t i = 0; i < count_; ++i)
                    {
                        Edit& edit = edits_[i];
                        const HookEngine::EngineRow row[] = { { edit.row, &edit.address } };
                        if (!HookEngine::BindEngineRows("Gated stock fixes", row))
                            return false;
                        if (edit.size == StockBugFix::kPlanBlockSize)
                        {
                            StockBugFix::PlanBlock stock = {}, patched = {};
                            std::memcpy(stock.data(), reinterpret_cast<const void*>(static_cast<uintptr_t>(edit.address)),
                                        stock.size());
                            if (!StockBugFix::ReorderPlanBlock(stock, patched))
                                return false;
                            std::memcpy(edit.stock, stock.data(), stock.size());
                            std::memcpy(edit.patched, patched.data(), patched.size());
                        }
                        else if (edit.operandRow)
                        {
                            uint32_t operand = 0;
                            const HookEngine::EngineRow data[] = { { edit.operandRow, &operand } };
                            float cellSize = 0.0f;
                            if (!HookEngine::BindEngineRows("Gated stock fixes", data))
                                return false;
                            std::memcpy(&cellSize, reinterpret_cast<const void*>(static_cast<uintptr_t>(operand)),
                                        sizeof(cellSize));
                            if (cellSize != 80.0f)
                                return false;
                            std::memcpy(edit.stock, reinterpret_cast<const void*>(static_cast<uintptr_t>(edit.address)),
                                        edit.size);
                            std::memcpy(edit.patched, edit.stock, edit.size);
                            std::memcpy(edit.patched + edit.size - sizeof(operand), &operand, sizeof(operand));
                        }
                        else if (!ExpectedBytesMatchAt(edit.address, edit.stock, edit.size))
                        {
                            return false;
                        }
                    }
                    return true;
                }

                bool Write(bool patched)
                {
                    bool ok = true;
                    for (size_t i = 0; i < count_; ++i)
                    {
                        const Edit& edit = edits_[i];
                        ok = WritePatchBytes(edit.address, patched ? edit.patched : edit.stock, edit.size) && ok;
                    }
                    return ok;
                }

                const wchar_t* name_;
                Edit* edits_;
                size_t count_;
                State state_ = State::Unbound;
            };

            EditGroup g_Spread(L"Dispenser and Radar Launcher spread", g_SpreadEdits);
            EditGroup g_Cells(L"AiMapCellSpots", g_CellEdits);
            EditGroup g_Plans(L"AiSkipUnbuildableItems", g_PlanEdits);

            bool g_ConfigRead = false;
            bool g_CellsEnabled = false;
            bool g_PlansEnabled = false;
        }

        void ResetGatedStockFixes()
        {
            bool value = false;
            g_CellsEnabled = TryGetUserConfigBool("Fixes", "AiMapCellSpots", value) && value;
            value = false;
            g_PlansEnabled = TryGetUserConfigBool("Fixes", "AiSkipUnbuildableItems", value) && value;
            g_ConfigRead = true;
        }

        void RefreshGatedStockFixes()
        {
            if (!g_ConfigRead)
                ResetGatedStockFixes();
            g_Spread.Refresh(IsSinglePlayerSession() || OsVersionHandshake::MpGateLiftActive());
            g_Cells.Refresh(CoopGameplay::Sim(g_CellsEnabled, CoopGameplay::AiMapCellSpots));
            g_Plans.Refresh(CoopGameplay::Sim(g_PlansEnabled, CoopGameplay::AiSkipUnbuildableItems));
        }
    }
}
