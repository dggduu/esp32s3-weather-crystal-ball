#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Generate RGB565_SWAPPED (.tex) earth textures for the firmware Earth mode.

Sources (put them in a folder, default ../../ref relative to this script):
  - world.200407.3x5400x2700.jpg          NASA Blue Marble: Next Generation (topo+bathy)
  - BlackMarble_2016_01deg_gray.jpg       NASA Black Marble 2016, lights only (grayscale)
  - Solarsystemscope_texture_2k_earth_clouds.jpg   Solar System Scope 2K clouds (CC BY 4.0)

Output: earth_{day,night,clouds}_<W>x<H>.tex, W=2^k, H=W/2, RGB565 big-endian
(RGB565_SWAPPED: the ESP32-S3 firmware reads them as gfx2d RGB565_SWAPPED).

Usage:
  python tools/prepare_earth_textures.py [--ref-dir ../../ref] [--size 512]
         [--out-dir data/modes/earth/earth]
"""

import argparse
import hashlib
import os
import sys

try:
    import numpy as np
    from PIL import Image
except ImportError:
    print("Pillow + numpy required: pip install pillow numpy", file=sys.stderr)
    raise SystemExit(1)


def crop_to_2_1(im):
    w, h = im.size
    target_h = w // 2
    if h > target_h:
        top = (h - target_h) // 2
        im = im.crop((0, top, w, top + target_h))
    elif h < target_h:
        canvas = Image.new("RGB", (w, target_h), (0, 0, 0))
        canvas.paste(im, (0, (target_h - h) // 2))
        im = canvas
    return im


def grade_day(im):
    """Mild brightening + subtle warm-highlight / cool-shadow tint."""
    a = np.asarray(im.convert("RGB")).astype(np.float32) / 255.0
    a = np.clip(a, 0.0, 1.0) ** (1.0 / 1.10) * 1.18
    lum = a[..., 0] * 0.30 + a[..., 1] * 0.59 + a[..., 2] * 0.11
    t = np.clip(lum, 0.0, 1.0)[..., None]
    tint = np.array([0.97, 1.0, 1.06], dtype=np.float32) * (1.0 - t) + \
        np.array([1.05, 1.0, 0.94], dtype=np.float32) * t
    a = np.clip(a * tint, 0.0, 1.0)
    return Image.fromarray((a * 255.0 + 0.5).astype(np.uint8), "RGB")


def grade_night(im):
    """Grayscale city lights -> warm sodium tint, lifted so dim lights survive."""
    a = np.asarray(im.convert("L")).astype(np.float32) / 255.0
    a = np.clip(a, 0.0, 1.0) ** 0.80 * 1.05
    a = np.clip(a, 0.0, 1.0)
    warm = np.array([1.04, 0.97, 0.86], dtype=np.float32)
    rgb = np.clip(a[..., None] * warm, 0.0, 1.0)
    return Image.fromarray((rgb * 255.0 + 0.5).astype(np.uint8), "RGB")


def grade_clouds(im):
    """Threshold faint noise, keep bright cloud cores."""
    a = np.asarray(im.convert("L")).astype(np.float32) / 255.0
    a = np.clip((a - 0.06) / 0.82, 0.0, 1.0) ** 1.25
    rgb = np.repeat((a * 255.0 + 0.5).astype(np.uint8)[..., None], 3, axis=2)
    return Image.fromarray(rgb)


def pack_rgb565_swapped(im):
    """RGB565, big-endian bytes (gfx2d RGB565_SWAPPED on a little-endian CPU)."""
    a = np.asarray(im, dtype=np.uint16)
    r = a[..., 0] >> 3
    g = a[..., 1] >> 2
    b = a[..., 2] >> 3
    v = (r << 11) | (g << 5) | b
    be = np.empty((v.shape[0], v.shape[1], 2), dtype=np.uint8)
    be[..., 0] = (v >> 8).astype(np.uint8)
    be[..., 1] = v.astype(np.uint8) & 0xFF
    return be.tobytes()


def find_source(ref_dir, names):
    for n in names:
        p = os.path.join(ref_dir, n)
        if os.path.isfile(p):
            return p
    return None


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    fw_root = os.path.dirname(here)
    repo_root = os.path.dirname(fw_root)
    ap = argparse.ArgumentParser()
    ap.add_argument("--ref-dir", default=os.path.join(repo_root, "ref"))
    ap.add_argument("--out-dir", default=os.path.join(fw_root, "data", "modes", "earth", "earth"))
    ap.add_argument("--size", type=int, default=512, help="texture width (power of 2)")
    args = ap.parse_args()

    w = args.size
    h = w // 2
    if w < 64 or w > 2048 or (w & (w - 1)) != 0:
        print("--size must be a power of two in [64, 2048]", file=sys.stderr)
        raise SystemExit(1)

    jobs = [
        ("day", ["world.200407.3x5400x2700.jpg", "world.topo.bathy.200407.3x5400x2700.jpg",
                 "earth_day_nasa.jpg"], grade_day),
        ("night", ["BlackMarble_2016_01deg_gray.jpg", "BlackMarble_2016_01deg.jpg",
                   "earth_night_nasa.jpg"], grade_night),
        ("clouds", ["Solarsystemscope_texture_2k_earth_clouds.jpg", "earth_clouds_nasa.jpg"],
         grade_clouds),
    ]

    os.makedirs(args.out_dir, exist_ok=True)
    for kind, names, grader in jobs:
        src = find_source(args.ref_dir, names)
        if not src:
            print("missing source for %s in %s" % (kind, args.ref_dir), file=sys.stderr)
            raise SystemExit(1)
        print("loading", src)
        im = Image.open(src)
        im = crop_to_2_1(im).resize((w, h), Image.LANCZOS)
        im = grader(im)
        out_name = "earth_%s_%dx%d.tex" % (kind, w, h)
        out_path = os.path.join(args.out_dir, out_name)
        data = pack_rgb565_swapped(im)
        with open(out_path, "wb") as f:
            f.write(data)
        print("wrote %s (%d bytes, sha256 %s)" % (out_path, len(data), sha256(out_path)[:16]))


if __name__ == "__main__":
    main()
