"""Venom: matte black plastics cut by neon-lime claw slashes and hatched stripe blocks.

- rpm (`@rpm`): each block's bars light one by one from 30% to 95% rpm, a rev scan, and the slashes
  heat from acid lime to white-hot lime with a widening glow.
- main clock: a bright pass runs across every block's bars twice a loop; a soft gloss crosses the bike.

    python venom.py <out dir>   -> venom[_<colour>].json, .packed.json (see lottie_shapes.py to pack the .pnt)
"""
import math, random, sys

from lottie_shapes import (ACCENTS, DRIVE, FPS, FRAMES, SIZE, gloss, group, keyed, layer, mix, path, precomp, rgb,
                           static, stroke, write)

ANGLE = -32
# hatch blocks on the KTM 450 atlas (shrouds, rear fender, number plates): centre, bars, bar length
BLOCKS = (((800, 760), 9, 150), ((830, 930), 9, 130), ((300, 860), 10, 150), ((380, 640), 8, 120),
          ((660, 430), 8, 130), ((860, 360), 8, 120))
# claw slashes: start, length, width, marks
CLAWS = (((600, 640), 420, 46, 3), ((80, 760), 440, 50, 3), ((560, 980), 420, 44, 3), ((580, 360), 340, 40, 2),
         ((820, 220), 260, 34, 2), ((40, 600), 300, 36, 2), ((900, 700), 200, 30, 2))


def rot(points, deg, origin):
    a = math.radians(deg)
    ox, oy = origin
    return [(ox + x * math.cos(a) - y * math.sin(a), oy + x * math.sin(a) + y * math.cos(a)) for x, y in points]


def blade(L, W):
    """A claw mark: sharp at both ends, curved belly."""
    return [(0, 0), (L * 0.35, -W * 0.8), (L * 0.75, -W), (L, -W * 0.55), (L * 0.6, -W * 0.25)]


def claws():
    return [path(rot(blade(L * (1 - 0.12 * k), W), ANGLE, (x + 26 * k, y + 70 * k)), True)
            for (x, y), L, W, n in CLAWS for k in range(n)]


def bars(block):
    """The block's bars, sheared 40 px like a hatch."""
    (cx, cy), n, length = block
    w, gap = 16, 12
    x0s = [cx - n * (w + gap) / 2 + k * (w + gap) for k in range(n)]
    return [[(x, cy - length / 2), (x + w, cy - length / 2), (x + w + 40, cy + length / 2), (x + 40, cy + length / 2)] for x in x0s]


def heat_asset(accent, hot):
    shapes = []
    for blk in BLOCKS:
        n = blk[1]
        for k, b in enumerate(bars(blk)):
            on = round(18 + (DRIVE - 22) * k / (n - 1))
            fade = lambda lo, hi: keyed((0, lo), (max(0, on - 3), lo), (on, hi), (DRIVE, hi))
            shapes.append(group(path(b, True), {"ty": "fl", "c": static(accent), "o": fade(0, 100)},
                                stroke(static(accent), static(8), fade(0, 25))))
    marks = claws()
    shapes.append(group(*marks, stroke(static(accent), keyed((0, 4), (DRIVE, 16)), keyed((0, 8), (DRIVE, 30)))))
    shapes.append(group(*marks, {"ty": "fl", "c": keyed((0, accent), (DRIVE * 0.6, accent), (DRIVE, hot)), "o": static(100)}))
    return {"id": "heat", "w": SIZE, "h": SIZE, "layers": [layer("heat", shapes, 1, DRIVE + 1)]}


def scan(hot):
    out = []
    for blk in BLOCKS:
        n = blk[1]
        for k, b in enumerate(bars(blk)):
            t = round(k * 60 / n)
            o = keyed((0, 0), (t, 0), (t + 4, 70), (t + 14, 0), (60, 0), (60 + t, 0), (64 + t, 70), (74 + t, 0), (FRAMES, 0))
            out.append(group(path(b, True), {"ty": "fl", "c": static(hot), "o": o}))
    return layer("scan", out, 15)


def camo(tint):
    """Darker matte slashes in the black, for depth."""
    rnd = random.Random(5)
    shapes = [path(rot(blade(rnd.uniform(260, 520), rnd.uniform(60, 110)), ANGLE + rnd.uniform(-6, 6),
                       (rnd.uniform(-100, 1000), rnd.uniform(0, 1024))), True) for _ in range(14)]
    return layer("camo", [group(*shapes, {"ty": "fl", "c": static(tint), "o": static(100)})], 50)


def build(accent, hot, dim, dark):
    """accent: the slashes and lit bars, hot: their white-hot end, dim: unlit bars, dark: the camo slashes."""
    unlit = group(*(path(b, True) for blk in BLOCKS for b in bars(blk)), {"ty": "fl", "c": static(dim), "o": static(100)})
    base = group(path([(0, 0), (SIZE, 0), (SIZE, SIZE), (0, SIZE)], True), {"ty": "fl", "c": static(rgb(0x0C0D0B)), "o": static(100)})
    return {"v": "5.7.0", "fr": FPS, "ip": 0, "op": FRAMES, "w": SIZE, "h": SIZE, "nm": "Venom",
            "assets": [heat_asset(accent, hot)],
            "layers": [gloss(280, 0.1, 5), scan(hot), precomp("@rpm heat", "heat", 30), layer("bars off", [unlit], 40),
                       camo(dark), layer("base", [base], 60)]}


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else "."
    write(build(rgb(0xC8F000), rgb(0xF2FF9A), rgb(0x34400A), rgb(0x1B1E16)), out, "venom")
    for name, c in ACCENTS:
        a = rgb(c)
        write(build(a, mix(a, [1, 1, 1], 0.6), [x * 0.26 for x in a], mix(rgb(0x0C0D0B), a, 0.07)), out,
              "venom_" + name.lower().replace(" ", "_"))
