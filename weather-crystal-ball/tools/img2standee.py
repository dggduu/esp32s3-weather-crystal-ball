#!/usr/bin/env python3
"""Convert a character image (transparent PNG or white-background image) into a
ShapoGFX 3D standee asset for the littlefs filesystem: a compact binary .sst
file (ARGB4444 texture + smoothly extruded, retopologized silhouette rim via
Marching Squares + RDP simplification + skybox/pedestal palette) that the
firmware loads from /littlefs/standee/<name>.sst at runtime.

Usage:
  CLI mode (default output: data/standee/default.sst, staged into littlefs):
    python3 tools/img2standee.py --input ref/ref.png \
        --output data/standee/default.sst \
        --texture-size 256 --model-height 1.08 --rim-thickness 0.024 \
        --sky-top 0x2d4038 --sky-horizon 0xe6dcc4 \
        --pedestal-body 0x3e5446 --pedestal-base 0x28362d

  Legacy C++ header output is still available when --output ends with .hpp.

  Skybox colors: --sky-top/--sky-mid/--sky-horizon/--sky-low
  Pedestal colors: --pedestal-top/--pedestal-gold/--pedestal-gold-shade/
                   --pedestal-body/--pedestal-base
  (hex RGB, 0xRRGGBB or #RRGGBB; all default to the model's original look)

  Interactive mode (no arguments, or -I / --interactive):
    python3 tools/img2standee.py
    python3 tools/img2standee.py --interactive

Textures are ARGB4444 (16 bits per texel): 256 = 128 KiB in littlefs.
The .sst file can be uploaded from the web portal "模型与文件" page or
flashed with the littlefs image built from ./data.
"""

import argparse
from collections import deque
import math
import os
import struct
import sys

try:
    from PIL import Image
except ImportError:
    sys.exit("Error: Pillow is required. Install with: pip install pillow")


def parse_hex_color(s: str) -> tuple[int, int, int]:
    s = s.strip().lower()
    if s.startswith("0x"):
        s = s[2:]
    elif s.startswith("#"):
        s = s[1:]
    val = int(s, 16)
    return ((val >> 16) & 0xFF, (val >> 8) & 0xFF, val & 0xFF)


def palette_color_u32(s: str) -> int:
    r, g, b = parse_hex_color(s)
    return 0xFF000000 | (r << 16) | (g << 8) | b


# Skybox and pedestal palette written to the header as ARGB constants.
# (namespace field, C++ constant, CLI flag, default, English help, 中文交互提示)
# The defaults reproduce the original colors hard-coded in model_standee.cpp.
PALETTE_FIELDS = [
    ("sky_top", "kSkyTop", "--sky-top", "0x2d4038",
     "skybox zenith / top color", "天空盒顶部（最高处，深色）"),
    ("sky_mid", "kSkyMid", "--sky-mid", "0x526b5c",
     "skybox upper-middle color", "天空盒中上部"),
    ("sky_horizon", "kSkyHorizon", "--sky-horizon", "0xe6dcc4",
     "skybox horizon glow color", "天空盒地平线亮色"),
    ("sky_low", "kSkyLow", "--sky-low", "0x3a4a40",
     "skybox lower / ground color", "天空盒底部（低处，深色）"),
    ("pedestal_top", "kPedestalTop", "--pedestal-top", "0xf4ece0",
     "pedestal deck / top surface color", "底座顶面（放立牌的台面）"),
    ("pedestal_gold", "kPedestalGold", "--pedestal-gold", "0xdcb96b",
     "pedestal gold trim (bright)", "底座金色饰边（亮）"),
    ("pedestal_gold_shade", "kPedestalGoldShade", "--pedestal-gold-shade", "0xb89248",
     "pedestal gold trim (shade)", "底座金色饰边（暗）"),
    ("pedestal_body", "kPedestalBody", "--pedestal-body", "0x3e5446",
     "pedestal column / body color", "底座柱身主色"),
    ("pedestal_base", "kPedestalBase", "--pedestal-base", "0x28362d",
     "pedestal bottom cap color", "底座底板/暗部"),
]


def is_pow2(n: int) -> bool:
    return n > 0 and (n & (n - 1)) == 0


