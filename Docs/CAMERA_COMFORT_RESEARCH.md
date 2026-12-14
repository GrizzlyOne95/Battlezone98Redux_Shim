# Camera comfort investigation

2026-10-19, released GOG Redux 2.2.301. The first part is research; the
2026-12-14 section at the end describes the `[Display] CameraShake` setting
built on it (#1477, default Stock, which installs nothing).

## Findings

The existing quake replay-fade fix in `src/patches/ui_camera_fixes.cpp` is a
save/load repair, not a general visual-intensity control. Its native sites
already live in the catalog as `EarthQuakeStartQuake`, `EarthQuakeUpdateQuake`,
`EarthQuakeStopQuake` and `EarthQuakeSimulate`.

Released static analysis establishes that StartQuake stores scale at +0x28
and starts the looping `gquak01.wav`; UpdateQuake changes both that scale and
the loop's gain. Simulate iterates craft, derives terrain-relative attenuation,
generates random vectors, changes the object's transform and passes an
additional motion vector into the craft path. The latter accumulates fields
at +0x12C/+0x130/+0x134 and updates a vector magnitude and reciprocal. These
are simulation writes, beyond a final local view transform.

Consequently, multiplying the quake scale or skipping Simulate is not a
qualified cosmetic implementation of Reduced/Off. Stopping quake audio is
also outside the proposed camera-comfort control. The existing replay-fade
repair must retain its lifecycle and script-ownership behavior.

## Recommended next implementation boundary

Investigate the final local player camera pose after stock simulation and
before its render-camera submission. Separate at least:

- explosion/earthquake-induced view motion;
- cockpit or walking bob;
- weapon presentation recoil;
- intentional scripted/cinematic camera motion.

Suggested eventual player choices: Stock (100%), Reduced (50%) and Off,
default Stock. Only a proven visual component should be scaled. A generic
low-pass filter on the whole camera would add aim latency and alter intended
turning, so it is not an acceptable substitute.

Qualification needs locked-input A/B recordings showing identical player and
AI motion, aim and projectile behavior, damage, quake audio and mission
scripts. Test cockpit/chase/on-foot, save/load, restart, cinematics and the
network-session gate. Live tracing must establish the released call site,
argument ownership and view lifetime before adding any native patch row or
player-facing setting. Steam/Proton/Wine remain separate runtime lanes.

No new shake hook or user option is introduced by this investigation.

## 2026-12-14: the CameraShake setting (#1477)

Static reading of the released GOG 2.2.301 image only. Nothing below has been
run in the game yet, so the live tracing and A/B recordings asked for above
are still owed; they are the in-game test this setting waits on.

### What the further tracing found

- There is no separate visual shake to scale. Simulate is the whole effect:
  the view shakes because the craft does, and the cockpit (view mode 0,
  callback 0x0061A510) and chase (mode 1, 0x0061ACC0) cameras are built from
  the player craft's transform. The view mode is the dword at 0x008EAAD8.
- The view callbacks write the main camera record (0x008EAAE0) through
  SetCameraMatrix 0x00689090, which writes exactly the position (+0x160), four
  frustum corners (+0x178..+0x1D7), their bounding sphere (+0x80..+0x9F) and
  the inverse matrix (+0x40..+0x7F).
- The frame function 0x00618130 runs the simulation and view callback, then
  the audio update (which reads the camera position), and only then calls
  0x006175C0 (submit the world, at 0x00618233) and 0x00682540 (the Ogre frame
  render, at 0x0061823B) with the main camera. That pair is "after stock
  simulation and before render-camera submission".
- Walking bob appears to come from an animated eye bone (read through
  0x0067DAC0 in the cockpit view) and explosion knocks from ordinary impulses
  on the craft; neither was traced further. Neither goes through the quake
  object.

### What the setting does

`src/patches/camera_shake.cpp` redirects those two calls. While the quake
strength (earthQuake +0x28) is above zero, in single player, in view mode 0
or 1, the first thunk saves the bytes SetCameraMatrix owns and calls
SetCameraMatrix with a steadied rotation and the unchanged position; the
second thunk draws and then puts the saved bytes back (unless something else
wrote them meanwhile, which is logged and left alone). The simulation, AI,
mission scripts, audio and the next view callback therefore read the stock
camera. Nothing is written to the quake, the craft or any other object.

The steadying (`include/camera_shake_policy.h`, host tested) is a low-pass on
the drawn rotation whose cutoff rises with the smoothed turn rate on each
axis, limited to 10 degrees from the real view, faded in over 0.2 s and out
over 1 s after the quake value reaches zero. Reduced blends half way.

### How this differs from the recommendation above

The recommendation rejected a generic low-pass on the whole camera because it
adds aim latency and alters intended turning. With no separate component to
scale, a filter on the drawn view is the only render-only choice, so this one
is narrowed instead: it runs only while a quake does, only in two views, only
on rotation, never changes where the craft or its guns point, and follows a
deliberate turn through the rate term (host test: under 4 degrees behind a
steady turn on average, against a synthetic rattle). The cost that remains:
during a quake the view centre can sit up to 10 degrees from the craft's true
heading, and the cockpit model, which follows the craft, moves against the
steadier world.

### Not covered, and still to qualify in game

- Explosion and collision knocks, walking bob and weapon recoil are unchanged.
- The filter constants were chosen against synthetic rattles, not a recording.
- Not every reader of the camera record inside the two draw calls has been
  traced, which is one of the two reasons for the single-player gate (the
  other: quake weapons are meant to disturb aim).
- Scripted cameras that keep view mode 0 or 1 during a quake would be
  smoothed too; a cut of more than 25 degrees in one frame is passed through.
- Save/load, restart, pause, satellite, on-foot, Steam and Proton lanes.
