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