def remove_white_bg_flood(img: Image.Image, tolerance: int) -> Image.Image:
    """Flood-fill remove near-white background starting from image borders."""
    rgba = img.convert("RGBA")
    w, h = rgba.size
    px = rgba.load()
    visited = [[False] * w for _ in range(h)]
    q = deque()

    def is_bg(r: int, g: int, b: int) -> bool:
        return (255 - r) <= tolerance and (255 - g) <= tolerance and (255 - b) <= tolerance

    for x in range(w):
        for y in (0, h - 1):
            r, g, b, a = px[x, y]
            if a > 0 and is_bg(r, g, b):
                visited[y][x] = True
                q.append((x, y))
    for y in range(h):
        for x in (0, w - 1):
            if visited[y][x]:
                continue
            r, g, b, a = px[x, y]
            if a > 0 and is_bg(r, g, b):
                visited[y][x] = True
                q.append((x, y))

    while q:
        x, y = q.popleft()
        r, g, b, _ = px[x, y]
        px[x, y] = (r, g, b, 0)
        for nx, ny in ((x - 1, y), (x + 1, y), (x, y - 1), (x, y + 1)):
            if 0 <= nx < w and 0 <= ny < h and not visited[ny][nx]:
                nr, ng, nb, na = px[nx, ny]
                if na > 0 and is_bg(nr, ng, nb):
                    visited[ny][nx] = True
                    q.append((nx, ny))
    return rgba


def has_meaningful_alpha(img: Image.Image) -> bool:
    rgba = img.convert("RGBA")
    return rgba.getextrema()[3][0] < 245


