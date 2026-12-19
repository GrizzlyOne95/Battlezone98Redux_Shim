# Control smoothing

## Summary

Every frame, `UserProcess::Execute` eases the player's steer, pitch, throttle and
strafe controls toward the value the input asks for, rather than applying it
directly. On mouse aim that is felt as drag. BZ2 exposes the same behaviour as
**Control Smoothing: On/Off** (`options.play.smoothing`); BZ1 only ever shipped
"On".

Redux already contains the "Off" path. It is gated by a flag that only the iOS
platform sets. OpenShim can set it on PC; it is opt-in.

Raw mouse input (`Docs/raw-mouse-input.md`) is independent: it changes how
mouse movement is read, not this filter, so it does not remove the drag.

## How the stock path works

Addresses are from the GOG 2.2.301 image (`battlezone98redux.exe`, SHA256
`8D71F56C…3377413`, image base `0x00400000`).

| Address | Role |
| --- | --- |
| `0x00623B20` | `giddi_read_channels`: mouse deltas → clamped virtual-stick position (±0x10000) and rate. |
| `0x0060AB..`–`0x0060B5..` | `UserProcess::Execute` steer/pitch/throttle/strafe update. |
| `0x009198F4` | `int` smoothing-bypass flag. 0 on PC. |
| `0x004344B0` | `SetPlatform(int)`: 0 pc, 1 osx, 2 ios. Writes the flag: 1 for ios, 0 otherwise (`0x004344D7`). |
| `0x00618D02` | Window init calls `SetPlatform`. |
| `0x007D5536` | The `-platform` command-line parser calls `SetPlatform`. |

With the flag clear, each control is filtered (1.5 decompile, confirmed against
the Redux disassembly):

```c
ctrl.steer += (target - ctrl.steer) * dt * 5.0f;   // analog / mouse
ctrl.steer += (target - ctrl.steer) * dt * 1.0f;   // keyboard left/right
```

Pitch uses the same rates; throttle and strafe use 3.0 for analog. The flag is
tested at ten sites (`0x60AEC5`, `0x60AF4F`, `0x60AFBC`, `0x60B1E8`, `0x60B280`,
`0x60B318`, `0x60B3A1`, `0x60B412`, `0x60B49B`, `0x60B50C`), each of which
assigns `ctrl = target` instead when it is set.

Launching as `-platform ios` is not a workaround: `SetPlatform(2)` also changes
UI/FOV globals (`0x00492DC0`) and `0x00915568`.

## What OpenShim changes

The `Disable Control Smoothing` patch rewrites the whole else-branch instruction
in `SetPlatform`:

```
0x004344D7  C7 05 F4 98 91 00 00 00 00 00   mov dword [0x009198F4], 0   ; stock
            C7 05 F4 98 91 00 01 00 00 00   mov dword [0x009198F4], 1   ; patched
```

Every call to `SetPlatform` then leaves the flag set, whichever runs first
relative to OpenShim's patch thread. The site is found by a unique pattern over
the function prologue, both platform branches and the literal flag address; a
miss or a guard mismatch skips the patch and leaves stock smoothing.

Like BZ2's option it is global: keyboard steer and throttle snap to full
instead of ramping, and joystick axes are unfiltered too.

## Configuration

`[General] DisableControlSmoothing` in `openshim.ini`, boolean, default OFF,
restart required. Exposed as **Unsmoothed Controls** under OpenShim Options →
Controls. Env aliases: `OPENSHIM_DISABLE_CONTROL_SMOOTHING`,
`BZR_DISABLE_CONTROL_SMOOTHING`.

The smoothed value is the local player's own control input, so the setting is
not multiplayer-gated, matching BZ2 where it is a per-player option.

## Open questions for live testing

- `giddi_read_channels` only samples when at least 1/60 s has accumulated
  (`comiss` against `0.016666` at `0x00623C0F`). The smoothing hides that; with
  it off, turning may step visibly above 60 fps. Unverified.
- Confirm `[OK] Disable Control Smoothing` in `openshim.log` and that aim no
  longer lags, with and without `RawMouseInput`.

## Pilot FPS aim (`[Gameplay] PilotFpsAim`, #1619)

A separate, opt-in option for the pilot on foot only. It uses the same flag,
but holds it for one `UserProcess::Execute` call while the process owner is
the local player's Person, and restores the value it found. Vehicles keep
whatever `DisableControlSmoothing` chose.

The easing is only one of three things that make a pilot turn like a vehicle.
`Person::Simulate` (`0x0059D340`) never applies the steer control as a turn; it
applies an angular acceleration:

```c
omega   = omegaSpin + (omegaTurn - omegaSpin) * min(1, throttle^2 + strafe^2);
alpha.y = clamp(steer - omega.y / omega, -1, 1) * alphaSteer;   // 0x0059E8A7, 0x0059F07D, 0x0059F54D
```

and the input mapping (`NextInputs`, `0x006214AD`) clamps the steer axis to
+-1 before any of this. With the PersonClass defaults for a walking pilot
(omegaSpin 3, omegaTurn 2, alphaSteer 5) a turn takes about half a second to
build and tops out at 3 rad/s (172 degrees a second) standing, 2 rad/s
running.

With the option on, `src/patches/pilot_fps_aim.cpp` sets the yaw rate outright
each frame, `omega.y = omegaSpin * steer`, and zeroes alphaSteer for the
duration of the player's own `Person::Simulate` call, so stock rotates the
body by exactly that rate. When the steer control sits at the clamp and the
unclamped axis agrees in direction, the unclamped value is used, so a fast
flick is no longer cut off. Slow mouse movement turns the pilot as far as it
does in stock while standing still.

Choices made here, all easy to change (`include/pilot_fps_aim_policy.h`):

- Sensitivity is the walk block's omegaSpin whether standing, running or in
  the air, so it does not drop by a third when the pilot starts to run. The
  crouch block (sniper rifle selected, omegaSpin 0.5) keeps its own value as
  the scoped fine aim.
- Pitch keeps the stock range (aim pitch = pitch control x 0.5, control clamped
  to +-1); only its easing is removed.
- Because the whole flag is held, on foot the movement keys answer at once and
  keyboard pitch keys jump to the limit instead of sweeping.
- Yaw still comes from the mouse *rate* channel, so it inherits the 1/60 s
  batching described above; `[Experimental] MouseEveryFrame = 1` removes that
  in single player.

- The unclamped axis is used only while the steer sink stores its value
  unchanged (range, minimum and shift give the identity). Otherwise the stock
  cap stays and the log line says "uncapped steer not available".
- When driving stops on a pilot that is still simulated, a yaw rate above the
  stock cap is brought back inside it once.

Gate: single player, or a network game with `MpGateLiftActive()` (aim response
changes sniper balance). Default OFF, restart required, kill switch
`OPENSHIM_DISABLE_PILOT_FPS_AIM`. It stands down (fail closed) if the
env-gated jump-snipe probe has already detoured the entry of
`Person::Simulate`, because the `PersonSimulate` row no longer matches.

Open questions for live testing:

- `[PILOTAIM] Installed` and, on first leaving a vehicle, `[PILOTAIM] direct
  aim on foot: 3.00 rad/s per unit steer, uncapped steer available` in
  `openshim.log`.
- Turning stops the moment the mouse stops, in both directions, standing,
  running, jumping, and crouched with the sniper rifle.
- A fast flick turns further than stock allows; slow movement feels like the
  stock sensitivity.
- Weapons and the sniper scope stay on the reticle while turning fast.
- Getting into and out of vehicles, ejecting, and dying on foot behave as
  stock, and vehicle handling is unchanged.
