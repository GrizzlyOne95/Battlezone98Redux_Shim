// path_spawn_load_init.cpp -- PathSpawn starts clean after a savegame load (#1738).
//
// Stock defect: the save loader recreates a mission's PathSpawn process with a
// load constructor that sets only the vtable and the AiProcess base fields.
// PathSpawn's own state (+0x18), its 100 items (+0x1C) and the item count
// (+0x114C) are neither set there nor stored in the save, so they keep whatever
// the heap block held before. PathSpawn::Execute then loops up to the leftover
// count with no check against the 100 slots, and the game crashes in the first
// mission tick (exe+0x19C692) or corrupts the heap.
//
// Mechanism (GOG Redux 2.2.301, row PathSpawnLoadConstructor in
// scripts/patches.json): an inline detour on the load constructor calls stock,
// then zeroes those three fields. Entry contract, from the guarded bytes:
//   +0x00  55           push ebp
//   +0x01  8B EC        mov ebp,esp
//   +0x03  51           push ecx            ; ecx = this, no stack arguments
//   +0x04  89 4D FC     mov [ebp-4],ecx
//   +0x07  8B 4D FC     mov ecx,[ebp-4]     ; resume here
//   +0x0A  E8 rel32     call AiProcess base constructor
//   ...    returns this in eax
// The first 7 bytes are stolen: whole instructions, nothing relative, and
// nothing jumps into them. The normal constructor is not used instead, because
// it would register the process a second time.
//
// Only memory that stock leaves random changes, so it is always on, network
// games included.

#include "path_spawn_load_init_install.h"

#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "path_spawn_load_init.h"
#include "shim_log.h"

#include <Windows.h>
#include <atomic>
#include <cstdint>

namespace BZROpenShim
{
    namespace PathSpawnLoad
    {
        namespace
        {
            constexpr const char* kComponent = "SAVELOAD";
            constexpr uint8_t kPrologue[] = { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC };

            using FnLoadConstructor = void*(__thiscall*)(void* self);

            std::atomic<bool> g_Done{ false };
            InlineDetour32 g_Detour = {};
            FnLoadConstructor g_Original = nullptr;
            volatile long g_LogBudget = 8;

            void* __fastcall LoadConstructorHook(void* self, void*)
            {
                void* const object = g_Original(self);
                const Leftover old = ResetDerivedState(object);
                if (old.IsJunk() && InterlockedDecrement(&g_LogBudget) >= 0)
                    LogShimA(LogLevel::Info, kComponent,
                             "Reset uninitialised PathSpawn object=%p state=0x%08X count=%d itemBytes=%u",
                             object, old.state, old.count, old.itemBytes);
                return object;
            }
        }

        void InstallPathSpawnLoadInitIfPossible()
        {
            if (g_Done.exchange(true))
                return;

            uint32_t site = 0;
            const HookEngine::EngineRow rows[] = {
                { "PathSpawnLoadConstructor", &site },
            };
            if (!HookEngine::BindEngineRows("PathSpawn load init", rows) ||
                !InstallInlineDetour32(g_Detour, site, reinterpret_cast<void*>(&LoadConstructorHook),
                                       sizeof(kPrologue), kPrologue, sizeof(kPrologue),
                                       PublishTrampolineSlot(g_Original)))
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "PathSpawn load init not installed; loaded PathSpawns keep stock's uninitialised state");
                return;
            }
            LogShimA(LogLevel::Info, kComponent, "PathSpawn load init installed: site=0x%08X", site);
        }
    }
}