def pack_argb4444(r: int, g: int, b: int, a: int) -> int:
    a4 = (a + 8) // 17 if a < 255 else 15
    if a4 > 15:
        a4 = 15
    if a4 == 0:
        return 0x0000
    r4 = min(15, (r + 8) // 17)
    g4 = min(15, (g + 8) // 17)
    b4 = min(15, (b + 8) // 17)
    return (a4 << 12) | (r4 << 8) | (g4 << 4) | b4


# ---------------------------------------------------------------------------
# Smooth contour extraction (Marching Squares) + RDP retopology
# ---------------------------------------------------------------------------

def marching_squares_segments(
    alpha_img: Image.Image, grid_n: int, iso: float
) -> list[tuple[tuple[float, float], tuple[float, float]]]:
    """Extract directed iso-contour segments in normalized [0..1]x[0..1] space
    (image Y down). Directed so the solid region lies on the RIGHT in Y-down
    screen space (i.e. CCW outer contour in Y-up 3D world space)."""
    # Pad by 1 transparent pixel on every border so contours always close.
    small = alpha_img.resize((grid_n, grid_n), Image.Resampling.BILINEAR)
    px = small.load()
    W = grid_n + 2
    H = grid_n + 2
    field = [[0.0] * W for _ in range(H)]
    for y in range(grid_n):
        for x in range(grid_n):
            field[y + 1][x + 1] = float(px[x, y])

    def interp(v0: float, v1: float) -> float:
        dv = v1 - v0
        if abs(dv) < 1e-6:
            return 0.5
        t = (iso - v0) / dv
        return 0.0 if t < 0.0 else (1.0 if t > 1.0 else t)

    def to_norm(cx: float, cy: float) -> tuple[float, float]:
        # Map padded cell coords back to [0..1] image coords.
        nx = (cx - 0.5) / grid_n
        ny = (cy - 0.5) / grid_n
        return (
            0.0 if nx < 0.0 else (1.0 if nx > 1.0 else nx),
            0.0 if ny < 0.0 else (1.0 if ny > 1.0 else ny),
        )

    segs = []
    # Corners: tl(0), tr(1), br(2), bl(3)
    # Edges: top(0: tl-tr), right(1: tr-br), bottom(2: br-bl), left(3: bl-tl)
    # Standard directed segments keeping inside (>= iso) on the consistent side:
    table = {
        1: [(3, 0)],
        2: [(0, 1)],
        3: [(3, 1)],
        4: [(1, 2)],
        5: [(3, 2), (1, 0)],
        6: [(0, 2)],
        7: [(3, 2)],
        8: [(2, 3)],
        9: [(2, 0)],
        10: [(0, 3), (2, 1)],
        11: [(2, 1)],
        12: [(1, 3)],
        13: [(1, 0)],
        14: [(0, 3)],
    }

    for y in range(H - 1):
        for x in range(W - 1):
            tl = field[y][x]
            tr = field[y][x + 1]
            br = field[y + 1][x + 1]
            bl = field[y + 1][x]
            case = (
                (1 if tl >= iso else 0)
                | (2 if tr >= iso else 0)
                | (4 if br >= iso else 0)
                | (8 if bl >= iso else 0)
            )
            if case == 0 or case == 15:
                continue
            pts = (
                (x + interp(tl, tr), y),          # 0: top
                (x + 1, y + interp(tr, br)),      # 1: right
                (x + 1 - interp(br, bl), y + 1),  # 2: bottom
                (x, y + 1 - interp(bl, tl)),      # 3: left
            )
            for e0, e1 in table[case]:
                p0 = to_norm(*pts[e0])
                p1 = to_norm(*pts[e1])
                if (p0[0] - p1[0]) ** 2 + (p0[1] - p1[1]) ** 2 > 1e-10:
                    segs.append((p0, p1))
    return segs


def chain_loops(
    segs: list[tuple[tuple[float, float], tuple[float, float]]]
) -> list[list[tuple[float, float]]]:
    """Chain directed line segments into closed polylines."""
    def key(pt: tuple[float, float]) -> tuple[int, int]:
        return (int(round(pt[0] * 10000)), int(round(pt[1] * 10000)))

    adj: dict[tuple[int, int], list[int]] = {}
    for i, (p0, _) in enumerate(segs):
        adj.setdefault(key(p0), []).append(i)

    used = [False] * len(segs)
    loops: list[list[tuple[float, float]]] = []

    for start_i in range(len(segs)):
        if used[start_i]:
            continue
        used[start_i] = True
        p0, p1 = segs[start_i]
        loop = [p0, p1]
        cur = p1
        start_k = key(p0)
        for _ in range(len(segs) + 4):
            ck = key(cur)
            if ck == start_k:
                break
            nxt = None
            for cand in adj.get(ck, ()):
                if not used[cand]:
                    nxt = cand
                    break
            if nxt is None:
                break
            used[nxt] = True
            _, np1 = segs[nxt]
            loop.append(np1)
            cur = np1
        if len(loop) >= 4:
            if key(loop[-1]) == key(loop[0]):
                loop.pop()
            loops.append(loop)
    return loops


def polygon_signed_area(pts: list[tuple[float, float]]) -> float:
    n = len(pts)
    s = 0.0
    for i in range(n):
        x0, y0 = pts[i]
        x1, y1 = pts[(i + 1) % n]
        s += x0 * y1 - x1 * y0
    return 0.5 * s


def point_line_dist(
    p: tuple[float, float], a: tuple[float, float], b: tuple[float, float]
) -> float:
    dx = b[0] - a[0]
    dy = b[1] - a[1]
    l2 = dx * dx + dy * dy
    if l2 < 1e-12:
        return math.hypot(p[0] - a[0], p[1] - a[1])
    t = ((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / l2
    proj_x = a[0] + t * dx
    proj_y = a[1] + t * dy
    return math.hypot(p[0] - proj_x, p[1] - proj_y)


def rdp_open(pts: list[tuple[float, float]], eps: float) -> list[tuple[float, float]]:
    if len(pts) <= 2:
        return pts
    max_d = -1.0
    idx = 0
    a, b = pts[0], pts[-1]
    for i in range(1, len(pts) - 1):
        d = point_line_dist(pts[i], a, b)
        if d > max_d:
            max_d = d
            idx = i
    if max_d > eps:
        left = rdp_open(pts[: idx + 1], eps)
        right = rdp_open(pts[idx:], eps)
        return left[:-1] + right
    return [a, b]


def simplify_closed_loop(
    pts: list[tuple[float, float]], eps: float, max_verts: int
) -> list[tuple[float, float]]:
    """Retopologize a closed contour using RDP, adapting epsilon if needed so
    the vertex count stays <= max_verts."""
    def run_once(tol: float) -> list[tuple[float, float]]:
        n = len(pts)
        if n <= 4:
            return list(pts)
        # Split at the two farthest points for stable closed-loop RDP.
        i0 = 0
        best_d = -1.0
        i1 = n // 2
        for i in range(1, n):
            d = (pts[i][0] - pts[i0][0]) ** 2 + (pts[i][1] - pts[i0][1]) ** 2
            if d > best_d:
                best_d = d
                i1 = i
        part1 = rdp_open(pts[i0 : i1 + 1], tol)
        part2 = rdp_open(pts[i1:] + [pts[i0]], tol)
        out = part1[:-1] + part2[:-1]
        return out if len(out) >= 3 else list(pts[:3])

    cur_eps = eps
    res = run_once(cur_eps)
    for _ in range(16):
        if len(res) <= max_verts:
            break
        cur_eps *= 1.32
        res = run_once(cur_eps)
    return res


def smooth_laplacian(pts: list[tuple[float, float]], iters: int = 2, alpha: float = 0.25):
    """Light Taubin/Laplacian smoothing to remove micro-jaggies before RDP."""
    cur = list(pts)
    n = len(cur)
    if n < 6:
        return cur
    for _ in range(iters):
        nxt = []
        for i in range(n):
            px, py = cur[i - 1]
            cx, cy = cur[i]
            nx, ny = cur[(i + 1) % n]
            mx = 0.5 * (px + nx)
            my = 0.5 * (py + ny)
            nxt.append((cx + (mx - cx) * alpha, cy + (my - cy) * alpha))
        cur = nxt
    return cur


def build_smooth_rim(
    canvas: Image.Image,
    grid_n: int,
    alpha_thresh: int,
    width_world: float,
    height_world: float,
    thickness: float,
    y_base: float,
    simplify_eps: float,
    max_rim_tris: int,
    smooth_iters: int,
) -> tuple[list[tuple], list[int], int]:
    """Extract smooth outer silhouette contour via Marching Squares, apply
    smoothing + RDP retopology, and extrude from -thickness/2 to +thickness/2."""
    alpha_img = canvas.split()[3]
    segs = marching_squares_segments(alpha_img, grid_n, float(alpha_thresh))
    loops = chain_loops(segs)
    if not loops:
        return [], [], 0

    # Pick the largest closed loop (main outer silhouette) and optionally
    # convert to Y-up 3D world space.
    loops.sort(key=lambda lp: abs(polygon_signed_area(lp)), reverse=True)
    main_norm = loops[0]
    world_raw = [
        ((nx - 0.5) * width_world, y_base + (1.0 - ny) * height_world)
        for (nx, ny) in main_norm
    ]
    # Ensure CCW winding in XY plane (area > 0) so outward normals face away.
    if polygon_signed_area(world_raw) < 0.0:
        world_raw.reverse()

    world_smooth = smooth_laplacian(world_raw, iters=smooth_iters, alpha=0.30)
    max_verts = max(12, max_rim_tris // 2)
    poly = simplify_closed_loop(world_smooth, simplify_eps * width_world, max_verts)
    n = len(poly)

    # Precompute outward edge normals in XY for CCW polygon: (dy, -dx).
    edge_n = []
    for i in range(n):
        x0, y0 = poly[i]
        x1, y1 = poly[(i + 1) % n]
        dx, dy = x1 - x0, y1 - y0
        ln = math.hypot(dx, dy)
        if ln < 1e-8:
            edge_n.append((0.0, 1.0))
        else:
            edge_n.append((dy / ln, -dx / ln))

    z_f = thickness * 0.5
    z_b = -thickness * 0.5
    verts = []
    indices = []

    # Extrude each edge with smooth vertex normals on gentle curves,
    # crisp split normals on sharp corners (> ~55 deg).
    for i in range(n):
        x0, y0 = poly[i]
        x1, y1 = poly[(i + 1) % n]
        n_cur = edge_n[i]
        n_prev = edge_n[(i - 1) % n]
        n_next = edge_n[(i + 1) % n]

        def blend_n(na, nb):
            dot = na[0] * nb[0] + na[1] * nb[1]
            if dot < 0.55:  # sharp corner -> keep crisp normal
                return na
            sx, sy = na[0] + nb[0], na[1] + nb[1]
            sl = math.hypot(sx, sy)
            return (sx / sl, sy / sl) if sl > 1e-8 else na

        n0 = blend_n(n_cur, n_prev)
        n1 = blend_n(n_cur, n_next)

        base = len(verts)
        verts.append((x0, y0, z_b, n0[0], n0[1], 0.0))
        verts.append((x1, y1, z_b, n1[0], n1[1], 0.0))
        verts.append((x1, y1, z_f, n1[0], n1[1], 0.0))
        verts.append((x0, y0, z_f, n0[0], n0[1], 0.0))
        # Verify CCW outward winding: (p1-p0) x (p3-p0) = (dx, dy, 0) x (0, 0, t)
        # = (dy*t, -dx*t, 0) -> matches outward normal (dy, -dx, 0)!
        indices.extend([base, base + 1, base + 2, base, base + 2, base + 3])

    return verts, indices, len(world_raw)


# ---------------------------------------------------------------------------
# Header generation
# ---------------------------------------------------------------------------

def palette_from_args(args: argparse.Namespace) -> list[tuple[str, int]]:
    palette = []
    for dest, const, flag, default, _en, _zh in PALETTE_FIELDS:
        raw = getattr(args, dest)
        try:
            value = palette_color_u32(raw)
        except (AttributeError, TypeError, ValueError):
            sys.exit(
                f"Error: {flag} must be a hex RGB color such as {default} "
                f"(got {raw!r})"
            )
        palette.append((const, value))
    return palette


def build_asset_data(args: argparse.Namespace, input_path: str) -> dict:
    """Convert one image into the texture/rim/palette data used by both the
    single-asset writer and the batch gallery writer."""
    if not is_pow2(args.size) or not (32 <= args.size <= 512):
        sys.exit(
            f"Error: --texture-size must be a power of two from 32 to 512 "
            f"(got {args.size})"
        )
    if not os.path.isfile(input_path):
        sys.exit(f"Error: input file not found: {input_path}")
    palette = palette_from_args(args)

    img = Image.open(input_path).convert("RGBA")
    if args.bg_remove == "white":
        img = remove_white_bg_flood(img, args.bg_tolerance)
    elif args.bg_remove == "auto" and not has_meaningful_alpha(img):
        img = remove_white_bg_flood(img, args.bg_tolerance)

    alpha = img.split()[3].point(lambda a: 255 if a >= args.alpha_threshold else 0)
    bbox = alpha.getbbox()
    if bbox is None:
        sys.exit(f"Error: image appears completely transparent after background removal: {input_path}")
    cropped = img.crop(bbox)
    cw, ch = cropped.size

    S = args.size
    pad_px = max(2, int(round(S * args.padding)))
    avail = S - 2 * pad_px
    scale = min(avail / cw, avail / ch)
    nw = max(1, int(round(cw * scale)))
    nh = max(1, int(round(ch * scale)))
    resized = cropped.resize((nw, nh), Image.Resampling.LANCZOS)

    canvas = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    paste_x = (S - nw) // 2
    paste_y = S - pad_px - nh
    canvas.paste(resized, (paste_x, paste_y), resized)

    px = canvas.load()
    tex_words = [pack_argb4444(*px[x, y]) for y in range(S) for x in range(S)]

    width_world = args.height
    rim_verts, rim_indices, raw_pts = build_smooth_rim(
        canvas,
        grid_n=args.edge_grid,
        alpha_thresh=args.alpha_threshold,
        width_world=width_world,
        height_world=args.height,
        thickness=args.thickness,
        y_base=args.y_offset,
        simplify_eps=args.simplify,
        max_rim_tris=args.max_rim_tris,
        smooth_iters=args.smooth_iters,
    )

    er, eg, eb = parse_hex_color(args.edge_color)
    return {
        "input_name": os.path.basename(input_path),
        "size": S,
        "tex_words": tex_words,
        "width_world": width_world,
        "height": args.height,
        "thickness": args.thickness,
        "y_offset": args.y_offset,
        "edge_col_u32": 0xFF000000 | (er << 16) | (eg << 8) | eb,
        "palette": palette,
        "rim_verts": rim_verts,
        "rim_indices": rim_indices,
        "raw_pts": raw_pts,
        "mirror_back": bool(args.double_sided_back),
    }


def generate_header(args: argparse.Namespace) -> None:
    data = build_asset_data(args, args.input)
    S = data["size"]
    tex_words = data["tex_words"]
    width_world = data["width_world"]
    rim_verts = data["rim_verts"]
    rim_indices = data["rim_indices"]
    raw_pts = data["raw_pts"]
    edge_col_u32 = data["edge_col_u32"]
    palette = data["palette"]
    guard = f"{(args.name or 'standee').upper()}_ASSET_HPP"

    os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
    with open(args.output, "w", encoding="utf-8") as f:
        f.write(f"// Auto-generated by tools/img2standee.py from {os.path.basename(args.input)}\n")
        f.write(f"// Texture: {S}x{S} ARGB4444 ({len(tex_words) * 2} B Flash)\n")
        f.write(f"// Rim contour: {raw_pts} raw pts -> {len(rim_indices) // 6} retopologized edges ")
        f.write(f"({len(rim_indices) // 3} tris)\n")
        f.write(f"#ifndef {guard}\n")
        f.write(f"#define {guard}\n\n")
        f.write("#include <cstdint>\n\n")
        f.write('#include "shapoco/gfx3d/gfx3d.hpp"\n\n')
        f.write("namespace app::standee_asset {\n\n")
        f.write(f"constexpr int kTexWidth = {S};\n")
        f.write(f"constexpr int kTexHeight = {S};\n")
        f.write(f"constexpr float kWidth = {width_world:.4f}f;\n")
        f.write(f"constexpr float kHeight = {args.height:.4f}f;\n")
        f.write(f"constexpr float kThickness = {args.thickness:.4f}f;\n")
        f.write(f"constexpr float kYOffset = {args.y_offset:.4f}f;\n")
        f.write(f"constexpr uint32_t kEdgeColor = 0x{edge_col_u32:08X}u;\n\n")
        f.write("// Skybox and pedestal palette (ARGB; alpha is always FF).\n")
        for const, value in palette:
            f.write(f"constexpr uint32_t {const} = 0x{value:08X}u;\n")
        f.write("\n")
        f.write(f"constexpr int kRimVertCount = {len(rim_verts)};\n")
        f.write(f"constexpr int kRimIndexCount = {len(rim_indices)};\n")
        f.write(f"constexpr bool kMirrorBack = {'true' if args.double_sided_back else 'false'};\n\n")

        f.write(f"static const uint16_t kTexPixels[{len(tex_words)}] = {{\n")
        for i in range(0, len(tex_words), 12):
            chunk = ", ".join(f"0x{w:04X}" for w in tex_words[i : i + 12])
            f.write(f"    {chunk},\n")
        f.write("};\n\n")

        f.write(f"static const shapoco::gfx3d::Vertex kRimVerts[{max(1, len(rim_verts))}] = {{\n")
        if rim_verts:
            for (vx, vy, vz, nx, ny, nz) in rim_verts:
                f.write(
                    f"    {{{{{vx:.4f}f, {vy:.4f}f, {vz:.4f}f}}, "
                    f"{{{nx:.3f}f, {ny:.3f}f, {nz:.3f}f}}, "
                    f"{{0.0f, 0.0f}}, 0x{edge_col_u32:08X}u}},\n"
                )
        else:
            f.write("    {{0, 0, 0}, {0, 1, 0}, {0, 0}, 0xFFFFFFFFu},\n")
        f.write("};\n\n")

        f.write(f"static const uint16_t kRimIndices[{max(1, len(rim_indices))}] = {{\n")
        if rim_indices:
            for i in range(0, len(rim_indices), 18):
                chunk = ", ".join(str(idx) for idx in rim_indices[i : i + 18])
                f.write(f"    {chunk},\n")
        else:
            f.write("    0,\n")
        f.write("};\n\n")

        f.write("}  // namespace app::standee_asset\n\n")
        f.write(f"#endif  // {guard}\n")

    tex_bytes = len(tex_words) * 2
    print(
        f"Generated {args.output}\n"
        f"  Texture : {S}x{S} ARGB4444 ({tex_bytes} B in Flash)\n"
        f"  Size    : height={args.height:.2f}, thickness={args.thickness:.3f}, y_offset={args.y_offset:.3f}\n"
        f"  Contour : {raw_pts} raw pts -> {len(rim_indices) // 6} edges ({len(rim_indices) // 3} tris)"
    )
    if tex_bytes > 128 * 1024:
        print(
            f"  Note    : {tex_bytes} B of texture; make sure the app partition "
            f"has room (256x256 is 128 KiB)."
        )


# ---------------------------------------------------------------------------
# Binary .sst writer (littlefs resource, see main/model/include/standee_format.hpp)
# ---------------------------------------------------------------------------

SST_MAGIC = b"SST1"
SST_VERSION = 1
SST_HEADER_FMT = "<4sHHHHffffI9IHH32s"
assert struct.calcsize(SST_HEADER_FMT) == 104


def sst_display_name(name: str) -> bytes:
    raw = str(name).encode("utf-8")[:31]
    # Do not cut a multi-byte UTF-8 sequence in half.
    while raw and (raw[-1] & 0xC0) == 0x80:
        raw = raw[:-1]
    return raw


def write_sst(path: str, data: dict, display_name: str) -> int:
    """Write one standee asset as a binary .sst file; returns file size."""
    size = data["size"]
    verts = data["rim_verts"]
    indices = data["rim_indices"]
    palette = [value for _const, value in data["palette"]]
    assert len(palette) == 9
    header = struct.pack(
        SST_HEADER_FMT,
        SST_MAGIC,
        SST_VERSION,
        1 if data["mirror_back"] else 0,
        size,
        size,
        float(data["width_world"]),
        float(data["height"]),
        float(data["thickness"]),
        float(data["y_offset"]),
        int(data["edge_col_u32"]),
        *[int(v) for v in palette],
        len(verts),
        len(indices),
        sst_display_name(display_name),
    )
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path, "wb") as f:
        f.write(header)
        f.write(struct.pack(f"<{len(data['tex_words'])}H", *data["tex_words"]))
        edge = int(data["edge_col_u32"])
        for (vx, vy, vz, nx, ny, nz) in verts:
            f.write(struct.pack("<8fI", vx, vy, vz, nx, ny, nz, 0.0, 0.0, edge))
        if indices:
            f.write(struct.pack(f"<{len(indices)}H", *indices))
    return os.path.getsize(path)


def generate_sst(args: argparse.Namespace) -> None:
    data = build_asset_data(args, args.input)
    name = args.name if getattr(args, "name", "") else os.path.splitext(
        os.path.basename(args.input))[0]
    total = write_sst(args.output, data, name)
    S = data["size"]
    print(
        f"Generated {args.output} ({total} B)\n"
        f"  Texture : {S}x{S} ARGB4444 ({len(data['tex_words']) * 2} B)\n"
        f"  Size    : height={args.height:.2f}, thickness={args.thickness:.3f}, "
        f"y_offset={args.y_offset:.3f}\n"
        f"  Contour : {data['raw_pts']} raw pts -> {len(data['rim_indices']) // 6} edges "
        f"({len(data['rim_indices']) // 3} tris)"
    )


def generate_output(args: argparse.Namespace) -> None:
    if str(args.output).lower().endswith(".hpp"):
        generate_header(args)
    else:
        generate_sst(args)


# ---------------------------------------------------------------------------
# Interactive mode
# ---------------------------------------------------------------------------

def prompt_str(label: str, default: str) -> str:
    raw = input(f"{label} [{default}]: ").strip().strip('"').strip("'")
    return raw if raw else default


def prompt_float(label: str, default: float, lo: float = -100.0, hi: float = 100.0) -> float:
    while True:
        raw = input(f"{label} [{default}]: ").strip()
        if not raw:
            return default
        try:
            v = float(raw)
            if lo <= v <= hi:
                return v
            print(f"  请输入 {lo} ~ {hi} 之间的数值。")
        except ValueError:
            print("  格式无效，请输入数字。")


def prompt_int(label: str, default: int, choices: list[int] | None = None) -> int:
    hint = f"{'/'.join(str(c) for c in choices)}" if choices else ""
    while True:
        suffix = f" ({hint})" if hint else ""
        raw = input(f"{label}{suffix} [{default}]: ").strip()
        if not raw:
            return default
        try:
            v = int(raw)
            if choices and v not in choices:
                print(f"  请选择: {hint}")
                continue
            return v
        except ValueError:
            print("  格式无效，请输入整数。")


def prompt_bool(label: str, default: bool) -> bool:
    d_str = "Y/n" if default else "y/N"
    raw = input(f"{label} [{d_str}]: ").strip().lower()
    if not raw:
        return default
    return raw in ("y", "yes", "1", "true", "是")


def prompt_generation_options() -> dict:
    """Interactive prompts 3-19 shared by the single and batch generators."""
    size = prompt_int("3. 贴图分辨率 (2 的幂，256 推荐，512 需更大分区)", 256,
                      choices=[64, 128, 256, 512])
    height = prompt_float("4. 人物高度 (世界坐标，推荐 0.95~1.15)", 1.08, 0.2, 2.0)
    thickness = prompt_float("5. 立牌厚度 (推荐 0.018~0.032)", 0.024, 0.005, 0.15)
    max_tris = prompt_int("6. 边缘轮廓拓扑目标最大三角面数 (推荐 100~180)", 140)
    simplify = prompt_float("7. 轮廓简化容差 (越大越精简，推荐 0.006~0.018)", 0.008, 0.001, 0.1)
    edge_color = prompt_str("8. 侧边厚度颜色 (十六进制 RGB)", "0xf4ece0")
    bg_remove = prompt_str("9. 背景抠图模式 (auto/white/none)", "auto")
    if bg_remove not in ("auto", "white", "none"):
        bg_remove = "auto"
    mirror_back = prompt_bool("10. 背面镜像贴图", True)

    print("11-19. 天空盒 / 底座颜色（十六进制 RGB，直接回车使用默认）")
    palette = {}
    for i, (dest, _const, _flag, default, _en, zh_label) in enumerate(
            PALETTE_FIELDS, start=11):
        palette[dest] = prompt_str(f"{i}. {zh_label}", default)

    return {
        "size": size,
        "height": height,
        "thickness": thickness,
        "max_rim_tris": max_tris,
        "simplify": simplify,
        "edge_color": edge_color,
        "bg_remove": bg_remove,
        "double_sided_back": mirror_back,
        **palette,
    }


def run_interactive() -> argparse.Namespace:
    print("=== SnowGlobe 3D 立牌模型生成工具 (交互模式) ===")
    print("直接回车即可使用括号内的默认值。\n")

    default_in = next((p for p in ("ref/ref.png", "ref.png") if os.path.isfile(p)), "")
    while True:
        inp = prompt_str("1. 输入图片路径 (PNG/JPG/WebP)", default_in)
        if inp and os.path.isfile(inp):
            break
        print(f"  找不到文件: {inp}")

    out = prompt_str(
        "2. 输出文件路径（.sst 立牌资源；以 .hpp 结尾则生成旧版 C++ 头文件）",
        "data/standee/default.sst",
    )
    opts = prompt_generation_options()
    palette = {dest: opts[dest] for dest, *_ in PALETTE_FIELDS}
    print("\n--- 配置摘要 ---")
    print(f"  输入: {inp}")
    print(f"  输出: {out}")
    print(f"  参数: size={opts['size']}, height={opts['height']}, thickness={opts['thickness']}, max_rim_tris={opts['max_rim_tris']}, simplify={opts['simplify']}, edge={opts['edge_color']}, bg={opts['bg_remove']}, mirror_back={opts['double_sided_back']}")
    print(f"  天空盒: top={palette['sky_top']}, mid={palette['sky_mid']}, "
          f"horizon={palette['sky_horizon']}, low={palette['sky_low']}")
    print(f"  底座  : top={palette['pedestal_top']}, gold={palette['pedestal_gold']}, "
          f"gold_shade={palette['pedestal_gold_shade']}, body={palette['pedestal_body']}, "
          f"base={palette['pedestal_base']}")
    if not prompt_bool("确认开始生成?", True):
        sys.exit("已取消。")

    return argparse.Namespace(
        input=inp,
        output=out,
        name="standee",
        edge_grid=64,
        smooth_iters=2,
        alpha_threshold=48,
        bg_tolerance=28,
        padding=0.03,
        y_offset=0.0,
        **opts,
    )


def build_parser(batch: bool = False) -> argparse.ArgumentParser:
    description = (
        "Convert a character image into a littlefs standee asset (.sst) with "
        "ARGB4444 texture and smooth retopologized silhouette edges. Run with "
        "no arguments or --interactive to launch the guided wizard."
    )
    if batch:
        description = (
            "Batch-convert a folder of character images into littlefs .sst "
            "standee assets (or a legacy C++ gallery header when the output "
            "ends with .hpp). Run with no arguments or --interactive to "
            "launch the guided wizard."
        )
    p = argparse.ArgumentParser(description=description)
    p.add_argument("--interactive", "-I", action="store_true",
                   help="Launch guided interactive wizard")
    if not batch:
        p.add_argument("--input", "-i", dest="input",
                       help="Source character image path (PNG/JPG/WebP)")
    p.add_argument("--output", "-o", dest="output",
                   default=("data/standee" if batch else "data/standee/default.sst"),
                   help="Destination .sst file (single) / output directory or .hpp (batch)")
    p.add_argument("--asset-name", dest="name",
                   default="standee_gallery" if batch else "",
                   help="Display name stored in the .sst header / legacy header guard")
    p.add_argument("--texture-size", dest="size", type=int, default=256,
                   choices=[64, 128, 256, 512],
                   help="Square power-of-two ARGB4444 texture width/height in pixels (default: 256; 256 = 128 KiB Flash, 512 = 512 KiB)")
    p.add_argument("--model-height", dest="height", type=float, default=1.08,
                   help="Character standee height in 3D world units (default: 1.08)")
    p.add_argument("--rim-thickness", dest="thickness", type=float, default=0.024,
                   help="Extruded acrylic side-wall thickness in 3D world units (default: 0.024)")
    p.add_argument("--contour-resolution", dest="edge_grid", type=int, default=64,
                   help="Marching Squares sampling grid resolution before simplification (default: 64)")
    p.add_argument("--contour-simplify", dest="simplify", type=float, default=0.008,
                   help="RDP polygon retopology tolerance as a fraction of model width (default: 0.008)")
    p.add_argument("--max-rim-tris", dest="max_rim_tris", type=int, default=140,
                   help="Target upper bound of triangles for the retopologized side rim (default: 140)")
    p.add_argument("--contour-smooth", dest="smooth_iters", type=int, default=2,
                   help="Number of Laplacian smoothing passes before retopology (default: 2)")
    p.add_argument("--rim-color", dest="edge_color", default="0xf4ece0",
                   help="Hex RGB color of the extruded acrylic rim (default: 0xf4ece0)")
    for dest, _const, flag, default, en_help, _zh_label in PALETTE_FIELDS:
        p.add_argument(flag, dest=dest, default=default,
                       help=f"{en_help} as hex RGB (default: {default})")
    p.add_argument("--alpha-cutoff", dest="alpha_threshold", type=int, default=48,
                   help="Alpha threshold (0-255) defining the opaque character silhouette (default: 48)")
    p.add_argument("--background-mode", dest="bg_remove",
                   choices=["auto", "none", "white"], default="auto",
                   help="Background removal strategy: auto=preserve alpha or strip white, white=strip white, none=keep as-is (default: auto)")
    p.add_argument("--background-tolerance", dest="bg_tolerance", type=int, default=28,
                   help="Color distance tolerance (0-255) for near-white background stripping (default: 28)")
    p.add_argument("--crop-padding", dest="padding", type=float, default=0.03,
                   help="Transparent margin fraction left around the cropped character (default: 0.03)")
    p.add_argument("--base-offset-y", dest="y_offset", type=float, default=0.0,
                   help="Vertical offset above the display pedestal deck in world units (default: 0.0)")
    p.add_argument("--no-mirror-back", dest="double_sided_back", action="store_false",
                   help="Disable horizontal UV mirroring on the back face of the cutout")
    p.set_defaults(double_sided_back=True)
    return p


def main() -> None:
    if len(sys.argv) == 1:
        args = run_interactive()
    else:
        parser = build_parser()
        args = parser.parse_args()
        if args.interactive:
            args = run_interactive()
        elif not args.input:
            parser.error("CLI mode requires --input / -i (or run with no args / --interactive).")
    generate_output(args)


if __name__ == "__main__":
    main()
