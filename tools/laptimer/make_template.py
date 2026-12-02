"""Writes the frost_* templates: the textures a model's display parts use, one per value.

    python make_template.py [--size 512x256] [--kind laptimer|lastlap|pb|racebest|position|all]
                            [--dir .]

Writes frost_<kind>.png and .tga. Width and height must be powers of two, width >= 64 and
height >= 32. The top and bottom sixteenths are the two checkered bands the game integration looks for
(16 cells; the top band starts black, the bottom one light). The bottom band's light shade says
which value the part shows; keep both bands exactly as written. The face between them is yours
to paint (the game integration redraws it in game). See docs/LAPTIMER.md.
No dependencies beyond the standard library.
"""
import argparse
import os
import struct
import zlib

CELLS, DARK, LIGHT = 16, 16, 240
FACE = (8, 10, 12)
# The bottom band's light shade per kind: src/laptimer.h kShade.
KINDS = {"laptimer": 240, "lastlap": 200, "pb": 160, "racebest": 120, "position": 80}
# frost_custom1..8: light cells (240, 20 * n, 240), src/laptimer.h CustomGreen.
CUSTOM = {"custom%d" % n: (240, 20 * n, 240) for n in range(1, 9)}


def pixels(w, h, kind="laptimer"):
    light = CUSTOM[kind] if kind in CUSTOM else (KINDS[kind],) * 3
    band = h // 16
    rows = []
    for y in range(h):
        row = bytearray()
        for x in range(w):
            c = x * CELLS // w
            if y < band:
                v = LIGHT if c & 1 else DARK
                row += bytes((v, v, v, 255))
            elif y >= h - band:
                row += bytes((DARK, DARK, DARK, 255) if c & 1 else (*light, 255))
            else:
                row += bytes((*FACE, 255))
        rows.append(bytes(row))
    return rows


def write_png(path, w, h, rows):
    raw = b"".join(b"\0" + r for r in rows)

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(raw, 9)))
        f.write(chunk(b"IEND", b""))


def write_tga(path, w, h, rows):
    # Uncompressed 32-bit, origin top-left (descriptor bit 5), BGRA.
    hdr = struct.pack("<BBBHHBHHHHBB", 0, 0, 2, 0, 0, 0, 0, 0, w, h, 32, 0x28)
    with open(path, "wb") as f:
        f.write(hdr)
        for r in rows:
            for i in range(0, len(r), 4):
                f.write(bytes((r[i + 2], r[i + 1], r[i], r[i + 3])))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--size", default="512x256")
    ap.add_argument("--kind", default="all", choices=list(KINDS) + list(CUSTOM) + ["all", "custom"])
    ap.add_argument("--dir", default=".")
    ap.add_argument("--no-tga", action="store_true")
    a = ap.parse_args()
    w, h = (int(v) for v in a.size.lower().split("x"))
    if w < 64 or h < 32 or w & (w - 1) or h & (h - 1):
        raise SystemExit("size must be powers of two, at least 64x32")
    kinds = list(KINDS) + list(CUSTOM) if a.kind == "all" else list(CUSTOM) if a.kind == "custom" else [a.kind]
    for kind in kinds:
        out = os.path.join(a.dir, "frost_" + kind)
        rows = pixels(w, h, kind)
        write_png(out + ".png", w, h, rows)
        if not a.no_tga:
            write_tga(out + ".tga", w, h, rows)
        print("wrote %s (%dx%d)" % (out, w, h))


if __name__ == "__main__":
    main()
