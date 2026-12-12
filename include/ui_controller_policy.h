#pragma once

// Pure, engine-independent UI controller navigation policy (#1229).
// Keeps deadzone math, virtual cursor integration, D-pad spatial focus
// selection, button edge/repeat state, and mouse/controller arbitration
// free of Win32/Ogre dependencies so the full logic is unit-testable on host.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace BZROpenShim::UiController
{
    // XInput button bitmasks (mirrors XINPUT_GAMEPAD_* without pulling in Win32 headers).
    inline constexpr uint16_t kBtnDpadUp        = 0x0001u;
    inline constexpr uint16_t kBtnDpadDown      = 0x0002u;
    inline constexpr uint16_t kBtnDpadLeft      = 0x0004u;
    inline constexpr uint16_t kBtnDpadRight     = 0x0008u;
    inline constexpr uint16_t kBtnStart         = 0x0010u;
    inline constexpr uint16_t kBtnBack          = 0x0020u;
    inline constexpr uint16_t kBtnLeftThumb     = 0x0040u;
    inline constexpr uint16_t kBtnRightThumb    = 0x0080u;
    inline constexpr uint16_t kBtnLeftShoulder  = 0x0100u;
    inline constexpr uint16_t kBtnRightShoulder = 0x0200u;
    inline constexpr uint16_t kBtnA             = 0x1000u;
    inline constexpr uint16_t kBtnB             = 0x2000u;
    inline constexpr uint16_t kBtnX             = 0x4000u;
    inline constexpr uint16_t kBtnY             = 0x8000u;

    inline constexpr uint8_t kTriggerThreshold = 100u;
    inline constexpr int kWheelNotch = 120;

    enum class Direction : uint8_t
    {
        Up = 0,
        Down = 1,
        Left = 2,
        Right = 3,
    };

    enum class InputSource : uint8_t
    {
        MouseKeyboard = 0,
        Controller = 1,
    };

    struct Config
    {
        bool enabled = false;
        float cursorSpeedPxPerSec = 900.0f;
        float deadzone = 0.20f;
        float scrollNotchesPerSec = 12.0f;
        float repeatInitialDelaySec = 0.36f;
        float repeatIntervalSec = 0.10f;
        bool dpadFocusEnabled = true;
    };

    struct GamepadSnapshot
    {
        bool connected = false;
        uint16_t buttons = 0;
        // Raw XInput stick values in [-32768, 32767]; +Y is up.
        int16_t leftX = 0;
        int16_t leftY = 0;
        int16_t rightX = 0;
        int16_t rightY = 0;
        uint8_t leftTrigger = 0;
        uint8_t rightTrigger = 0;
    };

    // Coarse cUI class flavour for widget-specific D-pad/Y behaviour.
    // Collected by the runtime from the live vtable; Other covers buttons
    // and anything not classified.
    enum class WidgetKind : uint8_t
    {
        Other = 0,
        Slider,
        Editbox,
        ComboBox,
    };

    struct WidgetRect
    {
        float x = 0.0f;
        float y = 0.0f;
        float w = 0.0f;
        float h = 0.0f;
        WidgetKind kind = WidgetKind::Other;

        float CenterX() const noexcept { return x + w * 0.5f; }
        float CenterY() const noexcept { return y + h * 0.5f; }
        bool Contains(float px, float py) const noexcept
        {
            return px >= x && px <= (x + w) && py >= y && py <= (y + h);
        }
    };

    struct FrameOutput
    {
        bool cursorMoved = false;
        float cursorX = 0.0f;
        float cursorY = 0.0f;

        bool dpadStepped = false;
        Direction dpadDirection = Direction::Down;

        bool leftMouseDown = false;
        bool leftMouseUp = false;
        bool rightMouseDown = false;
        bool rightMouseUp = false;

        bool escapePressed = false;
        bool enterPressed = false;
        bool pagePrevPressed = false;
        bool pageNextPressed = false;
        bool filterPressed = false;
        // View/Back button edge: toggles the on-screen button legend.
        bool backPressed = false;

        int wheelDelta = 0;
        InputSource activeSource = InputSource::MouseKeyboard;
    };

    inline float NormalizeStickAxis(int16_t raw) noexcept
    {
        if (raw >= 0)
            return static_cast<float>(raw) / 32767.0f;
        const float v = static_cast<float>(raw) / 32768.0f;
        return v < -1.0f ? -1.0f : v;
    }

    inline float ClampDeadzone(float dz) noexcept
    {
        if (!std::isfinite(dz))
            return 0.20f;
        return std::clamp(dz, 0.05f, 0.60f);
    }

    inline float ClampCursorSpeed(float speed) noexcept
    {
        if (!std::isfinite(speed))
            return 900.0f;
        return std::clamp(speed, 200.0f, 3000.0f);
    }

    // Radial deadzone + smooth response curve (mag^1.6) so small deflections
    // allow fine targeting while full deflection crosses the screen quickly.
    inline void ApplyRadialDeadzone(float rawX, float rawY, float deadzone,
                                    float& outX, float& outY) noexcept
    {
        const float dz = ClampDeadzone(deadzone);
        const float mag = std::sqrt(rawX * rawX + rawY * rawY);
        if (mag <= dz || mag <= 1e-6f)
        {
            outX = 0.0f;
            outY = 0.0f;
            return;
        }
        const float clampedMag = mag > 1.0f ? 1.0f : mag;
        const float normalized = (clampedMag - dz) / (1.0f - dz);
        const float curved = std::pow(normalized, 1.6f);
        const float scale = curved / mag;
        outX = rawX * scale;
        outY = rawY * scale;
    }

    inline void ComputeCursorDelta(float rawX, float rawY, float dtSec,
                                   float speedPxPerSec, float deadzone,
                                   int viewportHeight,
                                   float& outDx, float& outDy) noexcept
    {
        outDx = 0.0f;
        outDy = 0.0f;
        if (!(dtSec > 0.0f) || !std::isfinite(dtSec))
            return;
        const float clampedDt = dtSec > 0.1f ? 0.1f : dtSec;

        float sx = 0.0f;
        float sy = 0.0f;
        ApplyRadialDeadzone(rawX, rawY, deadzone, sx, sy);
        if (sx == 0.0f && sy == 0.0f)
            return;

        const float vh = viewportHeight > 0 ? static_cast<float>(viewportHeight) : 1080.0f;
        const float resScale = std::clamp(vh / 1080.0f, 0.5f, 2.5f);
        const float speed = ClampCursorSpeed(speedPxPerSec) * resScale;
        outDx = sx * speed * clampedDt;
        // XInput +Y is up; screen +Y is down.
        outDy = -sy * speed * clampedDt;
    }

    // Find the widget containing (px, py), or if none contains it, the widget
    // with the closest center. Returns -1 when count == 0.
    inline int FindClosestWidget(const WidgetRect* widgets, size_t count,
                                 float px, float py) noexcept
    {
        if (!widgets || count == 0)
            return -1;

        int hitIndex = -1;
        float hitArea = 1e30f;
        int nearestIndex = -1;
        float nearestDistSq = 1e30f;

        for (size_t i = 0; i < count; ++i)
        {
            const WidgetRect& r = widgets[i];
            if (r.Contains(px, py))
            {
                const float area = r.w * r.h;
                if (area < hitArea)
                {
                    hitArea = area;
                    hitIndex = static_cast<int>(i);
                }
            }
            const float dx = r.CenterX() - px;
            const float dy = r.CenterY() - py;
            const float distSq = dx * dx + dy * dy;
            if (distSq < nearestDistSq)
            {
                nearestDistSq = distSq;
                nearestIndex = static_cast<int>(i);
            }
        }
        return hitIndex >= 0 ? hitIndex : nearestIndex;
    }

    // Spatial neighbor lookup for D-pad focus stepping.
    // Picks the closest interactive widget strictly in `dir` from (originX, originY),
    // heavily favoring widgets aligned along the perpendicular axis.
    inline int FindBestNeighbor(const WidgetRect* widgets, size_t count,
                                float originX, float originY,
                                int currentIndex, Direction dir) noexcept
    {
        if (!widgets || count == 0)
            return -1;

        const bool hasCurrent = currentIndex >= 0 && static_cast<size_t>(currentIndex) < count;
        const WidgetRect cur = hasCurrent
            ? widgets[currentIndex]
            : WidgetRect{ originX - 1.0f, originY - 1.0f, 2.0f, 2.0f };
        const float cx = hasCurrent ? cur.CenterX() : originX;
        const float cy = hasCurrent ? cur.CenterY() : originY;

        int bestIdx = -1;
        float bestScore = 1e30f;

        for (size_t i = 0; i < count; ++i)
        {
            if (hasCurrent && static_cast<int>(i) == currentIndex)
                continue;

            const WidgetRect& cand = widgets[i];
            const float dx = cand.CenterX() - cx;
            const float dy = cand.CenterY() - cy;

            float primary = 0.0f;
            float perp = 0.0f;
            bool overlapsPerp = false;

            switch (dir)
            {
            case Direction::Up:
                primary = -dy;
                perp = std::fabs(dx);
                overlapsPerp = (cand.x <= cur.x + cur.w) && (cand.x + cand.w >= cur.x);
                break;
            case Direction::Down:
                primary = dy;
                perp = std::fabs(dx);
                overlapsPerp = (cand.x <= cur.x + cur.w) && (cand.x + cand.w >= cur.x);
                break;
            case Direction::Left:
                primary = -dx;
                perp = std::fabs(dy);
                overlapsPerp = (cand.y <= cur.y + cur.h) && (cand.y + cand.h >= cur.y);
                break;
            case Direction::Right:
                primary = dx;
                perp = std::fabs(dy);
                overlapsPerp = (cand.y <= cur.y + cur.h) && (cand.y + cand.h >= cur.y);
                break;
            }

            // Must be genuinely in the requested direction.
            if (primary < 4.0f)
                continue;

            // Reject widgets far off-axis (> 65 deg cone) unless they overlap perpendicularly.
            if (!overlapsPerp && perp > primary * 2.2f)
                continue;

            const float perpWeight = overlapsPerp ? 0.5f : 2.5f;
            const float score = primary + perp * perpWeight;
            if (score < bestScore)
            {
                bestScore = score;
                bestIdx = static_cast<int>(i);
            }
        }
        return bestIdx;
    }

    // Nearest widget of `kind` to (px, py): a containing widget wins,
    // otherwise the closest center. Returns -1 when none of that kind exist.
    inline int FindNearestOfKind(const WidgetRect* widgets, size_t count,
                                 float px, float py, WidgetKind kind) noexcept
    {
        if (!widgets || count == 0)
            return -1;
        int containing = -1;
        float containingArea = 1e30f;
        int nearest = -1;
        float nearestDistSq = 1e30f;
        for (size_t i = 0; i < count; ++i)
        {
            const WidgetRect& r = widgets[i];
            if (r.kind != kind)
                continue;
            if (r.Contains(px, py))
            {
                const float area = r.w * r.h;
                if (area < containingArea)
                {
                    containingArea = area;
                    containing = static_cast<int>(i);
                }
            }
            const float dx = r.CenterX() - px;
            const float dy = r.CenterY() - py;
            const float distSq = dx * dx + dy * dy;
            if (distSq < nearestDistSq)
            {
                nearestDistSq = distSq;
                nearest = static_cast<int>(i);
            }
        }
        return containing >= 0 ? containing : nearest;
    }

    // Slider adjustment step: D-pad Left/Right on the slider under the cursor
    // slides the (synthetic) click point along the track by 1/8 of its width
    // instead of moving focus. The runtime posts a down/move/up pulse at the
    // returned point, which is how the stock cUI_Slider takes a new value.
    inline void SliderStepPoint(const WidgetRect& slider, float cursorX,
                                Direction dir, float& outX, float& outY) noexcept
    {
        const float step = slider.w / 8.0f;
        float nx = cursorX + (dir == Direction::Right ? step : -step);
        const float lo = slider.x + step * 0.5f;
        const float hi = slider.x + slider.w - step * 0.5f;
        nx = hi >= lo ? std::clamp(nx, lo, hi) : slider.CenterX();
        outX = nx;
        outY = slider.CenterY();
    }

    // While Options -> Controls waits for a key to bind, the pad must not
    // post one: LB/RB/Start become PageUp/PageDown/Enter and would be stored
    // as the binding. Only B passes; it posts Escape, which cancels the
    // capture. Triggers (fast scroll) are cleared with the other buttons;
    // the sticks still move the cursor and scroll, which posts no key.
    inline GamepadSnapshot FilterPadDuringCapture(const GamepadSnapshot& pad) noexcept
    {
        GamepadSnapshot filtered = pad;
        filtered.buttons = static_cast<uint16_t>(pad.buttons & kBtnB);
        filtered.leftTrigger = 0;
        filtered.rightTrigger = 0;
        return filtered;
    }

    class ButtonRepeater
    {
    public:
        bool Update(bool held, float dtSec, float initialDelaySec, float repeatIntervalSec) noexcept
        {
            if (!held)
            {
                held_ = false;
                timer_ = 0.0f;
                return false;
            }
            if (!held_)
            {
                held_ = true;
                timer_ = initialDelaySec;
                return true;
            }
            if (dtSec > 0.0f && std::isfinite(dtSec))
            {
                timer_ -= dtSec;
                if (timer_ <= 0.0f)
                {
                    timer_ = repeatIntervalSec > 0.01f ? repeatIntervalSec : 0.01f;
                    return true;
                }
            }
            return false;
        }

        void Reset() noexcept
        {
            held_ = false;
            timer_ = 0.0f;
        }

    private:
        bool held_ = false;
        float timer_ = 0.0f;
    };

    class Processor
    {
    public:
        void SyncExternalCursor(float x, float y, bool movedByPhysicalMouse) noexcept
        {
            cursorX_ = x;
            cursorY_ = y;
            cursorInitialized_ = true;
            if (movedByPhysicalMouse)
                activeSource_ = InputSource::MouseKeyboard;
        }

        // Release any held synthetic mouse buttons and clear repeaters (called
        // when leaving UI context, losing window focus, or controller disconnects).
        void Reset(FrameOutput& out) noexcept
        {
            out = FrameOutput{};
            if (syntheticLeftHeld_)
            {
                out.leftMouseUp = true;
                syntheticLeftHeld_ = false;
            }
            if (syntheticRightHeld_)
            {
                out.rightMouseUp = true;
                syntheticRightHeld_ = false;
            }
            prevButtons_ = 0;
            scrollAccum_ = 0.0f;
            for (auto& r : dpadRepeat_)
                r.Reset();
            ltRepeat_.Reset();
            rtRepeat_.Reset();
            out.cursorX = cursorX_;
            out.cursorY = cursorY_;
            out.activeSource = activeSource_;
        }

        void Step(const GamepadSnapshot& pad, const Config& cfg,
                  float dtSec, int viewportWidth, int viewportHeight,
                  FrameOutput& out) noexcept
        {
            out = FrameOutput{};
            if (!cfg.enabled || !pad.connected)
            {
                Reset(out);
                return;
            }

            if (viewportWidth <= 0) viewportWidth = 1280;
            if (viewportHeight <= 0) viewportHeight = 720;

            if (!cursorInitialized_)
            {
                cursorX_ = static_cast<float>(viewportWidth) * 0.5f;
                cursorY_ = static_cast<float>(viewportHeight) * 0.5f;
                cursorInitialized_ = true;
            }

            const float clampedDt = (dtSec > 0.0f && std::isfinite(dtSec))
                ? (dtSec > 0.1f ? 0.1f : dtSec)
                : 0.0f;

            // 1. Left stick -> virtual cursor movement.
            float dx = 0.0f;
            float dy = 0.0f;
            ComputeCursorDelta(NormalizeStickAxis(pad.leftX), NormalizeStickAxis(pad.leftY),
                               clampedDt, cfg.cursorSpeedPxPerSec, cfg.deadzone,
                               viewportHeight, dx, dy);
            if (dx != 0.0f || dy != 0.0f)
            {
                cursorX_ = std::clamp(cursorX_ + dx, 0.0f, static_cast<float>(viewportWidth - 1));
                cursorY_ = std::clamp(cursorY_ + dy, 0.0f, static_cast<float>(viewportHeight - 1));
                out.cursorMoved = true;
                activeSource_ = InputSource::Controller;
            }

            // 2. D-pad focus stepping (with hold-to-repeat).
            if (cfg.dpadFocusEnabled)
            {
                const bool up = (pad.buttons & kBtnDpadUp) != 0;
                const bool down = (pad.buttons & kBtnDpadDown) != 0;
                const bool left = (pad.buttons & kBtnDpadLeft) != 0;
                const bool right = (pad.buttons & kBtnDpadRight) != 0;

                const bool fireUp = dpadRepeat_[0].Update(up, clampedDt, cfg.repeatInitialDelaySec, cfg.repeatIntervalSec);
                const bool fireDown = dpadRepeat_[1].Update(down, clampedDt, cfg.repeatInitialDelaySec, cfg.repeatIntervalSec);
                const bool fireLeft = dpadRepeat_[2].Update(left, clampedDt, cfg.repeatInitialDelaySec, cfg.repeatIntervalSec);
                const bool fireRight = dpadRepeat_[3].Update(right, clampedDt, cfg.repeatInitialDelaySec, cfg.repeatIntervalSec);

                if (fireUp)        { out.dpadStepped = true; out.dpadDirection = Direction::Up; }
                else if (fireDown) { out.dpadStepped = true; out.dpadDirection = Direction::Down; }
                else if (fireLeft) { out.dpadStepped = true; out.dpadDirection = Direction::Left; }
                else if (fireRight){ out.dpadStepped = true; out.dpadDirection = Direction::Right; }

                if (out.dpadStepped)
                    activeSource_ = InputSource::Controller;
            }

            // 3. Button edge detection.
            const uint16_t pressed = static_cast<uint16_t>(pad.buttons & ~prevButtons_);
            const uint16_t released = static_cast<uint16_t>(~pad.buttons & prevButtons_);

            if (pressed & kBtnA)
            {
                out.leftMouseDown = true;
                syntheticLeftHeld_ = true;
                activeSource_ = InputSource::Controller;
            }
            if ((released & kBtnA) && syntheticLeftHeld_)
            {
                out.leftMouseUp = true;
                syntheticLeftHeld_ = false;
            }

            if (pressed & kBtnX)
            {
                out.rightMouseDown = true;
                syntheticRightHeld_ = true;
                activeSource_ = InputSource::Controller;
            }
            if ((released & kBtnX) && syntheticRightHeld_)
            {
                out.rightMouseUp = true;
                syntheticRightHeld_ = false;
            }

            if (pressed & kBtnB)
            {
                out.escapePressed = true;
                activeSource_ = InputSource::Controller;
            }
            if (pressed & kBtnStart)
            {
                out.enterPressed = true;
                activeSource_ = InputSource::Controller;
            }
            if (pressed & kBtnLeftShoulder)
            {
                out.pagePrevPressed = true;
                activeSource_ = InputSource::Controller;
            }
            if (pressed & kBtnRightShoulder)
            {
                out.pageNextPressed = true;
                activeSource_ = InputSource::Controller;
            }
            if (pressed & kBtnY)
            {
                out.filterPressed = true;
                activeSource_ = InputSource::Controller;
            }
            if (pressed & kBtnBack)
            {
                out.backPressed = true;
                activeSource_ = InputSource::Controller;
            }

            // 4. Right stick Y -> smooth wheel scroll; LT/RT -> fast scroll (3 notches).
            float rx = 0.0f;
            float ry = 0.0f;
            ApplyRadialDeadzone(NormalizeStickAxis(pad.rightX), NormalizeStickAxis(pad.rightY),
                                cfg.deadzone, rx, ry);
            if (ry != 0.0f)
            {
                scrollAccum_ += ry * cfg.scrollNotchesPerSec * clampedDt;
                const int wholeNotches = static_cast<int>(scrollAccum_);
                if (wholeNotches != 0)
                {
                    scrollAccum_ -= static_cast<float>(wholeNotches);
                    out.wheelDelta += wholeNotches * kWheelNotch;
                    activeSource_ = InputSource::Controller;
                }
            }
            else
            {
                scrollAccum_ = 0.0f;
            }

            const bool ltHeld = pad.leftTrigger >= kTriggerThreshold;
            const bool rtHeld = pad.rightTrigger >= kTriggerThreshold;
            if (ltRepeat_.Update(ltHeld, clampedDt, cfg.repeatInitialDelaySec, cfg.repeatIntervalSec))
            {
                out.wheelDelta += 3 * kWheelNotch;
                activeSource_ = InputSource::Controller;
            }
            if (rtRepeat_.Update(rtHeld, clampedDt, cfg.repeatInitialDelaySec, cfg.repeatIntervalSec))
            {
                out.wheelDelta -= 3 * kWheelNotch;
                activeSource_ = InputSource::Controller;
            }

            prevButtons_ = pad.buttons;
            out.cursorX = cursorX_;
            out.cursorY = cursorY_;
            out.activeSource = activeSource_;
        }

        void SetCursorPosition(float x, float y) noexcept
        {
            cursorX_ = x;
            cursorY_ = y;
            cursorInitialized_ = true;
        }

        // Seed the edge detector with the buttons held *right now*, so a
        // button held across a context switch (e.g. Start held while Esc
        // opens pause) does not re-fire as a fresh press on re-entry.
        void SeedPrevButtons(uint16_t buttons) noexcept
        {
            prevButtons_ = buttons;
        }

        InputSource ActiveSource() const noexcept { return activeSource_; }
        bool IsLeftMouseHeld() const noexcept { return syntheticLeftHeld_; }

    private:
        float cursorX_ = 0.0f;
        float cursorY_ = 0.0f;
        bool cursorInitialized_ = false;
        uint16_t prevButtons_ = 0;
        bool syntheticLeftHeld_ = false;
        bool syntheticRightHeld_ = false;
        float scrollAccum_ = 0.0f;
        ButtonRepeater dpadRepeat_[4]{};
        ButtonRepeater ltRepeat_{};
        ButtonRepeater rtRepeat_{};
        InputSource activeSource_ = InputSource::MouseKeyboard;
    };
}
