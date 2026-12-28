# Olympian supply depot `obolsu` (Resurgence pack)

- **Result:** Pass. The ammo drum turns on a `supplydepot` without a power plant (about one pod every 3 seconds, as planned). It refills 50 ammo per second at 31 m and 45 m and nothing at 75 m, the same as the stock `absupp` beside it. The Olympian constructor builds it for 5 scrap. AI tanks ordered through it from five sides drive around it, up to 1 second slower than around the smaller `absupp`; tanks standing on its deck drive off. It breaks apart when destroyed.
- **Setup:** GOG2, background runs on a flat Mars map with scripted probes: looks, ammo and drops in DX11; construction, AI driving and destruction in DX9; one load of the installed playground map in DX11. In the DX11 run the constructor built nothing because the probe had no scrap limit; the DX9 run set one. `winmm.dll` 4cdda5dff621, `plugins\openshim.dll` e02e9757253e.
- **Not covered:** OpenGL, multiplayer, slopes, a player driving into it.
- **PR, test mission:** local mod content, no PR; probe maps are kept with the model
