"""Writes the frost_laptimer template: the texture a model's lap-timer part uses.

    python make_template.py [--size 512x256] [--out frost_laptimer]

Writes <out>.png and <out>.tga. Width and height must be powers of two, width >= 64 and
height >= 32. The top and bottom sixteenths are the two checkered bands FrostMod looks for
(16 cells; the top band starts black, the bottom one white); keep them exactly as written.
The face between them is yours to paint (FrostMod redraws it in game). See docs/LAPTIMER.md.
No dependencies beyond the standard library.
"""
import argparse
import struct
import zlib

CELLS, DARK, LIGHT = 16, 16, 240
FACE = (8, 10, 12)


def pixels(w, h):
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
                v = DARK if c & 1 else LIGHT
                row += bytes((v, v, v, 255))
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
    ap.add_argument("--out", default="frost_laptimer")
    a = ap.parse_args()
    w, h = (int(v) for v in a.size.lower().split("x"))
    if w < 64 or h < 32 or w & (w - 1) or h & (h - 1):
        raise SystemExit("size must be powers of two, at least 64x32")
    rows = pixels(w, h)
    write_png(a.out + ".png", w, h, rows)
    write_tga(a.out + ".tga", w, h, rows)
    print("wrote %s.png and %s.tga (%dx%d)" % (a.out, a.out, w, h))


if __name__ == "__main__":
    main()
