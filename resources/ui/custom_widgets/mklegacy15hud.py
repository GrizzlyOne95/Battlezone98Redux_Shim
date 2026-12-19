"""Extract the BZ 1.5 HUD art used by the Legacy 1.5 HUD option.

Reads the 1.5 install's ZFS archives and sprite table with the BZ98R Blender
toolkit's own ZFS reader and .map decoder, and writes:

  osh_l15_<sprite>.png    each HUD sprite, 4x supersampled with smooth edges
  legacy15hud_sprites.json  name -> texture, u, v, w, h for every HUD sprite

Usage:
  python mklegacy15hud.py --bz15 <1.5 install> --toolkit <BZ98RBlenderToolKit> [--out .]
"""
import argparse
import json
import os
import struct
import sys
import tempfile
import types

# Textures the 1.5 HUD draws from (hi-colour archive), and the sprite names
# the legacy HUD needs from each.
HUD_TEXTURES = ("scrncut", "radarhw", "radar4", "radar5", "radar6", "sprite_n")
HUD_ARCHIVE = "bzhw16.zfs"
SPRITE_TABLE = os.path.join("stock", "spritea.stb")
SPRITE_RECORD = 52  # name[32] texture[8] u v w h + two u16


def load_toolkit(toolkit):
    # The bz98tools package __init__ needs Blender; load its modules without it.
    pkg = types.ModuleType("bz98tools")
    pkg.__path__ = [os.path.join(toolkit, "bz98tools")]
    sys.modules["bz98tools"] = pkg
    from bz98tools.zfs_reader import ZFSReader
    from bz98tools.bzrmodelporter import bzportmodels
    return ZFSReader, bzportmodels


def read_sprite_table(path):
    data = open(path, "rb").read()
    sprites = {}
    for offset in range(0, len(data) - SPRITE_RECORD + 1, SPRITE_RECORD):
        name = data[offset:offset + 32].split(b"\0")[0].decode("latin1")
        texture = data[offset + 32:offset + 40].split(b"\0")[0].decode("latin1")
        u, v, w, h, extra0, extra1 = struct.unpack_from("<6H", data, offset + 40)
        if texture in HUD_TEXTURES:
            sprites[name] = {"texture": texture, "u": u, "v": v, "w": w, "h": h,
                            "extra": [extra0, extra1]}
    return sprites


# One PNG per sprite the legacy HUD draws (sprite id 0 + its own material).
# radar_right is radar_left mirrored, so it is not shipped separately.
# Hardpoint icons are indexed by class_id - 0x46 in this order; '*' is not a
# file-name character, so each ships under its file name.
SHIPPED_SPRITES = {
    "status_left": "status_left", "status_right": "status_right",
    "hull_bar": "hull_bar", "ammo_bar": "ammo_bar", "radar_left": "radar_left",
    "weapon_*": "weapon_any", "weapon_C": "weapon_c", "weapon_R": "weapon_r",
    "weapon_M": "weapon_m", "weapon_S": "weapon_s",
    # Command panel key caps (white caps; Redux's sprite_n has bare glyphs).
    "key_ALT": "key_alt", "key_SPC": "key_spc", "key_TAB": "key_tab",
    **{f"key_{d}": f"key_{d}" for d in range(10)},
}
SUPERSAMPLE = 4


# Plates get their silhouette smoothed; the bars keep 1-texel stripes and
# are only scaled.
SMOOTHED_SPRITES = ("status_left", "status_right", "radar_left")


def supersample(image, smooth):
    """4x the sprite with smooth silhouette edges, matching the smoothed plates.

    Colour is nearest-neighbour, so stripes and glyphs stay crisp; alpha is
    upscaled, blurred and sharpened back to a one-texel ramp, so the
    1.5 staircase outline becomes a smooth curve under bilinear filtering.
    """
    from PIL import Image, ImageFilter
    size = (image.width * SUPERSAMPLE, image.height * SUPERSAMPLE)
    rgb = image.convert("RGB").resize(size, Image.NEAREST)
    if not smooth:
        alpha = image.getchannel("A").resize(size, Image.NEAREST)
    else:
        alpha = image.getchannel("A").resize(size, Image.BILINEAR)
        alpha = alpha.filter(ImageFilter.GaussianBlur(SUPERSAMPLE * 1.1))
        alpha = alpha.point(lambda a: max(0, min(255, (a - 128) * 4 + 128)))
    out = rgb.convert("RGBA")
    out.putalpha(alpha)
    return out


class _NoPalette:
    # Hi-colour maps need no .act palette.
    def __getattr__(self, name):
        return lambda *args, **kwargs: None


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--bz15", required=True, help="BZ 1.5 install folder")
    parser.add_argument("--toolkit", required=True, help="BZ98RBlenderToolKit checkout")
    parser.add_argument("--out", default=os.path.dirname(os.path.abspath(__file__)))
    args = parser.parse_args()

    from PIL import Image
    ZFSReader, bp = load_toolkit(args.toolkit)
    reader = ZFSReader(os.path.join(args.bz15, HUD_ARCHIVE))
    reader.open()
    sizes = {}
    atlases = {}
    with tempfile.TemporaryDirectory() as work:
        for texture in HUD_TEXTURES:
            reader.extract(texture + ".map", work)
            bzmap = bp.BZMap()
            with open(os.path.join(work, texture + ".map"), "rb") as stream:
                bp.BZMapSerializer().deserialize(stream, bzmap)
            width, height, rgba = bp._bzmap_to_rgba_bytes(bzmap, _NoPalette(), map_dir=work)
            if rgba is None:
                raise SystemExit(f"{texture}.map did not decode")
            atlases[texture] = Image.frombytes("RGBA", (width, height), bytes(rgba))
            sizes[texture] = [width, height]
    reader.close()

    sprites = read_sprite_table(os.path.join(args.bz15, SPRITE_TABLE))
    for name, file_name in SHIPPED_SPRITES.items():
        s = sprites[name]
        crop = atlases[s["texture"]].crop((s["u"], s["v"], s["u"] + s["w"], s["v"] + s["h"]))
        supersample(crop, name in SMOOTHED_SPRITES).save(os.path.join(args.out, f"osh_l15_{file_name}.png"))
    with open(os.path.join(args.out, "legacy15hud_sprites.json"), "w", newline="\n") as out:
        json.dump({"textures": sizes, "sprites": sprites}, out, indent=1, sort_keys=True)
        out.write("\n")
    print(f"{len(sizes)} textures, {len(sprites)} sprites -> {args.out}")


if __name__ == "__main__":
    main()
