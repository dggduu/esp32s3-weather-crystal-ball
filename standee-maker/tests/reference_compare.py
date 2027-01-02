#!/usr/bin/env python3
"""Compare the browser StandeeMaker JS library against the Python reference
implementation (tools/img2standee.py) on synthetic character images.

Run with a Python that has Pillow + Node available:
    python standee-maker/tests/reference_compare.py
"""

import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile

from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
APP_DIR = os.path.dirname(HERE)
ROOT = os.path.dirname(APP_DIR)
TOOL = os.path.join(ROOT, "weather-crystal-ball", "tools", "img2standee.py")

HDR_FMT = "<4sHHHHffffI9IHH32s"
HDR_SIZE = struct.calcsize(HDR_FMT)


def make_rgba_fixture(path):
    """Transparent-background PNG with antialiased edges and soft shadows."""
    w, h = 300, 420
    im = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    # soft halo (semi-transparent)
    d.ellipse([30, 40, 270, 380], fill=(120, 180, 255, 38))
    # body with vertical gradient
    for y in range(150, 380):
        t = (y - 150) / 230.0
        c = (int(240 - 90 * t), int(120 + 60 * t), int(60 + 90 * t), 255)
        d.line([(95, y), (205, y)], fill=c)
    # head (slightly transparent edge ring)
    d.ellipse([85, 35, 215, 175], fill=(255, 224, 196, 255))
    d.ellipse([110, 78, 132, 104], fill=(40, 40, 60, 255))
    d.ellipse([168, 78, 190, 104], fill=(40, 40, 60, 255))
    d.arc([125, 105, 175, 145], 20, 160, fill=(180, 60, 60, 255), width=6)
    # feet
    d.ellipse([90, 360, 150, 410], fill=(70, 55, 45, 255))
    d.ellipse([150, 360, 210, 410], fill=(70, 55, 45, 255))
    # a detached dot (second contour loop, must be ignored by the rim)
    d.ellipse([255, 150, 280, 175], fill=(250, 200, 50, 255))
    im.save(path)
    return im


def make_white_jpg_fixture(path):
    """White-background JPEG: exercises the near-white flood fill path."""
    w, h = 320, 400
    im = Image.new("RGB", (w, h), (255, 255, 255))
    d = ImageDraw.Draw(im)
    d.ellipse([60, 40, 260, 200], fill=(250, 210, 180))
    d.rectangle([110, 190, 210, 340], fill=(30, 120, 200))
    d.polygon([(110, 340), (210, 340), (250, 380), (70, 380)], fill=(90, 60, 140))
    im.save(path, quality=88)
    return Image.open(path)


def parse_sst(data):
    hdr = struct.unpack(HDR_FMT, data[:HDR_SIZE])
    (magic, version, flags, tex_w, tex_h, width, height, thickness, y_off,
     edge_color) = hdr[:10]
    palette = hdr[10:19]
    vert_count, index_count = hdr[19], hdr[20]
    name = hdr[21]
    off = HDR_SIZE
    tex = struct.unpack_from(f"<{tex_w * tex_h}H", data, off)
    off += tex_w * tex_h * 2
    verts = []
    for _ in range(vert_count):
        v = struct.unpack_from("<8fI", data, off)
        verts.append(v)
        off += 36
    indices = struct.unpack_from(f"<{index_count}H", data, off)
    off += index_count * 2
    assert off == len(data), (off, len(data))
    return {
        "magic": magic, "version": version, "flags": flags,
        "tex_w": tex_w, "tex_h": tex_h, "width": width, "height": height,
        "thickness": thickness, "y_offset": y_off, "edge_color": edge_color,
        "palette": palette, "vert_count": vert_count,
        "index_count": index_count, "name": name,
        "tex": tex, "verts": verts, "indices": indices,
    }


def argb_parts(word):
    return ((word >> 12) & 0xF, (word >> 8) & 0xF, (word >> 4) & 0xF, word & 0xF)


def compare(ref_path, js_path, label):
    ref_bytes = open(ref_path, "rb").read()
    js_bytes = open(js_path, "rb").read()
    ref = parse_sst(ref_bytes)
    js = parse_sst(js_bytes)
    errors = []
    if len(ref_bytes) != len(js_bytes):
        errors.append(f"file size: ref={len(ref_bytes)} js={len(js_bytes)}")
    byte_diff = sum(1 for a, b in zip(ref_bytes, js_bytes) if a != b)
    if byte_diff:
        errors.append(f"{byte_diff} differing file bytes")
    for key in ("magic", "version", "flags", "tex_w", "tex_h", "edge_color",
                "palette", "vert_count", "index_count", "name"):
        if ref[key] != js[key]:
            errors.append(f"{key}: ref={ref[key]!r} js={js[key]!r}")
    for key in ("width", "height", "thickness", "y_offset"):
        if abs(ref[key] - js[key]) > 1e-5:
            errors.append(f"{key}: ref={ref[key]} js={js[key]}")
    # texture comparison
    tex_diff = 0
    tex_max = 0
    for a, b in zip(ref["tex"], js["tex"]):
        if a != b:
            tex_diff += 1
            pa, pb = argb_parts(a), argb_parts(b)
            tex_max = max(tex_max, max(abs(x - y) for x, y in zip(pa, pb)))
    # rim mesh comparison
    vert_max = 0.0
    same_topology = len(ref["verts"]) == len(js["verts"]) and ref["indices"] == js["indices"]
    if same_topology:
        for va, vb in zip(ref["verts"], js["verts"]):
            for x, y in zip(va[:8], vb[:8]):
                vert_max = max(vert_max, abs(x - y))
            if va[8] != vb[8]:
                errors.append("rim vertex color differs")
                break
    else:
        errors.append(
            f"rim topology differs: ref verts/idx {len(ref['verts'])}/{len(ref['indices'])}, "
            f"js {len(js['verts'])}/{len(js['indices'])}")
    total = len(ref["tex"])
    pct = 100.0 * tex_diff / total if total else 0.0
    ok = not errors and pct <= 0.0 and tex_max == 0 and (same_topology and vert_max == 0.0)
    print(f"[{label}] {'PASS' if ok else 'FAIL'}: file bytes diff {byte_diff}, "
          f"texture diff {tex_diff}/{total} ({pct:.3f}%), max nibble diff {tex_max}; "
          f"rim verts {ref['vert_count']} idx {ref['index_count']} "
          f"topology={'same' if same_topology else 'DIFF'} max |dv|={vert_max:.5f}")
    for e in errors:
        print("   ", e)
    return ok


