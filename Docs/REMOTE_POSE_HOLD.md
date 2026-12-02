# Remote pose hold

`OpenShimHoldRemotePose(DWORD handle, const double pos[3], const float rot[9]) -> BOOL`, bound in EXU as
`exu.HoldRemotePose(handle, matrix)`.

## Why

In a network game each peer owns its own craft. A mission that pins every player's craft into a moving
dropship hold sees each remote craft trail its hold by 2-8 m: the remote copy is dead-reckoned from the
last packet and then display-blended (`reverse_engineering/notes/remote_object_smoothing_20261107.md`).
A `SetTransform` from a non-owner is overwritten by the engine's remote step every frame. This call lets
the script on every peer hold the other players' craft at the pose it computes itself.

## Behaviour

- The handle is resolved natively (a stale or unknown handle returns `FALSE`). The table is keyed by
  the GameObject pointer but stores the handle; each frame the hook re-resolves it and applies the hold
  only if it still maps to that same GameObject, else drops it, so a new object that reuses a dead held
  object's address is never moved.
- Network games only, remote objects only (`GO+0x18+0x68 == 2`), and only while the object is not
  flagged deleted (`obj76+0x14 & 0x200`). Anything else returns `FALSE`. The call itself is the script's
  opt-in; there is no ini option.
- `rot` is the engine's row-major MAT_3D rotation (right, up, front rows); it must be orthonormal with a
  positive determinant (tolerance 0.02) and `pos` finite, else `FALSE`.
- The call writes the pose at once. While the hold lives, the `GameObject::Simulate` entry detour
  (0x004DEEC0, `src/patches/remote_object_smoothing.cpp`) runs the stock remote step and then writes the
  held pose to the display transform (`obj76+0x20`) and to `true_transform` (`GO+0x28`), then calls
  UpdatePosition (0x004DB100). Held objects skip `[Network] RemoteSmoothingMs` blending.
- Lifetime: through the frame of the last call and the frame after it, then the hold expires. Call it
  every frame to keep holding; stop calling to release. Frames are told apart by the game time; a NaN
  time, a jump back of more than 1 s, and the mission reset seams drop every hold. A smaller step back
  (time sync jitter) counts as a new frame. At most 32 objects are held at once.
- The detour is now installed on every compatible build. With no hold and `RemoteSmoothingMs = 0` (the default is 100) it only
  calls the original. A fault while reading an object turns both smoothing and holds off for the session.

## Unverified

- Whether Lua `Update` runs before or after the frame's object Simulate. The call-time write covers the
  first case, the post-Simulate write the second.
- Collision and AI read the same transform, so a held remote craft collides where it is displayed.
- No live co-op run yet.

Policy and tests: `include/remote_pose_hold_policy.h`, `tests/remote_pose_hold_policy_tests.cpp`.
