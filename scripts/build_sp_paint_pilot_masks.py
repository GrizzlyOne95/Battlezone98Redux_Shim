#!/usr/bin/env python3
"""Build hand-authored BC4 suit masks for the stock pilots.

Produces 512x512 BC4 (ATI1) masks with full mipmaps in
resources/renderer/enhanced/:
  - openshim_paint_aspilo.dds  (NSDF aspilo1)
  - openshim_paint_bdspilo.dds (Black Dog bspilo1, shared by bspilo & bsheav)
  - openshim_paint_sspilo.dds  (Soviet sspilo & sspilo2)
  - openshim_paint_cspilo.dds  (CRA cspilo & cspilo2)

Masks cover the spacesuit only — excluding visors, gear/packs, gloves, vents,
weapons, and emissive lamps.

Usage:
  python scripts/build_sp_paint_pilot_masks.py \
      --game-dir "<Battlezone 98 Redux>" [--preview-dir "<dir>"]
"""

import argparse
import io
import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

REPO = Path(__file__).resolve().parent.parent
PAYLOAD = REPO / "resources" / "renderer" / "enhanced"
MASK_SIZE = 512

DDSD_CAPS, DDSD_HEIGHT, DDSD_WIDTH, DDSD_PIXELFORMAT = 0x1, 0x2, 0x4, 0x1000
DDSD_MIPMAPCOUNT, DDSD_LINEARSIZE = 0x20000, 0x80000
DDPF_FOURCC = 0x4
DDSCAPS_COMPLEX, DDSCAPS_TEXTURE, DDSCAPS_MIPMAP = 0x8, 0x1000, 0x400000


def dds_header(width: int, height: int, mips: int, top_size: int, fourcc: bytes) -> bytes:
    flags = DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PIXELFORMAT | DDSD_LINEARSIZE
    caps = DDSCAPS_TEXTURE
    if mips > 1:
        flags |= DDSD_MIPMAPCOUNT
        caps |= DDSCAPS_COMPLEX | DDSCAPS_MIPMAP
    pf = struct.pack("<II4s5I", 32, DDPF_FOURCC, fourcc, 0, 0, 0, 0, 0)
    header = struct.pack("<7I", 124, flags, height, width, top_size, 0, mips) + b"\0" * 44
    header += pf + struct.pack("<5I", caps, 0, 0, 0, 0)
    assert len(header) == 124
    return b"DDS " + header


