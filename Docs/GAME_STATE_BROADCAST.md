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
receiver does not make the game thread wait for network I/O.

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
team, world position, forward direction, and RTTI class name. Objects without a
readable live handle or finite transform are skipped. `tick_ms` is process
uptime in milliseconds; `sequence` increases once per sampled snapshot. A
viewer can match objects between frames by handle. Missing handles are absent
from the current sample; handles may eventually be reused after the engine's
handle sequence wraps.

Example snapshot frame:

```json
{"schema":"openshim.game_state","version":1,"sequence":14,"tick_ms":5012,"dropped_snapshots":0,"view":"all_teams","delay_ms":0,"objects":[{"handle":1048579,"team":1,"position":[12.000,0.000,-7.000],"forward":[0.000,0.000,1.000],"class":".?AVcVehicle@@"}]}
```

`view` is `all_teams` or `own_team`; an `own_team` frame also carries
`local_team` (0 when the player object is unreadable). `delay_ms` is how long
the frame was held before sending; `tick_ms` is always the time it was
sampled.

At the start of each connection, OpenShim sends a `stream_start` frame with the
same schema/version and the game process ID:

```json
{"schema":"openshim.game_state","version":1,"kind":"stream_start","pid":1234}
```

The game thread copies values into a bounded queue; a background worker formats
and sends the frames. If the receiver is slower than the game, the oldest
queued snapshot is dropped. A disconnected sample is also dropped. The next
snapshot reports the cumulative `dropped_snapshots` count, and sequence gaps
show snapshots that did not arrive.

This is a position stream, not a deterministic simulation API. It omits many
gameplay variables, terrain, interpolation state, and Ogre-rendered pose. The
forward vector comes from the object's engine transform. The class value is an
RTTI name and may not match an ODF filename. The receiver should treat this
data as public to anyone with access to its endpoint URL.
