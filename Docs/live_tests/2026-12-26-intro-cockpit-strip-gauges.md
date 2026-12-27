# 1998 intro cockpit: strip under the console, smooth gauge edges

- **Result:** Pass. The black strip under the centre screen is now dark console metal, and the hull and ammo gauges have smooth edges with anti-aliasing off. No shader or material errors in the Ogre log.
- **Setup:** scene `film_test.lua` in `tools/intro_cockpit/game`, three runs: 1600x900, 2560x1080, and 1600x900 with `/renderer:dx9`. Compared with a frame of the build before.
- **Not covered:** hull above 70% on the new edges, other resolutions, `HdrPipeline` on.
- **PR, test mission:** see the commit that added this file, `film_test.lua`
