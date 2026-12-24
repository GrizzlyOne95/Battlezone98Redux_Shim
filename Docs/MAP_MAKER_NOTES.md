# Notes for map makers

Stock Redux behaviour that affects maps. These need no OpenShim.

## Material names in the TRN: quote them to keep their case

The TRN reader converts **unquoted** values to capitals, but copies text inside
double quotes unchanged. Material lookups match case, so a lower-case sky or
cloud material is only found when its name is quoted (#1588):

| TRN line | Result (stock Redux, cloud texture) |
|---|---|
| `Texture0 = t1246014x2.map` | Looked up as `T1246014X2.MAP`: not found. `BZLogger.txt` repeats the missing name thousands of times a minute and DX11 may report a material "without both vertex and fragment shaders" |
| `Texture0 = "t1246014x2.map"` | Found |

- This applies to the sky, sun, cloud, animated-sky, star-list and tile texture
  names. Only the cloud case was tested in game; the others are read by the
  same code.
- Names are limited to 15 characters.
- The `[Atlases]` material name is capitalised a second time, so quotes do not
  help there: name that material in capitals.
- Stock maps use capitals throughout, which is why they never show this.
  Capital names also work, so either quote the name or declare the material in
  capitals.

## Name and text limits

| What | Limit | Past it |
|---|---|---|
| Effect, render and particle ODF file name, with `.odf` | 15 characters (13 without OpenShim) | The file loads as empty, with no message |
| Object label (`SetLabel`, or in the BZN) | 39 characters | Stock crashes when saving; OpenShim saves the first 39 |
| Material name in a sprite table (`.st`, `.sta`) | 15 characters | Stock crashes; OpenShim uses the first 15 |
| Line in a sprite table | 1023 characters | Stock never finishes loading; OpenShim ignores the rest |

Two more traps for players without OpenShim: end an `.aip` file with a line
break and close every `/* */` in it, or loading freezes; and use `//` in ODF
files, because stock ends a `/* */` comment at the first `*` or `/` inside it.

## `Time` in the TRN: no leading zero

Write `Time=900` for nine in the morning. Redux reads `Time=0900` as octal,
which gives 0: units are lit as at night. Existing maps keep that look;
`[Fixes] MapTimeDecimal = 1` in `openshim.ini` reads the number as written.
