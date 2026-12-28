# Key Bindings action names (#1932)

GOG 2.2.301, DX11, 3840x2160 windowed in the background, shell driven with `reverse_engineering/Drive-BZRShell.ps1`.

| Feature | Result | Evidence and limits |
|---|---|---|
| Action names on Key Bindings pages 1-5 | PASS after fix | Text area widened by 38 units, ten long raw names given short display names; no action name is cut on any page. Long key values (mouse axes, editor chords) and the page 4 footer still ellipsize. |
