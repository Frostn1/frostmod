"""Shared Lottie building blocks for the paint designs in this folder (venom.py, gilded.py).

A design is a 1024 x 1024 Lottie laid over the bike's plastics atlas (.pnt rows run top down, as
here). `@<drive>` layers are precomps whose own first second is the drive 0..max (`@rpm`, `@speed`);
`write()` binds them to Animate's slots, then tools/lottiepnt.py packs the paint:

    python tools/lottiepnt.py Venom.pnt --stock plastics.png --mask docs/animate/paints/ktm450_mask.png
                              --lottie venom.packed.json --still still.png

`plastics.png` is the bike's own texture, from your game install. `still.png` is the design at
rest, rendered by any Lottie player.
"""
import json
from pathlib import Path

SIZE, FPS, FRAMES = 1024, 60, 120  # 2 s main loop
DRIVE = 60  # a drive precomp maps 0..max onto its first second
# colourways for each design, besides its own colour: name, accent
ACCENTS = (("Crimson", 0xE8102E), ("Orange", 0xFF6A00), ("Cobalt", 0x2356FF), ("Sky Blue", 0x3CBEFF),
           ("Purple", 0x9B3BFF), ("Pink", 0xFF3FA6), ("Forest Green", 0x2BA84A), ("Titanium White", 0xE9EDF0),
           ("Saffron", 0xF4C430), ("Grey", 0x9AA0A6))


def rgb(c):
    return [((c >> 16) & 255) / 255, ((c >> 8) & 255) / 255, (c & 255) / 255]


def mix(a, b, t):
    return [x + (y - x) * t for x, y in zip(a, b)]


def static(v):
    return {"a": 0, "k": v}


def keyed(*keys):
    return {"a": 1, "k": [{"t": t, "s": v if isinstance(v, list) else [v],
                           "i": {"x": [0.5], "y": [1]}, "o": {"x": [0.5], "y": [0]}} for t, v in keys]}


def tr(p=(0, 0), a=(0, 0), s=(100, 100), r=0, o=100):
    return {"p": static(list(p)), "a": static(list(a)), "s": static(list(s)), "r": static(r), "o": static(o)}


def path(points, closed):
    zero = [[0, 0]] * len(points)
    return {"ty": "sh", "ks": static({"c": closed, "v": [list(p) for p in points], "i": zero, "o": zero})}


def group(*items, t=None):
    return {"ty": "gr", "it": [*items, {"ty": "tr", **(t or tr())}]}


def stroke(color, width, opacity):
    return {"ty": "st", "c": color, "o": opacity, "w": width, "lc": 2, "lj": 2}


def layer(name, shapes, ind, op=FRAMES, ks=None):
    return {"ty": 4, "nm": name, "ind": ind, "ip": 0, "op": op, "st": 0, "ks": ks or tr(), "shapes": shapes}


def precomp(name, ref, ind):
    return {"ty": 0, "nm": name, "refId": ref, "ind": ind, "ip": 0, "op": FRAMES, "st": 0, "w": SIZE, "h": SIZE, "ks": tr()}


def gloss(width, peak, ind):
    """A soft white band sweeping across the whole bike once per loop: a lacquer catching the light."""
    g = {"ty": "gf", "t": 1, "o": static(100), "s": static([-width / 2, 0]), "e": static([width / 2, 0]),
         "g": {"p": 3, "k": static([0, 1, 1, 1, 0.5, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0.5, peak, 1, 0])}}
    ks = tr(r=-30)
    ks["p"] = keyed((0, [-400, SIZE / 2]), (FRAMES, [SIZE + 400, SIZE / 2]))
    band = path([(-width / 2, -1100), (width / 2, -1100), (width / 2, 1100), (-width / 2, 1100)], True)
    return layer("gloss", [group(band, g, t=ks)], ind)


def write(design, out, name):
    """<name>.json as designed, and <name>.packed.json with every `@<drive>` layer's time bound to its slot."""
    out = Path(out)
    (out / f"{name}.json").write_text(json.dumps(design, separators=(",", ":")))
    drives = set()
    for lay in design["layers"]:
        if lay.get("nm", "").startswith("@"):
            drive = lay["nm"].split()[0]
            lay["tm"] = {"a": 0, "k": 0, "sid": drive}
            drives.add(drive)
    design["slots"] = {d: {"p": {"a": 0, "k": 0}} for d in sorted(drives)}
    (out / f"{name}.packed.json").write_text(json.dumps(design, separators=(",", ":")))
