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

OpenShim sends one JSON text frame at 10 Hz. Each snapshot is a complete sample
of the validated GameObject arena. Objects report their engine handle, actual
team, world position, forward direction, and RTTI class name. Objects without a
readable live handle or finite transform are skipped. `tick_ms` is process
uptime in milliseconds; `sequence` increases once per sampled snapshot. A
viewer can match objects between frames by handle. Missing handles are absent
from the current sample; handles may eventually be reused after the engine's
handle sequence wraps.

Example snapshot frame:

```json
{"schema":"openshim.game_state","version":1,"sequence":14,"tick_ms":5012,"dropped_snapshots":0,"objects":[{"handle":1048579,"team":1,"position":[12.000,0.000,-7.000],"forward":[0.000,0.000,1.000],"class":".?AVcVehicle@@"}]}
```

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
