# Live game-state broadcast

OpenShim can send read-only snapshots to a spectator site's WebSocket receiver.
Enable it with `[Diagnostics] GameStateBroadcast = 1` and set
`GameStateBroadcastUrl` to the receiver URL. The URL stays empty and the feature
is off by default. For a public receiver, use `wss://` so game state and any
receiver-issued URL token travel over TLS. OpenShim does not provide the site,
receiver, viewer, or account/authentication service; those belong to the site.

The sender connects from a worker thread using the Windows WinHTTP WebSocket
client. It accepts `ws://` and `wss://` URLs, follows the system proxy settings,
validates TLS certificates through WinHTTP, enables the WebSocket keepalive, and
reconnects with a delay that grows from 1 to 30 seconds. A slow or unavailable
receiver does not make the game thread wait for network I/O. While it waits to
reconnect, the worker keeps taking snapshots off the queue (for the file below)
and counts the receiver's copy as dropped.

## File output

`[Diagnostics] GameStateBroadcastFile = 1` (default off) writes the same frames
to `logs\game_state_broadcast.jsonl`, one JSON frame per line. It works with or
without `GameStateBroadcastUrl`, so `GameStateBroadcast = 1` plus the file is
enough to record a match locally. The file is replaced at each game start and
begins with a `stream_start` line. When it reaches 64 MB it is moved to
`game_state_broadcast.jsonl.1` (replacing any older one) and a new file starts,
again with `stream_start`. A receiver outage does not lose frames from the
file; a connection attempt that hangs can still fill the queue, and those
drops show in `dropped_snapshots` as usual. If the file cannot be opened or
written, file output turns itself off and logs a warning.

## Checking a feed

`tools/game_state_receiver.py` (Python 3, standard library only) checks a feed:

```
python tools/game_state_receiver.py check logs/game_state_broadcast.jsonl
python tools/game_state_receiver.py check FILE --expect-view own_team
python tools/game_state_receiver.py serve --port 8765 --out received.jsonl
```

`check` makes sure every stream starts with `stream_start`, sequences increase,
views and object fields are well formed, `health` stays within 0..1, and an
`own_team` frame holds only `local_team` objects. `serve` is a small `ws://`
receiver on 127.0.0.1 for a local test (set
`GameStateBroadcastUrl = ws://127.0.0.1:8765/`); it writes what it receives to
`--out` and runs `check` on it when stopped with Ctrl+C or after `--duration`
seconds.

## Which teams are sent

- **Single player:** every team, sent at once.
- **Multiplayer:** only the local player's own team (the team of the player
  object, so not always team 1), sent at once. No enemy or neutral object is
  in the feed, so it cannot be used to see the other side. While the player
  object is unreadable (between lives, for example) the frames carry no
  objects.
- **Multiplayer full view:** with `GameStateBroadcastMultiplayerAllTeams = 1`
  every team is sent, but only after `GameStateBroadcastMultiplayerDelaySeconds`
  (30 to 600; anything lower is raised to 30, so a live all-teams feed cannot
  be configured). Frames are held in memory for the delay: 10 Hz up to a 30 s
  delay, then fewer frames (at most 300 held), with a cap on the objects held
  across them. A frame that would pass the cap is dropped and counted in
  `dropped_snapshots`.

The session test is the shared single-player gate (`IsSinglePlayerSession`);
when it cannot read the session it counts as multiplayer. A change of view or
delay, such as starting a multiplayer game after a single-player one, drops any
frames still held.

## Frames

OpenShim samples at 10 Hz and sends one JSON text frame per sample. Each snapshot is a complete sample
of the validated GameObject arena, limited to the teams above. Objects report their engine handle, actual
team, world position, forward direction, and RTTI class name. When readable they
also carry `odf` (the object's ODF name, for example `avtank`) and `health`
(the engine's health ratio, 0 to 1); either is left out when it cannot be read.
The frame carries `map`, the current mission's file name without `.bzn`, when
it is readable. Objects without a
readable live handle or finite transform are skipped. `tick_ms` is process
uptime in milliseconds; `sequence` increases once per sampled snapshot. A
viewer can match objects between frames by handle. Missing handles are absent
from the current sample; handles may eventually be reused after the engine's
handle sequence wraps.

Example snapshot frame:

```json
{"schema":"openshim.game_state","version":1,"sequence":14,"tick_ms":5012,"dropped_snapshots":0,"view":"all_teams","delay_ms":0,"map":"misn04","objects":[{"handle":1048579,"team":1,"position":[12.000,0.000,-7.000],"forward":[0.000,0.000,1.000],"class":".?AVcVehicle@@","odf":"avtank","health":0.750}]}
```

`view` is `all_teams` or `own_team`; an `own_team` frame also carries
`local_team` (0 when the player object is unreadable). `delay_ms` is how long
the frame was held before sending; `tick_ms` is always the time it was
sampled.

At the start of each connection, OpenShim sends a `stream_start` frame with the
same schema/version and the game process ID:

```json
{"schema":"openshim.game_state","version":1,"kind":"stream_start","pid":1234,"map":"misn04"}
```

The game thread copies values into a bounded queue; a background worker formats
and sends the frames. If the receiver is slower than the game, the oldest
queued snapshot is dropped. A disconnected sample is also dropped. The next
snapshot reports the cumulative `dropped_snapshots` count, and sequence gaps
show snapshots that did not arrive.

This is a position stream, not a deterministic simulation API. It omits many
gameplay variables, terrain, interpolation state, and Ogre-rendered pose. The
forward vector comes from the object's engine transform. The class value is an
RTTI name; use `odf` for the unit's ODF name. `map`, `odf` and `health` were
added within version 1, so a receiver should treat them as optional. The receiver should treat this
data as public to anyone with access to its endpoint URL.
