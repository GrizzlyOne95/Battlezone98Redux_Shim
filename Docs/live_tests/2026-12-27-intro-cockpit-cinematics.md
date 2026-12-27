# 1998 intro cockpit: hidden in cinematics

- **Result:** Pass. A scripted camera hides the dash and the cockpit view brings it back, both on the exact frame of the cut (91 frames in a row captured, one cut each way). The build before showed the dash over every scripted shot in the same scene.
- **Setup:** co-op instance 3 (GOG files), `alyard` with the scene below switching every 2 s, `IntroFilmCockpit=1`, DLL `C2027A41E735`, one run each of old and new build.
- **Not covered:** chase and satellite views, the cockpit switched off (unit test only), a real campaign cinematic, a multiplayer game, DX9.
- **PR, test mission:** #PRNUM, `tools/intro_cockpit/game/film_camera.lua`
