# Opt-In PBR (ORM) Object Materials in DX11 Enhanced

OpenShim's DX11 Enhanced renderer supports opt-in per-texel metallic/roughness/AO shading on object materials inheriting `BZBase` (issue #1976). Existing legacy materials are completely untouched unless a material explicitly sets `$pbr "1"`.

## Channel Packing and Colour Space

| Texture alias | Space | Channels | Notes |
|---|---|---|---|
| `OrmMap` | **Linear** (no sRGB) | **R** = Ambient Occlusion, **G** = Perceptual Roughness, **B** = Metallic | Required when `$pbr "1"`. Default neutral texture: `openshim_orm_default.dds` (`1.0, 0.5, 0.0`). |
| `DiffuseMap` | **sRGB** | RGB = diffuse/base colour, A = alpha | Used by Classic, DX9, stock Redux, and Enhanced when `$pbrBaseColor "0"`. |
| `PbrAlbedoMap` | **sRGB** | RGB = clean PBR base colour (no baked AO or metal shading), A = alpha | Optional. Used by DX11 Enhanced when `$pbr "1"` and `$pbrBaseColor "1"`, letting one material serve both Classic/DX9 and Enhanced PBR. |
| `NormalMap` | **Linear** | Tangent-space normal (DirectX / Y-down convention) | Same as legacy `BZBase`. |
| `SpecularMap` | **Linear** | Legacy specular | Ignored by DX11 Enhanced when `$pbr "1"`; still used by Classic, DX9, and stock Redux. |
| `EmissiveMap` | **sRGB** | RGB = emissive glow | Same as legacy `BZBase`. |

### Packing Tips
- Export `OrmMap` as linear data (BC7 or uncompressed RGBA8 recommended; avoid DXT1 on dark metals/AO if banding shows).
- Keep roughness in `[0.05, 0.95]` (`0.1` = polished metal/glass, `0.3–0.5` = satin/painted armour, `0.7–0.9` = matte rubber/cloth). The shader clamps to `[0.045, 0.95]` and applies geometric normal-variance specular antialiasing.
- Use binary or near-binary metallic (`0.0` for paint/rubber/glass/plastic, `1.0` for bare steel/brass/copper/chrome); reserve intermediate values only for thin wear transitions.
- When using `PbrAlbedoMap`, keep metallic texels at their physical F0 reflectance (roughly 0.55–0.95 sRGB for steel/brass/aluminium) and omit baked AO (AO comes from `OrmMap.r`).

## Material Examples

### 1. Single Base Colour (Shared with Classic / DX9)
```ogre
import * from "BZBase.material"

material my_unit00 : BZBase
{
    set_texture_alias DiffuseMap  my_unit_d.dds
    set_texture_alias NormalMap   my_unit_n.dds
    set_texture_alias SpecularMap my_unit_s.dds
    set_texture_alias EmissiveMap my_unit_e.dds
    set_texture_alias OrmMap      my_unit_orm.dds

    set $pbr "1"
}
```

### 2. Separate Clean PBR Base Colour + Baked Classic Diffuse
```ogre
import * from "BZBase.material"

material my_grizzly00 : BZBase
{
    // Classic, DX9, and stock Redux (without OpenShim) use these four maps:
    set_texture_alias DiffuseMap   my_grizzly_classic_d.dds
    set_texture_alias NormalMap    my_grizzly_n.dds
    set_texture_alias SpecularMap  my_grizzly_s.dds
    set_texture_alias EmissiveMap  my_grizzly_e.dds

    // DX11 Enhanced uses the ORM map and clean unbaked PBR base colour:
    set_texture_alias OrmMap       my_grizzly_orm.dds
    set_texture_alias PbrAlbedoMap my_grizzly_albedo.dds

    set $pbr "1"
    set $pbrBaseColor "1"
}
```

## Compatibility & Runtime Behaviour

- **Stock Redux (without OpenShim), Classic, and DX9**: Stock `BZBase.material` has no `OrmMap`/`PbrAlbedoMap` aliases and no `$pbr`/`$pbrBaseColor` variables, so Ogre ignores them quietly and renders the material with its `DiffuseMap`/`NormalMap`/`SpecularMap`/`EmissiveMap` maps with no log errors.
- **Weathering & Team Paint**: Rain, snow, dust, SSAO, shadows, fog, and single-player / co-op team paint layer on top of the per-texel ORM values. Team paint lowers metalness where the paint mask covers; snow and dust layer as dielectric coats on top of bare metal.
- **LOD Tiers (Medium / Low)**: Enhanced Medium (250 m) and Low (300 m) tiers keep reading `OrmMap` and `PbrAlbedoMap` with matched hemisphere reflection scaling so metallic materials do not pop at LOD boundaries.
