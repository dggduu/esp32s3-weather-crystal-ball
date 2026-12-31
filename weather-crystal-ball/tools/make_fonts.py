#!/usr/bin/env python3
"""Build Sarasa-Bold (Sarasa Gothic SC Bold) bitmap fonts for the snowglobe UI.

Extracts the "Sarasa Gothic SC" Bold face from Sarasa-Bold.ttc (TTC collections
are not handled reliably by lv_font_conv) and runs ShapoGFX's bin/font2cpp to
generate main/app/sarasa_gb.hpp (fonts::Sarasa12 / Sarasa21 / Sarasa27, 1 bpp).

Usage (from repo root):
  python tools/make_sarasa_fonts.py
"""

import glob
import os
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TTC_PATH = os.path.join(ROOT, "Sarasa-Bold.ttc")
OUT_TTF = os.path.join(ROOT, "build", "sarasa-gothic-sc-bold.ttf")
OUT_HPP = os.path.join(ROOT, "main", "app", "sarasa_gb.hpp")
FONT2CPP = os.path.join(ROOT, "components", "shapo-gfx", "bin", "font2cpp")


def face_names(data, offset):
    num_tables = struct.unpack_from(">H", data, offset + 4)[0]
    names = {}
    for i in range(num_tables):
        tag, _, toff, _ = struct.unpack_from(">4sIII", data, offset + 12 + 16 * i)
        if tag != b"name":
            continue
        _, count, str_off = struct.unpack_from(">HHH", data, toff)
        for j in range(count):
            pid, eid, lid, nid, length, noff = struct.unpack_from(
                ">HHHHHH", data, toff + 6 + 12 * j)
            if pid == 3 and lid == 0x409 and nid in (1, 2):
                pos = toff + str_off + noff
                names[nid] = data[pos:pos + length].decode("utf-16-be", "ignore")
    return names.get(1, ""), names.get(2, "")


