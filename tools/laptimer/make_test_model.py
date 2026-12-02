r"""Builds the lap-timer test model: a rider protection mod ("Frost Lap Timer") with two displays on
the chest and on the back: the current lap (frost_laptimer, big, on top) and one more value
underneath (--second: lastlap, pb, racebest or position). Made from nothing but the templates,
so it carries no game files.

    python make_test_model.py --out "<Documents>/PiBoSo/MX Bikes/mods/rider/protections" [--second pb]

Pick "Frost Lap Timer" in the rider's Protection slot; with the game integration running the displays show
the live values. A protection has two model slots (armour and neckbrace), each one .edf with one
texture, so the two displays are two files. The EDF layout follows the one Frost Studio's track
generator writes (crates/trackgen/src/edfwrite.rs in MXB App). See docs/LAPTIMER.md.
"""
import argparse
import hashlib
import os
import struct
import zlib

from make_template import pixels

NAME = "Frost Lap Timer"
FOLDER = "FrostLapTimer"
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


# (slot, centre up the spine, half width, half height)
PANEL = [("armour", 0.075, 0.13, 0.065), ("neckbrace", -0.06, 0.10, 0.05)]


def model(cx, hw, hh):
    """Armour-slot frame (from the stock Full protection's bounds; the neck brace shares it):
    x runs up the spine (-0.12..0.21), y front to back (+-0.14), z across the shoulders
    (+-0.15). The card goes on each side, a hair outside the armour, each with a back face so
    it reads from either side."""
    up = (1.0, 0.0, 0.0)
    cards = []
    for side in (1.0, -1.0):
        y = 0.16 * side
        n = (0.0, side, 0.0)
        cards.append(card((cx, y, 0.0), cross(up, n), up, hw, hh))   # cross(right, up) == n
        back = (0.0, -side, 0.0)
        cards.append(card((cx, y - 0.004 * side, 0.0), cross(up, back), up, hw, hh))
    pos, uv, nor, idx = [], [], [], []
    for p, t, nn, ii in cards:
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


def edf(node, parts, textures):
    """One node, one group and material per part, one texture per part (edfwrite.rs layout).
    Only one texture per file is known to load: real files put a record between textures that
    is not understood yet, and the game fails on two written back to back."""
    f = lambda *v: struct.pack("<%df" % len(v), *v)
    u = lambda *v: struct.pack("<%dI" % len(v), *v)
    name = lambda s: s.encode()[:103].ljust(104, b"\0")
    pos, uv, nor, idx, ranges = [], [], [], [], []
    for i, (p, t, n, ii) in enumerate(parts):
        ranges.append((i, len(idx) // 3, len(ii) // 3, len(pos), len(p)))
        idx += [len(pos) + k for k in ii]
        pos += p
        uv += t
        nor += n
    lo = [min(p[k] for p in pos) for k in range(3)]
    hi = [max(p[k] for p in pos) for k in range(3)]
    vc, tc = len(pos), len(idx) // 3
    out = bytearray(b"EDF\0") + f(*lo, *hi)
    # per material: 0 | six 1.0 | 0,0,0,0 | colour texture (1-based) | 0 | companion 0
    out += u(len(parts))
    for i in range(len(parts)):
        out += u(0) + f(1, 1, 1, 1, 1, 1) + u(0, 0, 0, 0) + u(i + 1, 0, 0)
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
    out += u(len(ranges), 0)
    for j, (m, ts, tcount, vs, vcount) in enumerate(ranges):
        out += u(m, ts, tcount, vs, vcount, vs + vcount if j + 1 == len(ranges) else 0)
    out += u(0) + f(*lo, *hi)
    out += u(len(textures))
    for tex_name, w, h, rgba in textures:
        data = zlib.compress(rgba, 9)[2:-4]   # raw DEFLATE
        out += name(tex_name) + u(w, h) + hashlib.md5(rgba).digest() + u(0) + u(len(data) + 8, 0, 0) + data
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True, help="the mods/rider/protections folder")
    kinds = ["laptimer", "lastlap", "pb", "racebest", "position"] + ["custom%d" % n for n in range(1, 9)]
    ap.add_argument("--first", default="laptimer", choices=kinds)
    ap.add_argument("--second", default="pb", choices=kinds)
    a = ap.parse_args()
    dst = os.path.join(a.out, FOLDER)
    os.makedirs(os.path.join(dst, "Paints"), exist_ok=True)
    files = {FOLDER + ".ini": "[info]%sname = %s%s%s[data]%scode = 0%s" % (NL, NAME, NL, NL, NL, NL)}
    gfx = ""
    for (slot, cx, hw, hh), kind in zip(PANEL, [a.first, a.second]):
        gfx += "%s%s{%s	model = %s.hrc%s}%s%s" % (slot, NL, NL, slot, NL, NL, NL)
        files[slot + ".hrc"] = "level0%s{%s	scene = %s.edf%s	switch = 0%s}%s" % (NL, NL, slot, NL, NL, NL)
        textures = [("frost_" + kind, TW, TH, b"".join(pixels(TW, TH, kind)))]
        with open(os.path.join(dst, slot + ".edf"), "wb") as fh:
            fh.write(edf(slot, [model(cx, hw, hh)], textures))
    files["gfx.cfg"] = gfx
    for fn, text in files.items():
        with open(os.path.join(dst, fn), "w", newline="") as fh:
            fh.write(text)
    print("wrote", dst, "(%s + %s)" % (a.first, a.second))


if __name__ == "__main__":
    main()
