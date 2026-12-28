#include "sprite_color_hook.h"
#include "contextual_hud.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "shim_log.h"
#include <Windows.h>
#include <atomic>

namespace BZROpenShim::SpriteColorHook
{
    namespace
    {
        using FnSpriteColor = uint32_t(__cdecl*)(uint32_t, uint32_t);

        SRWLOCK g_lock = SRWLOCK_INIT;
        std::atomic<bool> g_installed{false};
        std::atomic<uintptr_t> g_targetAddress{0};
        InlineDetour32 g_detour{};
        FnSpriteColor g_original = nullptr;
        thread_local uint32_t g_flameSubmitRgb = kNoFlameRgbOverride;

        uint32_t __cdecl HookDispatch(uint32_t mode, uint32_t palette)
        {
            const uint32_t stock = g_original(mode, palette);
            return ApplyTransforms(stock, g_flameSubmitRgb, ContextualHud::CurrentDrawOpacity());
        }
    }

    FlameRgbScope::FlameRgbScope(uint32_t rgb) noexcept
        : previous(g_flameSubmitRgb)
    {
        g_flameSubmitRgb = rgb;
    }

    FlameRgbScope::~FlameRgbScope() noexcept
    {
        g_flameSubmitRgb = previous;
    }

    bool EnsureInstalled(uintptr_t knownAddress)
    {
        if (g_installed.load(std::memory_order_acquire))
        {
            const uintptr_t active = g_targetAddress.load(std::memory_order_relaxed);
            return knownAddress == 0 || active == knownAddress;
        }

        AcquireSRWLockExclusive(&g_lock);
        if (g_installed.load(std::memory_order_acquire))
        {
            const uintptr_t active = g_targetAddress.load(std::memory_order_relaxed);
            ReleaseSRWLockExclusive(&g_lock);
            return knownAddress == 0 || active == knownAddress;
        }

        uintptr_t address = knownAddress;
        if (!address)
        {
            address = HookEngine::ResolveNamedAddress("EngineFlame::SpriteColour");
            // Pre-verify HudFadeColorSprite while the stock prologue is still
            // intact so ContextualHud::BindRows() can still bind if it runs
            // after EngineFlames installs this shared detour.
            uint32_t hudAddr = 0;
            (void)HookEngine::ResolveEngineAddress("HudFadeColorSprite", hudAddr);
        }
        if (!address)
        {
            ReleaseSRWLockExclusive(&g_lock);
            return false;
        }

        // Ten complete, non-relative prologue bytes of the native sprite
        // packed-color helper (push ebp; mov ebp,esp; push ecx; mov eax,[ebp+8]; and eax,7).
        static constexpr uint8_t expected[10] = {
            0x55, 0x8B, 0xEC, 0x51, 0x8B, 0x45, 0x08, 0x83, 0xE0, 0x07
        };
        if (!InstallInlineDetour32(
                g_detour,
                address,
                reinterpret_cast<void*>(HookDispatch),
                sizeof(expected),
                expected,
                sizeof(expected),
                PublishTrampolineSlot(g_original)))
        {
            ReleaseSRWLockExclusive(&g_lock);
            return false;
        }

        g_targetAddress.store(address, std::memory_order_relaxed);
        g_installed.store(true, std::memory_order_release);
        ReleaseSRWLockExclusive(&g_lock);
        LogShimA(LogLevel::Info, "SpriteColor",
                 "[SPRITECOLOR] Shared sprite color hook installed at 0x%08X",
                 static_cast<unsigned>(address));
        return true;
    }
}
