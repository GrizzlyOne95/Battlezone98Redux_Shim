#!/usr/bin/env python3
"""Build tiling 4-channel palette weight DDS textures for OpenShim player paint.

Each pattern texture is stored as uncompressed 256x256 A8R8G8B8 (BGRA) with full
mipmaps: R, G, B, A hold the weights of palette colours 0..3 (summing to 1.0 at
every texel and mip level). Storing per-channel weights instead of a 1D index
avoids false-colour interpolation halos under bilinear filtering and mipmapping,
and keeping it uncompressed avoids DXT RGB-line artifacts where 3+ colours meet.

Patterns generated:
  - openshim_pattern_camo.dds      (Digital camo from CR Tools/Assets/cr_team_camo.png)
  - openshim_pattern_woodland.dds  (Organic rounded woodland blotches, seamless)
  - openshim_pattern_splinter.dds  (Angular geometric splinter camo, seamless)
  - openshim_pattern_tiger.dds     (Directional tiger-stripe camo, seamless)

Usage:
  python scripts/build_sp_paint_patterns.py \
      --cr-dir "<Campaign-Reimagined>" [--preview-dir "<dir>"] [--check]
"""

import argparse
import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image

REPO = Path(__file__).resolve().parent.parent
PAYLOAD = REPO / "resources" / "renderer" / "enhanced"
PATTERN_SIZE = 256

DDSD_CAPS, DDSD_HEIGHT, DDSD_WIDTH, DDSD_PIXELFORMAT = 0x1, 0x2, 0x4, 0x1000
DDSD_PITCH, DDSD_MIPMAPCOUNT = 0x8, 0x20000
DDPF_RGB, DDPF_ALPHAPIXELS = 0x40, 0x1
DDSCAPS_COMPLEX, DDSCAPS_TEXTURE, DDSCAPS_MIPMAP = 0x8, 0x1000, 0x400000


