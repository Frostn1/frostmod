r"""Builds the lap-timer test model: a rider protection mod ("Frost Lap Timer") that is two small
displays, one on the chest and one on the back, textured with the frost_laptimer template.
Made from nothing but the template, so it carries no game files.

    python make_test_model.py --out "<Documents>\PiBoSo\MX Bikes\mods\rider\protections"

Pick "Frost Lap Timer" in the rider's Protection slot; with FrostMod installed both displays show
the live lap time. The EDF layout follows the one Frost Studio's track generator writes
(crates/trackgen/src/edfwrite.rs in MXB App). See docs/LAPTIMER.md.
"""
import argparse
import hashlib
import os
import struct
import zlib

from make_template import pixels

NAME = "Frost Lap Timer"
FOLDER = "FrostLapTimer"
TEX = "frost_laptimer"
TW, TH = 256, 128
NL = "\r\n"


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def card(c, right, up, hw, hh):
    """Four corners around `c`, facing right x up, the template the right way round from the
    side it faces."""
    n = cross(right, up)
    pts = []
    for sx, sy in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
        pts.append(tuple(c[k] + right[k] * hw * sx + up[k] * hh * sy for k in range(3)))
    uvs = [(1, 1), (0, 1), (0, 0), (1, 0)]   # the game's frame is mirrored against cross()
    return pts, uvs, [n] * 4, [0, 2, 1, 0, 3, 2]


def model():
    """Armour-slot frame (from the stock Full protection's bounds): x runs up the spine
    (-0.12..0.21), y front to back (+-0.14), z across the shoulders (+-0.15). One display card
    each side, a hair outside the armour, each with a back face so it reads from either side."""
    up = (1.0, 0.0, 0.0)
    parts = []
    for side in (1.0, -1.0):
        y = 0.16 * side
        n = (0.0, side, 0.0)
        right = cross(up, n)                      # so that cross(right, up) == n
        parts.append(card((0.0, y, 0.0), right, up, 0.13, 0.065))
        back = (0.0, -side, 0.0)
        parts.append(card((0.0, y - 0.004 * side, 0.0), cross(up, back), up, 0.13, 0.065))
    pos, uv, nor, idx = [], [], [], []
    for p, t, nn, ii in parts:
        base = len(pos)
        pos += p
        uv += t
        nor += nn
        idx += [base + i for i in ii]
    return pos, uv, nor, idx


def tangent(nor):
    n = nor
    a = (0.0, 1.0, 0.0) if abs(n[1]) < 0.9 else (1.0, 0.0, 0.0)
    c = cross(a, n)
    l = max(1e-6, sum(v * v for v in c) ** 0.5)
    return (c[0] / l, c[1] / l, c[2] / l, 1.0)


def edf(node, pos, uv, nor, idx, tex_name, w, h, rgba):
    f = lambda *v: struct.pack("<%df" % len(v), *v)
    u = lambda *v: struct.pack("<%dI" % len(v), *v)
    name = lambda s: s.encode()[:103].ljust(104, b"\0")
    lo = [min(p[k] for p in pos) for k in range(3)]
    hi = [max(p[k] for p in pos) for k in range(3)]
    vc, tc = len(pos), len(idx) // 3
    out = bytearray(b"EDF\0") + f(*lo, *hi)
    # one material: 0 | six 1.0 | 0,0,0,0 | colour texture (1-based) | 0 | companion 0
    out += u(1) + u(0) + f(1, 1, 1, 1, 1, 1) + u(0, 0, 0, 0) + u(1, 0, 0)
    out += u(vc)
    for p in pos:
        out += f(*p)
    for t in uv:
        out += f(*t)
    out += f(*([0.0] * (vc * 2))) + f(*([1.0] * (vc * 4)))
    for n in nor:
        out += f(*n)
    for n in nor:
        out += f(*tangent(n))
    out += u(tc) + u(*idx) + u(1) + name(node)
    out += f(*[1.0 if r == c else 0.0 for r in range(4) for c in range(4)]) + bytes(72)
    out += u(1, 0) + u(0, 0, tc, 0, vc, vc) + u(0) + f(*lo, *hi)
    data = zlib.compress(rgba, 9)[2:-4]   # raw DEFLATE
    out += u(1) + name(tex_name) + u(w, h) + hashlib.md5(rgba).digest() + u(0) + u(len(data) + 8, 0, 0) + data
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True, help="the mods/rider/protections folder")
    a = ap.parse_args()
    dst = os.path.join(a.out, FOLDER)
    os.makedirs(os.path.join(dst, "Paints"), exist_ok=True)
    pos, uv, nor, idx = model()
    rgba = b"".join(pixels(TW, TH))
    files = {
        FOLDER + ".ini": "[info]%sname = %s%s%s[data]%scode = 0%s" % (NL, NAME, NL, NL, NL, NL),
        "gfx.cfg": "armour%s{%s\tmodel = laptimer.hrc%s}%s" % (NL, NL, NL, NL),
        "laptimer.hrc": "level0%s{%s\tscene = laptimer.edf%s\tswitch = 0%s}%s" % (NL, NL, NL, NL, NL),
    }
    for fn, text in files.items():
        with open(os.path.join(dst, fn), "w", newline="") as fh:
            fh.write(text)
    with open(os.path.join(dst, "laptimer.edf"), "wb") as fh:
        fh.write(edf("laptimer", pos, uv, nor, idx, TEX, TW, TH, rgba))
    print("wrote", dst)


if __name__ == "__main__":
    main()
