"""Gilded: gloss black plastics with glowing gold trim lines along every panel edge.

The lines follow the paint mask's islands, one just inside each panel edge and a thinner one
further in, so they sit on the panel edges whatever the bike.
- main clock: a white-gold light runs along every line once a loop; a soft gloss crosses the bike.
- rpm (`@rpm`): the lines' halo widens and brightens toward the limiter.

    python gilded.py <mask.png> <out dir>   -> gilded[_<colour>].json, .packed.json (see lottie_shapes.py)
"""
import sys

import cv2
import numpy as np

from lottie_shapes import (ACCENTS, DRIVE, FPS, FRAMES, SIZE, gloss, group, keyed, layer, mix, path, precomp, rgb,
                           static, stroke, write)

INSETS = ((7, 6, 1.0), (22, 3, 0.7))  # px in from the panel edge, line width, brightness


def lines(mask):
    m = (cv2.resize(mask, (SIZE, SIZE)) > 127).astype(np.uint8)
    out = []
    for inset, w, b in INSETS:
        e = cv2.erode(m, cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (2 * inset + 1, 2 * inset + 1)))
        cs, _ = cv2.findContours(e, cv2.RETR_LIST, cv2.CHAIN_APPROX_NONE)
        out += [(path(cv2.approxPolyDP(c, 1.5, True)[:, 0].tolist(), True), w, b) for c in cs if cv2.contourArea(c) > 900]
    return out


def build(mask, glow_c, lo, hi, white):
    """glow_c: the halo, lo/hi: the line at idle/limiter, white: the running light's core."""
    trims = lines(mask)
    glow = [group(p, stroke(static(glow_c), keyed((0, w * 3), (DRIVE, w * 6)), keyed((0, 14 * b), (DRIVE, 40 * b))),
                  stroke(keyed((0, lo), (DRIVE, hi)), static(w), static(100 * b)))
            for p, w, b in trims]
    trim = {"ty": "tm", "s": keyed((0, 0), (FRAMES, 100)), "e": keyed((0, 9), (FRAMES, 109)), "o": static(0), "m": 1}
    light = [group(p, trim, stroke(static(white), static(w * 1.6), static(100 * b)),
                   stroke(static(hi), static(w * 5), static(35 * b))) for p, w, b in trims]
    lacquer = {"ty": "gf", "t": 1, "o": static(100), "s": static([0, 0]), "e": static([SIZE, SIZE]),
               "g": {"p": 3, "k": static([0, *rgb(0x050505), 0.45, *rgb(0x1C1C20), 1, *rgb(0x060606)])}}
    base = group(path([(0, 0), (SIZE, 0), (SIZE, SIZE), (0, SIZE)], True), lacquer)
    return {"v": "5.7.0", "fr": FPS, "ip": 0, "op": FRAMES, "w": SIZE, "h": SIZE, "nm": "Gilded",
            "assets": [{"id": "lines", "w": SIZE, "h": SIZE, "layers": [layer("lines", glow, 1, DRIVE + 1)]}],
            "layers": [layer("light run", light, 10), precomp("@rpm lines", "lines", 30), gloss(320, 0.16, 20),
                       layer("base", [base], 60)]}


if __name__ == "__main__":
    mask = cv2.imread(sys.argv[1], cv2.IMREAD_GRAYSCALE)
    write(build(mask, rgb(0xFF9F1C), rgb(0xE9B23A), rgb(0xFFD877), [1, 0.96, 0.82]), sys.argv[2], "gilded")
    for name, c in ACCENTS:
        a = rgb(c)
        write(build(mask, [x / max(a) for x in a], a, mix(a, [1, 1, 1], 0.45), mix(a, [1, 1, 1], 0.82)), sys.argv[2],
              "gilded_" + name.lower().replace(" ", "_"))
