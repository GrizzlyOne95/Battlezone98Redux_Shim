#pragma once
// photo_mode_policy.h
// Pure rules and camera math for offline/single-player Photo Mode
// (src/patches/photo_mode.cpp). No Windows or engine calls, so
// tests/photo_mode_tests.cpp can exercise everything directly.
//
// Battlezone 98 Redux uses a left-handed world frame (+X right, +Y up, +Z
// forward) and a 64-byte MAT_3D layout:
//   float right[3];   // +0x00
//   float up[3];      // +0x0C
//   float front[3];   // +0x18
//   float pad;        // +0x24
//   double posit[3];  // +0x28 (x, y, z)
// CAMERA (0x1D8 bytes at GetCameraRecord) stores the inverse view matrix at
// +0x40 (so its 3x3 column 2 is front: V[2], V[5], V[8]), tanHalfFovY at
// +0x28, zoom at +0x30, and world position doubles at +0x160/+0x168/+0x170.

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace BZROpenShim
{
    namespace PhotoModePolicy
    {
        constexpr unsigned kWmKeyDown = 0x0100;
        constexpr unsigned kWmKeyUp = 0x0101;
        constexpr unsigned kWmSysKeyDown = 0x0104;
        constexpr unsigned kWmSysKeyUp = 0x0105;

        // Scan code for F8 (0x42). Shift+F8 is free in stock input.map /
        // gamekey.map (F-key bindings carry "- keyboard LeftShift") and unused
        // by OpenShim (Docs/STOCK_KEYBINDINGS.md).
        constexpr unsigned kScanF8 = 0x42;
        constexpr unsigned kScanEscape = 0x01;
        constexpr const char* kToggleChordText = "Shift+F8";

        constexpr double kPi = 3.14159265358979323846;
        constexpr float kMaxPitchRad = 1.55334303f; // 89 deg
        constexpr float kMaxRollRad = 0.78539816f;  // 45 deg
        constexpr float kMinZoom = 0.5f;            // ~112 deg vertical FOV
        constexpr float kMaxZoom = 6.0f;            // ~14 deg vertical FOV
        constexpr float kDefaultZoom = 1.0f;
        constexpr float kMinSpeed = 2.0f;           // m/s
        constexpr float kMaxSpeed = 250.0f;         // m/s
        constexpr float kDefaultSpeed = 30.0f;      // m/s
        constexpr float kFastMultiplier = 3.0f;
        constexpr float kSlowMultiplier = 0.25f;
        constexpr float kMouseSensitivity = 0.0025f; // rad per pixel
        constexpr float kRollSpeedRadPerSec = 1.2f;
        constexpr float kMaxStepDt = 0.05f;
        constexpr double kFloorClearance = 0.5;     // meters above terrain

        struct Mat3D
        {
            float right[3] = { 1.0f, 0.0f, 0.0f };
            float up[3] = { 0.0f, 1.0f, 0.0f };
            float front[3] = { 0.0f, 0.0f, 1.0f };
            float pad = 0.0f;
            double posit[3] = { 0.0, 0.0, 0.0 };
        };
        static_assert(sizeof(Mat3D) == 64, "BZR MAT_3D must be 64 bytes");

        struct EntryGate
        {
            bool featureEnabled = false;
            bool isNetGame = true;
            bool simRunning = false;
            bool pauseMenuOpen = true;
            bool textEditorFocused = true;
            bool editModeActive = false;
        };

        // Photo mode is strictly offline/single-player only and requires an
        // active mission outside shell/pause menus, text entry, and /edit mode.
        inline bool CanEnter(const EntryGate& gate) noexcept
        {
            return gate.featureEnabled &&
                   !gate.isNetGame &&
                   gate.simRunning &&
                   !gate.pauseMenuOpen &&
                   !gate.textEditorFocused &&
                   !gate.editModeActive;
        }

        // Once active, auto-exit immediately if a network session starts or
        // the mission simulation loop ends.
        inline bool CanStayActive(bool isNetGame, bool simRunning) noexcept
        {
            return !isNetGame && simRunning;
        }

        struct KeyMessage
        {
            unsigned msg = 0;
            unsigned scanCode = 0;
            bool extended = false;
            bool autorepeat = false;
            bool ctrl = false;
            bool shift = false;
            bool alt = false;
        };

        enum class ToggleAction
        {
            Pass,
            Swallow,
            SwallowToggle,
        };

        struct KeyLatch
        {
            bool swallowed = false;
        };

        inline bool IsToggleChordKey(const KeyMessage& key) noexcept
        {
            return key.scanCode == kScanF8 && !key.extended;
        }

        // Shift+F8 (no Ctrl, no Alt) toggles Photo Mode. Swallows matching
        // repeats and key-up so F8 never leaks to stock group selection.
        inline ToggleAction DecideToggle(const KeyMessage& key, bool active, bool canEnter,
                                         KeyLatch& latch) noexcept
        {
            if (!IsToggleChordKey(key))
                return ToggleAction::Pass;

            const bool down = key.msg == kWmKeyDown || key.msg == kWmSysKeyDown;
            const bool up = key.msg == kWmKeyUp || key.msg == kWmSysKeyUp;
            if (up)
            {
                if (latch.swallowed)
                {
                    latch.swallowed = false;
                    return ToggleAction::Swallow;
                }
                return ToggleAction::Pass;
            }
            if (!down)
                return ToggleAction::Pass;

            if (key.autorepeat)
                return latch.swallowed ? ToggleAction::Swallow : ToggleAction::Pass;

            latch.swallowed = false;
            if (!active && !canEnter)
                return ToggleAction::Pass;

            if (key.shift && !key.ctrl && !key.alt)
            {
                latch.swallowed = true;
                return ToggleAction::SwallowToggle;
            }
            return ToggleAction::Pass;
        }

        // Stock PauseToggle (0x00821050) is only expected to take the game
        // from running to paused. GameLoop::Frame runs the simulation body
        // while (state & 0x0E) == 0, and 2 is PAUSE_GAME; any other value is
        // a shell/UI view that Photo Mode must not toggle from.
        constexpr int kPauseStatePaused = 2;

        inline bool PauseStateAllowsEntry(int pauseState) noexcept
        {
            return pauseState == kPauseStatePaused || (pauseState & 0x0E) == 0;
        }

        // Photo Mode only makes sense on the paused path, which is also the
        // only path that services its exit keys. If the game leaves the
        // paused state underneath it, Photo Mode has to let go.
        inline bool PauseStateKeepsActive(bool readable, int pauseState) noexcept
        {
            return !readable || pauseState == kPauseStatePaused;
        }

        // --- Key routing while Photo Mode owns the keyboard ------------------
        //
        // The engine tracks held keys from window messages and clears a key
        // only when its key-up is delivered. So:
        //   - a key the game saw go down before Photo Mode started must still
        //     get its key-up (otherwise Shift, thrust or fire stay "held"
        //     after exit);
        //   - a key that first went down inside Photo Mode stays invisible to
        //     the game, repeats and key-up included, even when Photo Mode
        //     exits while it is still held (otherwise the Esc that exits
        //     auto-repeats straight into the stock pause menu).
        struct HiddenKeys
        {
            // One bit per (scan code, extended) pair.
            std::uint32_t bits[16] = {};

            static unsigned Index(const KeyMessage& key) noexcept
            {
                return (key.scanCode & 0xFFu) | (key.extended ? 0x100u : 0u);
            }
            bool Test(unsigned i) const noexcept { return (bits[i >> 5] & (1u << (i & 31u))) != 0; }
            void Set(unsigned i) noexcept { bits[i >> 5] |= (1u << (i & 31u)); }
            void Clear(unsigned i) noexcept { bits[i >> 5] &= ~(1u << (i & 31u)); }
        };

        enum class InputRoute
        {
            Pass,    // deliver to the game
            Swallow, // drop
        };

        // Decides one key message. `active` is whether Photo Mode owns the
        // keyboard right now. Keys Photo Mode deliberately leaves to Windows
        // or Steam (F12, PrintScreen, Alt+Tab, Alt+F4) must not be routed
        // through here.
        inline InputRoute RouteKey(const KeyMessage& key, bool active, HiddenKeys& hidden) noexcept
        {
            const bool down = key.msg == kWmKeyDown || key.msg == kWmSysKeyDown;
            const bool up = key.msg == kWmKeyUp || key.msg == kWmSysKeyUp;
            const unsigned index = HiddenKeys::Index(key);
            if (up)
            {
                if (hidden.Test(index))
                {
                    hidden.Clear(index);
                    return InputRoute::Swallow; // the game never saw this key go down
                }
                return InputRoute::Pass; // the game is owed this release
            }
            if (!down)
                return InputRoute::Pass;

            if (active)
            {
                // A repeat of a key held since before Photo Mode started is
                // dropped but not hidden: its key-up still belongs to the game.
                if (!key.autorepeat)
                    hidden.Set(index);
                return InputRoute::Swallow;
            }

            if (hidden.Test(index))
            {
                if (key.autorepeat)
                    return InputRoute::Swallow; // still the press Photo Mode took
                hidden.Clear(index);            // a new press; the key-up was missed
            }
            return InputRoute::Pass;
        }

        // --- Mouse button routing ---------------------------------------------
        //
        // Same contract as keys, for the engine's mouse button state. A raw
        // input packet can carry several button edges plus motion and cannot
        // be split, so it is delivered whole whenever it carries a release
        // the game is owed.
        constexpr unsigned kButtonLeft = 1u << 0;
        constexpr unsigned kButtonRight = 1u << 1;
        constexpr unsigned kButtonMiddle = 1u << 2;
        constexpr unsigned kButtonX1 = 1u << 3;
        constexpr unsigned kButtonX2 = 1u << 4;

        struct HiddenButtons
        {
            unsigned mask = 0; // buttons whose press Photo Mode swallowed
        };

        // Splits RAWMOUSE::usButtonFlags (RI_MOUSE_*_DOWN/UP pairs in bits
        // 0..9) into pressed and released button masks.
        inline void SplitRawButtonFlags(unsigned usButtonFlags, unsigned& downMask, unsigned& upMask) noexcept
        {
            downMask = 0;
            upMask = 0;
            for (unsigned button = 0; button < 5; ++button)
            {
                if (usButtonFlags & (1u << (button * 2)))
                    downMask |= 1u << button;
                if (usButtonFlags & (1u << (button * 2 + 1)))
                    upMask |= 1u << button;
            }
        }

        // `buttonOnly` is true for a plain WM_xBUTTONDOWN/UP message, which
        // carries nothing else the game needs, and false for a raw packet.
        inline InputRoute RouteButtons(unsigned downMask, unsigned upMask, bool active, bool buttonOnly,
                                       HiddenButtons& hidden) noexcept
        {
            // A release is owed when the game saw the press: the press was not
            // hidden and does not sit in this same packet.
            const unsigned owedUps = upMask & ~hidden.mask & ~downMask;
            if (active && owedUps == 0)
            {
                hidden.mask = (hidden.mask | downMask) & ~upMask;
                return InputRoute::Swallow;
            }
            if (!active && buttonOnly && upMask != 0 && owedUps == 0)
            {
                hidden.mask &= ~upMask;
                return InputRoute::Swallow; // release of a press the game never saw
            }
            // Delivered whole: every edge in it is now the game's to track.
            hidden.mask &= ~(downMask | upMask);
            return InputRoute::Pass;
        }

        struct CameraState
        {
            double x = 0.0;
            double y = 0.0;
            double z = 0.0;
            float yaw = 0.0f;    // radians; 0 looks along +Z, +PI/2 looks along +X
            float pitch = 0.0f;  // radians; positive looks up (+Y)
            float roll = 0.0f;   // radians; positive rolls clockwise around front
            float zoom = kDefaultZoom;
            float baseZoom = kDefaultZoom;
            float tanHalfFovY = 0.75f;
            float speed = kDefaultSpeed;
            bool hudVisible = false;      // default OFF for clean shots
            bool controlsVisible = true;  // default ON so player sees keys
            bool floorClamp = true;       // gently keep above terrain floor
        };

        struct MoveInput
        {
            float forward = 0.0f;  // -1..+1 (W/S)
            float strafe = 0.0f;   // -1..+1 (D/A)
            float vertical = 0.0f; // -1..+1 (E/Space vs Q/C)
            float rollDir = 0.0f;  // -1..+1 (Z/X)
            float mouseDx = 0.0f;  // pixels right
            float mouseDy = 0.0f;  // pixels down
            bool fast = false;     // Shift
            bool slow = false;     // Ctrl or Alt
        };

        inline float ClampF(float v, float lo, float hi) noexcept
        {
            return std::max(lo, std::min(hi, v));
        }

        inline float WrapAngle(float rad) noexcept
        {
            const float twoPi = static_cast<float>(2.0 * kPi);
            const float pi = static_cast<float>(kPi);
            while (rad > pi)
                rad -= twoPi;
            while (rad < -pi)
                rad += twoPi;
            return rad;
        }

        // Initializes CameraState from BZR's CAMERA record fields:
        // invMat3x3 is the first 9 floats at (cam + 0x40); pos is the 3 doubles
        // at (cam + 0x160).
        inline void InitFromCameraRecord(CameraState& cam, const float invMat3x3[9],
                                         const double pos[3], float tanHalfFovY,
                                         float currentZoom) noexcept
        {
            cam = CameraState{};
            cam.x = pos[0];
            cam.y = pos[1];
            cam.z = pos[2];

            // Column 2 of inverse view matrix V = R^T is world front vector.
            const float fx = invMat3x3[2];
            const float fy = invMat3x3[5];
            const float fz = invMat3x3[8];
            const float len = std::sqrt(fx * fx + fy * fy + fz * fz);
            if (len > 1e-5f)
            {
                const float nfx = fx / len;
                const float nfy = ClampF(fy / len, -1.0f, 1.0f);
                const float nfz = fz / len;
                cam.pitch = ClampF(std::asin(nfy), -kMaxPitchRad, kMaxPitchRad);
                cam.yaw = WrapAngle(std::atan2(nfx, nfz));
            }
            cam.roll = 0.0f;
            cam.tanHalfFovY = (tanHalfFovY > 0.05f && tanHalfFovY < 10.0f) ? tanHalfFovY : 0.75f;
            cam.baseZoom = ClampF(currentZoom > 0.0f ? currentZoom : kDefaultZoom, kMinZoom, kMaxZoom);
            cam.zoom = cam.baseZoom;
            cam.speed = kDefaultSpeed;
            cam.hudVisible = false;
            cam.controlsVisible = true;
            cam.floorClamp = true;
        }

        // Builds a left-handed BZR MAT_3D from CameraState.
        inline Mat3D BuildMat3D(const CameraState& cam) noexcept
        {
            const float cy = std::cos(cam.yaw);
            const float sy = std::sin(cam.yaw);
            const float cp = std::cos(cam.pitch);
            const float sp = std::sin(cam.pitch);

            // World forward vector
            const float fx = sy * cp;
            const float fy = sp;
            const float fz = cy * cp;

            // Unrolled horizontal right vector (perpendicular to world +Y and front)
            const float rx0 = cy;
            const float ry0 = 0.0f;
            const float rz0 = -sy;

            // Left-handed up = cross(front, right)
            const float ux0 = fy * rz0 - fz * ry0;
            const float uy0 = fz * rx0 - fx * rz0;
            const float uz0 = fx * ry0 - fy * rx0;

            const float cr = std::cos(cam.roll);
            const float sr = std::sin(cam.roll);

            Mat3D m;
            m.right[0] = rx0 * cr + ux0 * sr;
            m.right[1] = ry0 * cr + uy0 * sr;
            m.right[2] = rz0 * cr + uz0 * sr;

            m.up[0] = ux0 * cr - rx0 * sr;
            m.up[1] = uy0 * cr - ry0 * sr;
            m.up[2] = uz0 * cr - rz0 * sr;

            m.front[0] = fx;
            m.front[1] = fy;
            m.front[2] = fz;
            m.pad = 0.0f;

            m.posit[0] = cam.x;
            m.posit[1] = cam.y;
            m.posit[2] = cam.z;
            return m;
        }

        inline void StepCamera(CameraState& cam, const MoveInput& in, float rawDt,
                               bool hasFloor, double floorY) noexcept
        {
            const float dt = ClampF(rawDt, 0.0f, kMaxStepDt);

            cam.yaw = WrapAngle(cam.yaw + in.mouseDx * kMouseSensitivity);
            cam.pitch = ClampF(cam.pitch - in.mouseDy * kMouseSensitivity,
                               -kMaxPitchRad, kMaxPitchRad);
            cam.roll = ClampF(cam.roll + in.rollDir * kRollSpeedRadPerSec * dt,
                              -kMaxRollRad, kMaxRollRad);

            float speed = cam.speed;
            if (in.fast && !in.slow)
                speed *= kFastMultiplier;
            else if (in.slow && !in.fast)
                speed *= kSlowMultiplier;

            const Mat3D basis = BuildMat3D(cam);
            const double move = static_cast<double>(speed * dt);

            cam.x += (static_cast<double>(basis.front[0]) * in.forward +
                      static_cast<double>(basis.right[0]) * in.strafe) * move;
            cam.y += (static_cast<double>(basis.front[1]) * in.forward +
                      static_cast<double>(basis.right[1]) * in.strafe +
                      static_cast<double>(in.vertical)) * move;
            cam.z += (static_cast<double>(basis.front[2]) * in.forward +
                      static_cast<double>(basis.right[2]) * in.strafe) * move;

            if (cam.floorClamp && hasFloor)
            {
                const double minY = floorY + kFloorClearance;
                if (cam.y < minY)
                    cam.y = minY;
            }
        }

        inline void AdjustSpeed(CameraState& cam, float notches) noexcept
        {
            if (notches == 0.0f)
                return;
            const float factor = std::pow(1.2f, notches);
            cam.speed = ClampF(cam.speed * factor, kMinSpeed, kMaxSpeed);
        }

        inline void AdjustZoom(CameraState& cam, float notches) noexcept
        {
            if (notches == 0.0f)
                return;
            const float factor = std::pow(1.12f, notches);
            cam.zoom = ClampF(cam.zoom * factor, kMinZoom, kMaxZoom);
        }

        inline void ResetLens(CameraState& cam) noexcept
        {
            cam.roll = 0.0f;
            cam.zoom = cam.baseZoom;
        }

        inline float VerticalFovDegrees(const CameraState& cam) noexcept
        {
            const float safeZoom = std::max(kMinZoom, cam.zoom);
            const float halfRad = std::atan(cam.tanHalfFovY / safeZoom);
            return static_cast<float>(halfRad * 2.0 * (180.0 / kPi));
        }
    }
}