def write_bgra_dds_mips(rgba_array: np.ndarray) -> bytes:
    """Write a float32 [H, W, 4] RGBA weight image (0..1) as A8R8G8B8 DDS with full mips."""
    h, w, _ = rgba_array.shape
    mips = []
    cur = rgba_array.astype(np.float32)
    while True:
        q = np.clip(np.rint(cur * 255.0), 0, 255).astype(np.uint8)
        bgra = np.empty_like(q)
        bgra[..., 0] = q[..., 2]
        bgra[..., 1] = q[..., 1]
        bgra[..., 2] = q[..., 0]
        bgra[..., 3] = q[..., 3]
        mips.append(bgra.tobytes())
        if cur.shape[0] == 1 and cur.shape[1] == 1:
            break
        nh = max(1, cur.shape[0] // 2)
        nw = max(1, cur.shape[1] // 2)
        cur = cur.reshape(nh, cur.shape[0] // nh, nw, cur.shape[1] // nw, 4).mean(axis=(1, 3))

    flags = DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PIXELFORMAT | DDSD_PITCH | DDSD_MIPMAPCOUNT
    caps = DDSCAPS_TEXTURE | DDSCAPS_COMPLEX | DDSCAPS_MIPMAP
    pf = struct.pack(
        "<II4s5I",
        32,
        DDPF_RGB | DDPF_ALPHAPIXELS,
        b"\0" * 4,
        32,
        0x00FF0000,
        0x0000FF00,
        0x000000FF,
        0xFF000000,
    )
    header = struct.pack("<7I", 124, flags, h, w, w * 4, 0, len(mips)) + b"\0" * 44
    header += pf + struct.pack("<5I", caps, 0, 0, 0, 0)
    assert len(header) == 124
    return b"DDS " + header + b"".join(mips)


def periodic_fbm(size: int, seed: int, octaves: list[tuple[int, int, float]]) -> np.ndarray:
    """Seamlessly-tiling 2D value/Fourier noise on [0, size) x [0, size)."""
    rng = np.random.default_rng(seed)
    # Build in frequency domain for guaranteed exact periodicity
    spec = np.zeros((size, size), dtype=np.complex64)
    for fx_max, fy_max, amp in octaves:
        for ky in range(-fy_max, fy_max + 1):
            for kx in range(-fx_max, fx_max + 1):
                if kx == 0 and ky == 0:
                    continue
                r = np.hypot(kx / max(fx_max, 1), ky / max(fy_max, 1))
                if r <= 1.0:
                    phase = rng.uniform(0, 2 * np.pi)
                    mag = amp * rng.uniform(0.5, 1.0) / (0.35 + r)
                    spec[ky % size, kx % size] += mag * np.exp(1j * phase)
    field = np.fft.ifft2(spec).real.astype(np.float32)
    field -= field.min()
    field /= max(float(field.max()), 1e-6)
    return field


def labels_to_weights(labels: np.ndarray, supersample: int = 2) -> np.ndarray:
    """Convert integer [H, W] labels in {0,1,2,3} to anti-aliased [PATTERN_SIZE, PATTERN_SIZE, 4] weights."""
    h, w = labels.shape
    w4 = np.zeros((h, w, 4), dtype=np.float32)
    for k in range(4):
        w4[..., k] = (labels == k).astype(np.float32)
    if h == PATTERN_SIZE and w == PATTERN_SIZE:
        return w4
    out = np.zeros((PATTERN_SIZE, PATTERN_SIZE, 4), dtype=np.float32)
    for k in range(4):
        ch = Image.fromarray((w4[..., k] * 255.0).astype(np.uint8), "L")
        ch = ch.resize((PATTERN_SIZE, PATTERN_SIZE), Image.Resampling.BOX)
        out[..., k] = np.asarray(ch, dtype=np.float32) / 255.0
    out /= np.maximum(out.sum(axis=2, keepdims=True), 1e-6)
    return out


def build_digital_camo(cr_dir: Path) -> np.ndarray:
    src_path = cr_dir / "Tools" / "Assets" / "cr_team_camo.png"
    img = Image.open(src_path).convert("RGB")
    arr = np.asarray(img, dtype=np.float32)
    flat = arr.reshape(-1, 3)

    centers = np.array(
        [[11.0, 35.0, 19.0], [36.0, 44.0, 39.0], [52.0, 75.0, 38.0], [79.0, 100.0, 55.0]],
        dtype=np.float32,
    )
    for _ in range(15):
        d = ((flat[:, None, :] - centers[None, :, :]) ** 2).sum(axis=2)
        labels = d.argmin(axis=1)
        for k in range(4):
            centers[k] = flat[labels == k].mean(axis=0)
    lum = centers @ np.array([0.2126, 0.7152, 0.0722], dtype=np.float32)
    centers = centers[np.argsort(lum)]

    d = ((flat[:, None, :] - centers[None, :, :]) ** 2).sum(axis=2)
    labels = d.argmin(axis=1).reshape(arr.shape[0], arr.shape[1])
    return labels_to_weights(labels)


def build_woodland_camo() -> np.ndarray:
    """Organic rounded 4-colour woodland camo blotches (seamless)."""
    n = PATTERN_SIZE * 2
    # Domain-warped periodic FBM for authentic organic shapes
    wx = periodic_fbm(n, 101, [(3, 3, 1.0), (6, 6, 0.45)])
    wy = periodic_fbm(n, 202, [(3, 3, 1.0), (6, 6, 0.45)])
    f1 = periodic_fbm(n, 303, [(4, 4, 1.0), (8, 8, 0.35)])
    f2 = periodic_fbm(n, 404, [(5, 5, 1.0), (10, 10, 0.30)])
    f3 = periodic_fbm(n, 505, [(3, 3, 1.0), (7, 7, 0.40)])

    yy, xx = np.mgrid[0:n, 0:n]
    sx = (xx + np.rint((wx - 0.5) * 42).astype(np.int32)) % n
    sy = (yy + np.rint((wy - 0.5) * 42).astype(np.int32)) % n
    b1 = f1[sy, sx]
    b2 = f2[sy, sx]
    b3 = f3[sy, sx]

    # Layer blotches: base = 2 (mid), large dark = 0, shadow accent = 1, light = 3
    labels = np.full((n, n), 2, dtype=np.int32)
    labels[b1 > 0.52] = 0
    labels[b2 > 0.62] = 3
    labels[b3 > 0.68] = 1
    return labels_to_weights(labels)


def build_splinter_camo() -> np.ndarray:
    """Sharp geometric angular splinter camo (seamless periodic Voronoi)."""
    n = PATTERN_SIZE * 2
    rng = np.random.default_rng(707)
    num_sites = 52
    pts = rng.uniform(0.0, 1.0, size=(num_sites, 2)).astype(np.float32)
    # Assign balanced 4-colour classes to cells
    classes = np.array([k % 4 for k in range(num_sites)], dtype=np.int32)
    rng.shuffle(classes)

    # Anisotropic metric (slightly elongated diagonal shards)
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float32) / n
    best_d = np.full((n, n), 1e9, dtype=np.float32)
    labels = np.zeros((n, n), dtype=np.int32)
    cos_a, sin_a = np.cos(0.45), np.sin(0.45)
    for i in range(num_sites):
        dx = xx - pts[i, 0]
        dy = yy - pts[i, 1]
        # Periodic wrap to [-0.5, 0.5]
        dx -= np.rint(dx)
        dy -= np.rint(dy)
        rx = dx * cos_a - dy * sin_a
        ry = dx * sin_a + dy * cos_a
        # L1/L2 blend gives crisp straight-edged polygonal splinters
        d = np.hypot(rx * 1.45, ry * 0.72)
        mask = d < best_d
        best_d[mask] = d[mask]
        labels[mask] = classes[i]
    return labels_to_weights(labels)


def build_tiger_camo() -> np.ndarray:
    """Directional wavy tiger-stripe camo (seamless)."""
    n = PATTERN_SIZE * 2
    # Stretched frequency bands: low freq horizontally, high freq vertically
    warp = periodic_fbm(n, 808, [(3, 3, 1.0), (6, 6, 0.45)])
    stripes_a = periodic_fbm(n, 909, [(3, 14, 1.0), (6, 22, 0.35)])
    stripes_b = periodic_fbm(n, 1010, [(2, 11, 1.0), (5, 18, 0.35)])

    yy, xx = np.mgrid[0:n, 0:n]
    sy = (yy + np.rint((warp - 0.5) * 48).astype(np.int32)) % n
    sx = (xx + np.rint((warp - 0.5) * 20).astype(np.int32)) % n
    sa = stripes_a[sy, sx]
    sb = stripes_b[sy, sx]

    labels = np.full((n, n), 2, dtype=np.int32)
    labels[sa > 0.56] = 3
    labels[sa < 0.38] = 1
    labels[(sb > 0.64) | (sa < 0.24)] = 0
    return labels_to_weights(labels)


def save_preview(weights: np.ndarray, out_path: Path) -> None:
    # Preview with Digital Green palette
    pal = np.array([
        [0.08, 0.20, 0.11],
        [0.19, 0.23, 0.20],
        [0.28, 0.38, 0.21],
        [0.42, 0.50, 0.30],
    ], dtype=np.float32)
    rgb = np.tensordot(weights, pal, axes=([2], [0]))
    Image.fromarray(np.clip(rgb * 255.0, 0, 255).astype(np.uint8), "RGB").save(out_path)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--cr-dir", required=True, type=Path)
    ap.add_argument("--preview-dir", type=Path, default=None)
    ap.add_argument("--check", action="store_true", help="fail if checked-in outputs differ")
    args = ap.parse_args()

    jobs = [
        ("openshim_pattern_camo.dds", build_digital_camo(args.cr_dir)),
        ("openshim_pattern_woodland.dds", build_woodland_camo()),
        ("openshim_pattern_splinter.dds", build_splinter_camo()),
        ("openshim_pattern_tiger.dds", build_tiger_camo()),
    ]
    if args.preview_dir:
        args.preview_dir.mkdir(parents=True, exist_ok=True)

    bad = []
    for name, weights in jobs:
        out_path = PAYLOAD / name
        data = write_bgra_dds_mips(weights)
        if args.check:
            if not out_path.exists() or out_path.read_bytes() != data:
                bad.append(name)
        else:
            out_path.write_bytes(data)
            print(f"wrote {out_path.relative_to(REPO)} ({len(data) / 1024:.1f} KB)")
            if args.preview_dir:
                save_preview(weights, args.preview_dir / f"{name}.png")
    if bad:
        print("out of date:", ", ".join(bad), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
