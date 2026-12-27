# 1998 intro cockpit: radar terrain fills the dish

- **Result:** Pass. The terrain mesh reaches the dish's rim all round, also while driving and turning, and is cut at the rim. Contacts, range and cone look as before. The static covers the dish after a hit and the mesh comes back. With the dash off the stock radar is unchanged. With the new addresses missing from `patches.json`, the log says it stands down and the stock grid is drawn.
- **Setup:** scenes in `tools/intro_cockpit/game`. Final build: `film_move.lua` at 2560x1080, `film_hit.lua` at 1600x900. The build before the single player gate: `film_hit.lua`, `film_test.lua` with `/renderer:dx9`, and `film_test.lua` with `IntroFilmCockpit=0`.
- **Not covered:** a multiplayer game (the stock grid should stay there), frame time in game, long radar ranges. High ground at the far edge rises past the rim and is cut, so the dish can look empty behind it.
- **PR, test mission:** #1919, `film_move.lua`, `film_hit.lua`, `film_test.lua`