def mask_to_bc4_dds(mask_l: Image.Image) -> bytes:
    """Encode an 8-bit L mask (512x512) into BC4 (ATI1) DDS with full mipmaps.

    Uses Pillow's DXT5 encoder on RGBA(0,0,0,mask) and extracts the first 8 bytes
    (the alpha block, bit-identical to BC4) of every 16-byte DXT5 block.
    """
    w, h = mask_l.size
    mips_data = bytearray()
    mip_count = 0
    cur = mask_l
    while True:
        cw, ch = cur.size
        zero = Image.new("L", (cw, ch), 0)
        rgba = Image.merge("RGBA", (zero, zero, zero, cur))
        buf = io.BytesIO()
        rgba.save(buf, format="DDS", pixel_format="DXT5")
        raw = buf.getvalue()
        blocks = max(1, (cw + 3) // 4) * max(1, (ch + 3) // 4)
        level = raw[128 : 128 + blocks * 16]
        for i in range(0, len(level), 16):
            mips_data += level[i : i + 8]
        mip_count += 1
        if cw == 1 and ch == 1:
            break
        cur = cur.resize((max(1, cw // 2), max(1, ch // 2)), Image.Resampling.LANCZOS)
    top_size = max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * 8
    return dds_header(w, h, mip_count, top_size, b"ATI1") + bytes(mips_data)


def pt(x: float, y: float) -> tuple[int, int]:
    return (int(round(x * MASK_SIZE)), int(round(y * MASK_SIZE)))


def rect(x0: float, y0: float, x1: float, y1: float) -> list[int]:
    return [int(round(x0 * MASK_SIZE)), int(round(y0 * MASK_SIZE)),
            int(round(x1 * MASK_SIZE)), int(round(y1 * MASK_SIZE))]


def subtract_emissive(mask: Image.Image, emissive_path: Path | None) -> Image.Image:
    if not emissive_path or not emissive_path.exists():
        return mask
    em = Image.open(emissive_path).convert("RGB").resize(mask.size, Image.Resampling.LANCZOS)
    em_arr = np.asarray(em, dtype=np.float32).max(axis=2) / 255.0
    lamps = np.clip((em_arr - 0.04) / 0.08, 0.0, 1.0)
    lamps_img = Image.fromarray((lamps * 255.0).astype(np.uint8), "L").filter(ImageFilter.MaxFilter(3))
    m_arr = np.asarray(mask, dtype=np.float32) * (1.0 - np.asarray(lamps_img, dtype=np.float32) / 255.0)
    return Image.fromarray(np.clip(np.rint(m_arr), 0, 255).astype(np.uint8), "L")


def build_nsdf_bd_mask(diffuse_path: Path, emissive_path: Path | None) -> Image.Image:
    """Hand-authored suit mask for aspilo_D.dds / bdspilo_D.dds (identical UVs)."""
    m = Image.new("L", (MASK_SIZE, MASK_SIZE), 0)
    d = ImageDraw.Draw(m)

    # Thigh / upper leg panels (top center)
    d.rectangle(rect(0.352, 0.005, 0.560, 0.222), fill=255)
    d.rectangle(rect(0.566, 0.005, 0.784, 0.222), fill=255)

    # Suit collar / neck guard
    d.polygon([pt(0.575, 0.29), pt(0.72, 0.255), pt(0.75, 0.305),
               pt(0.68, 0.375), pt(0.575, 0.345)], fill=255)

    # Ribbed lower leg / sleeve panels (bottom left), excluding the boot sole
    d.rectangle(rect(0.002, 0.680, 0.224, 0.995), fill=255)
    d.rectangle(rect(0.229, 0.680, 0.450, 0.995), fill=255)
    d.ellipse(rect(0.198, 0.650, 0.256, 0.765), fill=0)

    # Torso front (center)
    d.polygon([pt(0.425, 0.585), pt(0.505, 0.525), pt(0.640, 0.525),
               pt(0.720, 0.585), pt(0.695, 0.742), pt(0.455, 0.742)], fill=255)

    # Torso back (bottom right)
    d.polygon([pt(0.715, 0.835), pt(0.775, 0.768), pt(0.925, 0.768),
               pt(0.992, 0.835), pt(0.960, 0.985), pt(0.752, 0.985)], fill=255)

    # Sleeve / shoulder wrap (left-middle, excluding backpack & gloves)
    d.polygon([pt(0.200, 0.112), pt(0.285, 0.115), pt(0.335, 0.165),
               pt(0.368, 0.225), pt(0.355, 0.435), pt(0.270, 0.545),
               pt(0.185, 0.470), pt(0.185, 0.200)], fill=255)

    # Helmet shell ONLY (bottom center), excluding the purple visor completely
    d.polygon([pt(0.570, 0.755), pt(0.588, 0.758), pt(0.592, 0.862),
               pt(0.724, 0.868), pt(0.732, 0.985), pt(0.455, 0.985),
               pt(0.455, 0.962), pt(0.522, 0.908), pt(0.556, 0.835)], fill=255)

    # Explicitly zero out visor regions so no purple glass gets painted
    d.polygon([pt(0.445, 0.810), pt(0.555, 0.810), pt(0.568, 0.885),
               pt(0.505, 0.955), pt(0.445, 0.955)], fill=0)
    d.polygon([pt(0.582, 0.752), pt(0.735, 0.752), pt(0.735, 0.866),
               pt(0.585, 0.862)], fill=0)

    # Soften mask edge slightly (1 px) and cut out emissive lamps
    m = m.filter(ImageFilter.GaussianBlur(1.0))
    return subtract_emissive(m, emissive_path)


def build_soviet_cra_mask(diffuse_path: Path, has_chest_emblem: bool) -> Image.Image:
    """Hand-authored suit mask for sspilo_D.dds / cspilo_D.dds (identical UVs)."""
    src = Image.open(diffuse_path).convert("RGB").resize((MASK_SIZE, MASK_SIZE), Image.Resampling.LANCZOS)
    arr = np.asarray(src, dtype=np.float32) / 255.0

    # Start from all non-black suit pixels (background is pure black on both)
    val = arr.max(axis=2)
    base = np.clip((val - 0.04) / 0.06, 0.0, 1.0)
    m = Image.fromarray((base * 255.0).astype(np.uint8), "L")
    d = ImageDraw.Draw(m)

    # Exclude bluish-grey helmet visor / lens spheres
    d.ellipse(rect(0.292, 0.848, 0.386, 0.946), fill=0)
    d.ellipse(rect(0.595, 0.835, 0.668, 0.908), fill=0)

    # Exclude yellow radiator / gear vents
    d.rectangle(rect(0.440, 0.000, 0.548, 0.078), fill=0)
    d.rectangle(rect(0.025, 0.785, 0.102, 0.855), fill=0)

    # Exclude grey mechanical pack / rifle receiver hardware at bottom center
    d.rectangle(rect(0.522, 0.785, 0.602, 0.888), fill=0)
    d.rectangle(rect(0.368, 0.860, 0.668, 0.998), fill=0)
    # Exclude small dark boot sole / connector at bottom right
    d.rectangle(rect(0.818, 0.945, 0.880, 0.998), fill=0)

    # Exclude faction insignia / star emblems so logos stay intact
    d.polygon([pt(0.722, 0.120), pt(0.822, 0.120), pt(0.822, 0.242), pt(0.722, 0.242)], fill=0)  # shoulder star badge
    if has_chest_emblem:
        d.ellipse(rect(0.335, 0.055, 0.430, 0.205), fill=0)  # upper oval emblem (CRA star)
        d.ellipse(rect(0.460, 0.678, 0.545, 0.768), fill=0)  # chest 5-star emblem (CRA)
    d.rectangle(rect(0.135, 0.175, 0.185, 0.305), fill=0)  # vertical white/gold stripe on torso

    m = m.filter(ImageFilter.GaussianBlur(1.0))
    return m


def save_preview(diffuse_path: Path, mask: Image.Image, out_path: Path) -> None:
    src = np.asarray(
        Image.open(diffuse_path).convert("RGB").resize((MASK_SIZE, MASK_SIZE), Image.Resampling.LANCZOS),
        dtype=np.float32,
    )
    w = np.asarray(mask, dtype=np.float32)[..., None] / 255.0
    tint = np.array([40.0, 220.0, 80.0], dtype=np.float32)
    blended = src * (1.0 - 0.55 * w) + tint * (0.55 * w)
    Image.fromarray(np.clip(blended, 0, 255).astype(np.uint8), "RGB").save(out_path)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--game-dir", required=True, type=Path)
    ap.add_argument("--preview-dir", type=Path, default=None)
    args = ap.parse_args()

    tex = args.game_dir / "BZ_ASSETS" / "pc" / "textures"
    jobs = [
        ("openshim_paint_aspilo.dds", tex / "DIFF" / "aspilo_D.dds", tex / "EMIS" / "aspilo_E.dds", "nsdf"),
        ("openshim_paint_bdspilo.dds", tex / "TRO" / "DIFF" / "bdspilo_D.dds", tex / "TRO" / "EMIS" / "bdspilo_E.dds", "nsdf"),
        ("openshim_paint_sspilo.dds", tex / "DIFF" / "sspilo_D.dds", None, "soviet"),
        ("openshim_paint_cspilo.dds", tex / "TRO" / "DIFF" / "cspilo_D.dds", None, "cra"),
    ]
    if args.preview_dir:
        args.preview_dir.mkdir(parents=True, exist_ok=True)

    for out_name, diff_path, emis_path, kind in jobs:
        if kind == "nsdf":
            mask = build_nsdf_bd_mask(diff_path, emis_path)
        else:
            mask = build_soviet_cra_mask(diff_path, has_chest_emblem=(kind == "cra"))
        dds = mask_to_bc4_dds(mask)
        out_path = PAYLOAD / out_name
        out_path.write_bytes(dds)
        print(f"wrote {out_path.relative_to(REPO)} ({len(dds) / 1024:.1f} KB)")
        if args.preview_dir:
            save_preview(diff_path, mask, args.preview_dir / f"{out_name}.png")
    return 0


if __name__ == "__main__":
    sys.exit(main())