DEFAULT_OPTS = {
    "size": 256, "height": 1.08, "thickness": 0.024, "edgeGrid": 64,
    "simplify": 0.008, "maxRimTris": 140, "smoothIters": 2,
    "edgeColor": 0xf4ece0, "alphaThreshold": 48, "bgMode": "auto",
    "bgTolerance": 28, "padding": 0.03, "yOffset": 0.0, "mirrorBack": True,
    "palette": [0x2d4038, 0x526b5c, 0xe6dcc4, 0x3a4a40,
                0xf4ece0, 0xdcb96b, 0xb89248, 0x3e5446, 0x28362d],
}

CLI_FLAGS = {
    "size": "--texture-size", "height": "--model-height",
    "thickness": "--rim-thickness", "edgeGrid": "--contour-resolution",
    "simplify": "--contour-simplify", "maxRimTris": "--max-rim-tris",
    "smoothIters": "--contour-smooth", "bgTolerance": "--background-tolerance",
    "padding": "--crop-padding", "yOffset": "--base-offset-y",
    "alphaThreshold": "--alpha-cutoff",
}


def run_case(tmp, label, img_path, name, opts, node="node"):
    raw_path = os.path.join(tmp, label + ".rgba")
    im = Image.open(img_path).convert("RGBA")
    with open(raw_path, "wb") as f:
        f.write(im.tobytes())
    opt_path = os.path.join(tmp, label + ".opts.json")
    with open(opt_path, "w", encoding="utf-8") as f:
        json.dump(dict(opts, name=name), f)
    ref_path = os.path.join(tmp, label + ".ref.sst")
    js_path = os.path.join(tmp, label + ".js.sst")
    cmd = [sys.executable, TOOL, "--input", img_path, "--output", ref_path,
           "--asset-name", name]
    for key, flag in CLI_FLAGS.items():
        val = opts.get(key)
        if key == "simplify":
            cmd += [flag, repr(float(val))]
        else:
            cmd += [flag, str(val)]
    cmd += ["--rim-color", "0x%06x" % opts["edgeColor"]]
    cmd += ["--background-mode", opts["bgMode"]]
    cmd += ["--no-mirror-back"] if not opts["mirrorBack"] else []
    pal_flags = ["--sky-top", "--sky-mid", "--sky-horizon", "--sky-low",
                 "--pedestal-top", "--pedestal-gold", "--pedestal-gold-shade",
                 "--pedestal-body", "--pedestal-base"]
    for flag, color in zip(pal_flags, opts["palette"]):
        cmd += [flag, "0x%06x" % color]
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL)
    run_js = os.path.join(HERE, "run_engine.js")
    subprocess.run([node, run_js, raw_path, str(im.width), str(im.height),
                    opt_path, js_path], check=True, stdout=subprocess.DEVNULL)
    return compare(ref_path, js_path, label)


def main():
    node = shutil.which("node")
    if not node:
        sys.exit("node not found in PATH")
    tmp = tempfile.mkdtemp(prefix="standee_cmp_")
    try:
        rgba_png = os.path.join(tmp, "char_rgba.png")
        white_jpg = os.path.join(tmp, "char_white.jpg")
        make_rgba_fixture(rgba_png)
        make_white_jpg_fixture(white_jpg)
        ok = True
        ok &= run_case(tmp, "rgba256", rgba_png, "char_a", DEFAULT_OPTS.copy(), node)
        ok &= run_case(tmp, "white256", white_jpg, "char_b", DEFAULT_OPTS.copy(), node)
        alt = dict(DEFAULT_OPTS)
        alt.update({
            "size": 128, "height": 0.95, "thickness": 0.03, "edgeGrid": 48,
            "simplify": 0.012, "maxRimTris": 100, "smoothIters": 1,
            "edgeColor": 0x112233, "alphaThreshold": 80, "bgMode": "white",
            "bgTolerance": 40, "padding": 0.06, "yOffset": 0.05,
            "mirrorBack": False,
            "palette": [0x101010, 0x202020, 0x303030, 0x404040, 0x505050,
                        0x606060, 0x707070, 0x808080, 0x909090],
        })
        ok &= run_case(tmp, "rgba128-alt", rgba_png, "char_c", alt, node)
        big = dict(DEFAULT_OPTS)
        big.update({"size": 512})
        ok &= run_case(tmp, "rgba512", rgba_png, "char_d", big, node)
        if not ok:
            print("comparison failed; artifacts kept in", tmp)
            sys.exit(1)
        print("all comparisons passed")
    finally:
        if os.path.exists(tmp) and os.environ.get("KEEP_TMP") != "1":
            shutil.rmtree(tmp, ignore_errors=True)
        elif os.environ.get("KEEP_TMP") == "1":
            print("kept", tmp)


if __name__ == "__main__":
    main()
