"""Builds an MXBANIM v2 paint whose animation is a Lottie (Animate `effect=lottie`).

    python lottiepnt.py out.pnt --stock plastics.png --mask mask.png --lottie design.packed.json
                        --still still.png [--target plastics]

- stock: the bike's own texture; mask: where the design draws (white = on), same layout.
- still: the Lottie rendered at speed 0, used for the paint's texture (what players without Animate
  see, and how Animate recognises the paint in game).
- The paint's texture = stock * (1 - mask) + still * mask * shade, shade being the stock's creases.
  mask.png in the tail carries R = mask and G = shade / 1.5 so Animate composites live frames the same way.

The container is animpnt.py's (v1), with footer MXBANIM2 so a v1 Animate leaves it alone.
"""
import argparse, io, os, struct
import numpy as np
from PIL import Image, ImageFilter

import animpnt  # header(), entry(), trailer()

N = 1024


def png(arr, mode):
    b = io.BytesIO()
    Image.fromarray(arr, mode).save(b, "PNG", optimize=True)
    return b.getvalue()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--stock", required=True)
    ap.add_argument("--mask", required=True)
    ap.add_argument("--lottie", required=True)
    ap.add_argument("--still", required=True)
    ap.add_argument("--target", default="plastics")
    a = ap.parse_args()

    stock = np.asarray(Image.open(a.stock).convert("RGB").resize((N, N), Image.LANCZOS)).astype(float) / 255
    m = np.asarray(Image.open(a.mask).convert("L").resize((N, N), Image.LANCZOS)).astype(float) / 255
    still = np.asarray(Image.open(a.still).convert("RGB").resize((N, N), Image.LANCZOS)).astype(float) / 255
    lum = stock @ np.array([0.3, 0.59, 0.11])
    local = np.asarray(Image.fromarray((lum * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(12))) / 255
    shade = np.clip(1 + 1.4 * (lum - local), 0.6, 1.3)  # same moulding shade as Undertow
    base = stock * (1 - m[..., None]) + still * (m * shade)[..., None]
    base8 = (np.clip(base, 0, 1) * 255).round().astype(np.uint8)
    rg = np.zeros((N, N, 3), np.uint8)
    rg[..., 0] = (m * 255).round()
    rg[..., 1] = (shade / 1.5 * 255).round()

    base_png = os.path.splitext(a.out)[0] + "_base.png"
    Image.fromarray(base8, "RGB").convert("RGBA").save(base_png)
    ini = f"[paint]\ntexture={a.target}\neffect=lottie\nlottie=design.json\nmask=mask.png\ndrive=speed\n"
    blobs = [("paint.ini", ini.encode()),
             ("frame000.png", png(base8, "RGB")),
             ("design.json", open(a.lottie, "rb").read()),
             ("mask.png", png(rg, "RGB"))]
    tail = animpnt.trailer(blobs)[:-8] + b"MXBANIM2"
    data = (animpnt.header(os.path.splitext(os.path.basename(a.out))[0]) + struct.pack("<I", 1)
            + animpnt.entry(a.target, base_png) + tail)
    open(a.out, "wb").write(data)
    print(f"{a.out}: {len(data) / 1e6:.2f} MB (animation tail {len(tail) / 1e3:.0f} KB of which Lottie "
          f"{os.path.getsize(a.lottie) / 1e3:.1f} KB)")


if __name__ == "__main__":
    main()
