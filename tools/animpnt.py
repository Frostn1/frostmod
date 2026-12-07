"""Builds an MX Bikes paint (.pnt) that Animate can animate.

    python animpnt.py out.pnt --texture plastics=base.png [--texture w_plate=plate.png ...]
                      --frames "frames/*.png" [--target plastics] [--fps 12] [--drive time|rpm|speed]

The game reads the .pnt as an ordinary paint: each --texture becomes one of its textures, by the
model's material name. Animate's data rides after the paint's last texture, where the game never
reads: paint.ini and the frames. With Animate in the game, the --target texture plays the frames;
without it, the bike shows the paint's still textures.

.pnt layout (little-endian): a 0x68-byte header, u32 count, then per texture: name[100], u32 width,
u32 height, MD5 of the RGBA pixels, u32 n, n bytes = 8 zero bytes + raw deflate of the RGBA pixels.
Trailer: u32 blob count, per blob (u16 name length, name, u32 offset from the first blob, u32 length),
the blobs, u32 trailer length (all of it, footer included), b"MXBANIM1".
"""
import argparse
import glob
import hashlib
import os
import struct
import zlib

from PIL import Image

MAGIC = b"MXBANIM1"


def header(name):
    # The fields every paint the game ships carries; the name is what Bike Selection lists
    h = bytearray(0x68)
    h[0:4] = b"PNT\0"
    h[4:5 + len(name[:31])] = name[:31].encode() + b"\0"
    struct.pack_into("<I", h, 0x2C, 13)
    struct.pack_into("<I", h, 0x30, 1)
    struct.pack_into("<I", h, 0x40, 1)
    struct.pack_into("<I", h, 0x4C, 0x70)
    h[0x50:0x58] = b"\xff" * 8
    return bytes(h)


def entry(name, png):
    im = Image.open(png).convert("RGBA")
    raw = im.tobytes()
    c = zlib.compressobj(9, zlib.DEFLATED, -15)
    payload = b"\0" * 8 + c.compress(raw) + c.flush()
    return (name.encode().ljust(100, b"\0") + struct.pack("<2I", *im.size) + hashlib.md5(raw).digest()
            + struct.pack("<I", len(payload)) + payload)


def trailer(blobs):
    body, table = b"", struct.pack("<I", len(blobs))
    for name, data in blobs:
        table += struct.pack("<H", len(name)) + name.encode() + struct.pack("<2I", len(body), len(data))
        body += data
    return table + body + struct.pack("<I", len(table) + len(body) + 12) + MAGIC


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--texture", action="append", required=True, help="material=png")
    ap.add_argument("--frames", required=True, help="glob of the animation's pngs, in name order")
    ap.add_argument("--target", default="plastics")
    ap.add_argument("--fps", type=float, default=12)
    ap.add_argument("--drive", default="time", choices=["time", "rpm", "speed"])
    a = ap.parse_args()
    tex = [t.split("=", 1) for t in a.texture]
    if a.target not in {n for n, _ in tex}:
        raise SystemExit(f"--target {a.target} is not one of the --texture names")
    frames = sorted(glob.glob(a.frames))
    if not frames:
        raise SystemExit("no frames match " + a.frames)
    size = Image.open(dict(tex)[a.target]).size
    for f in frames:
        if Image.open(f).size != size:
            raise SystemExit(f"{f} is not {size[0]}x{size[1]} like the {a.target} texture")
    ini = f"[paint]\ntexture={a.target}\nfps={a.fps:g}\ndrive={a.drive}\n"
    blobs = [("paint.ini", ini.encode())] + [(f"frame{i:03d}.png", open(f, "rb").read()) for i, f in enumerate(frames)]
    data = header(os.path.splitext(os.path.basename(a.out))[0]) + struct.pack("<I", len(tex)) + b"".join(entry(n, p) for n, p in tex) + trailer(blobs)
    with open(a.out, "wb") as f:
        f.write(data)
    print(f"{a.out}: {len(data) / 1e6:.1f} MB, {len(tex)} textures, {len(frames)} frames")


if __name__ == "__main__":
    main()