def checksum(data):
    pad = (-len(data)) % 4
    data += b"\0" * pad
    return sum(struct.unpack(">%dI" % (len(data) // 4), data)) & 0xFFFFFFFF


def extract_sc_bold(ttc_path, out_path):
    data = open(ttc_path, "rb").read()
    tag, _, num_fonts = struct.unpack_from(">4sII", data, 0)
    if tag != b"ttcf":
        raise SystemExit(f"{ttc_path} is not a TTC")
    offsets = struct.unpack_from(">%dI" % num_fonts, data, 12)
    face_off = None
    for off in offsets:
        fam, sub = face_names(data, off)
        if fam == "Sarasa Gothic SC" and sub == "Bold":
            face_off = off
            break
    if face_off is None:
        raise SystemExit("Sarasa Gothic SC Bold face not found in TTC")

    sfnt_version, num_tables, search_range, entry_sel, range_shift = \
        struct.unpack_from(">IHHHH", data, face_off)
    tables = []
    for i in range(num_tables):
        tag_b, _, toff, tlen = struct.unpack_from(">4sIII", data, face_off + 12 + 16 * i)
        tables.append((tag_b, data[toff:toff + tlen]))
    tables.sort(key=lambda t: t[0])

    header_size = 12 + 16 * num_tables
    pos = header_size
    records = []
    body = bytearray()
    head_body_off = None
    for tag_b, tdata in tables:
        if tag_b == b"head":
            tdata = bytearray(tdata)
            struct.pack_into(">I", tdata, 8, 0)  # checkSumAdjustment = 0
            tdata = bytes(tdata)
            head_body_off = pos
        aligned = pos + ((4 - pos % 4) % 4)
        body += b"\0" * (aligned - pos)
        body += tdata
        records.append(struct.pack(">4sIII", tag_b, checksum(tdata), aligned, len(tdata)))
        pos = aligned + len(tdata)

    ttf = bytearray(struct.pack(">IHHHH", sfnt_version, num_tables, search_range,
                                entry_sel, range_shift) + b"".join(records) + body)
    if head_body_off is not None:
        adj = (0xB1B0AFBA - checksum(bytes(ttf))) & 0xFFFFFFFF
        struct.pack_into(">I", ttf, head_body_off + 8, adj)

    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(ttf)
    print(f"Extracted Sarasa Gothic SC Bold -> {out_path} ({len(ttf)} bytes)")


def gb2312_chars():
    # Pass as UTF-8 text via --chars (Windows CreateProcess limit is 32K chars;
    # an equivalent comma-separated hex range list would exceed 32K chars).
    chars = []
    for b1 in range(0xA1, 0xF8):
        for b2 in range(0xA1, 0xFF):
            try:
                ch = bytes([b1, b2]).decode("gb2312")
                if ord(ch) >= 0x20:
                    chars.append(ch)
            except UnicodeDecodeError:
                pass
    return "".join(sorted(set(chars))) + "°·—…℃"


def main():
    import importlib.machinery
    import importlib.util
    import shutil
    import tempfile

    # Reuse font2cpp's header-body post-processing, but call lv_font_conv with
    # --symbols instead of -r: font2cpp's hex -r list for 7450 non-contiguous
    # codepoints exceeds the Windows 32K command-line limit.
    loader = importlib.machinery.SourceFileLoader("font2cpp_mod", FONT2CPP)
    spec = importlib.util.spec_from_loader("font2cpp_mod", loader)
    mod = importlib.util.module_from_spec(spec)
    loader.exec_module(mod)

    extract_sc_bold(TTC_PATH, OUT_TTF)
    ascii_chars = "".join(chr(c) for c in range(0x20, 0x7F))
    src_chars = set()
    for pat in ("main/app/*.cpp", "main/app/*.hpp"):
        for path in glob.glob(os.path.join(ROOT, pat)):
            with open(path, encoding="utf-8") as f:
                src_chars.update(c for c in f.read() if ord(c) >= 0x20 and c != "\x7f")
    symbols = "".join(sorted(set(ascii_chars + gb2312_chars() + "".join(src_chars))))
    print(f"Symbol count: {len(symbols)} ({len(symbols.encode('utf-8'))} UTF-8 bytes)")

    converter = mod.find_converter(None)
    sizes = (12, 21, 27)
    bodies = []
    names = []
    missing = None
    with tempfile.TemporaryDirectory() as tmp:
        for size in sizes:
            name = f"Sarasa{size}"
            out_c = os.path.join(tmp, f"{name}.c")
            cmd = converter + [
                "--font", OUT_TTF, "--symbols", symbols, "--size", str(size),
                "--bpp", "1", "--format", "lvgl", "--lv-font-name", name,
                "--lv-include", "shapoco/gfx2d/lv_font_conv.h", "-o", out_c,
                "--no-compress", "--no-prefilter", "--no-kerning",
            ]
            print(f"Running lv_font_conv for {name}...")
            subprocess.run(cmd, cwd=tmp, check=True)
            with open(out_c, encoding="utf-8") as f:
                generated = f.read()
            generated = generated.replace(OUT_TTF, "Sarasa-Bold.ttc")
            generated = generated.replace(out_c, f"{name}.c")
            bodies.append((name, size, mod.convert_body(generated, name)))
            names.append(name)
            if missing is None:
                import re
                have = {int(m, 16) for m in re.findall(r"/\* U\+([0-9A-Fa-f]+) ", generated)}
                missing = [ord(c) for c in symbols if ord(c) not in have]

    guard = "SARASA_GB_HPP"
    lines = [
        f"#ifndef {guard}",
        f"#define {guard}",
        "",
        f"// Generated by tools/make_sarasa_fonts.py from Sarasa-Bold.ttc (Sarasa Gothic SC Bold): "
        + ", ".join(f"fonts::{n}" for n in names),
        f"// {len(symbols) - len(missing)} glyphs, 1 bits per pixel. Use: g.setFont(&fonts::{names[0]});",
        "// The definitions are inline: include this header wherever a font is used.",
        "",
        '#include "shapoco/gfx2d/lv_font_conv.h"',
        "",
        "#if defined(__GNUC__)",
        "#pragma GCC diagnostic push",
        '#pragma GCC diagnostic ignored "-Wmissing-field-initializers"',
        "#endif",
        "",
        "namespace fonts {",
    ]
    for name, size, body in bodies:
        lines += [
            "",
            f"// {name}: {size} px. The tables of lv_font_conv are in a namespace of their own.",
            f"namespace {name}_data {{",
            "using namespace shapoco::gfx2d;",
            "",
            body.rstrip("\n"),
            "",
            f"}}  // namespace {name}_data",
            f"inline const shapoco::gfx2d::lv_font_t &{name} = {name}_data::{name};",
        ]
    lines += ["", "}  // namespace fonts", "", "#if defined(__GNUC__)", "#pragma GCC diagnostic pop", "#endif", "", "#endif", ""]
    with open(OUT_HPP, "w", encoding="utf-8") as f:
        f.write("\n".join(lines))
    print(f"Generated {OUT_HPP}: {', '.join(names)} ({len(symbols) - len(missing)} glyphs)")


if __name__ == "__main__":
    main()
