"""Dump the main object of a bike .edf into a flat mesh + textures that supersample.cpp renders.

    set PYTHONPATH=C:\\dev\\MXB\\mxb-blender-kit\\src
    python edf_dump.py <model.edf> <out dir>

Writes mesh.bin (header u32 nverts, u32 ntris, u32 nbatches; verts f32 x8 = pos, nrm, uv;
tris u32 x3; batches u32 x3 = first tri, tri count, texture slot or -1) and tex<N>.rgba
(u32 w, u32 h, then RGBA rows). Only the main (chassis) object: the sub-objects (forks, steer,
swingarm) sit in their own frames and need the bike's pivot data to place.
"""
import os
import struct
import sys
import zlib

import numpy as np

from mxb_blender_kit.edf.reader import decode_image, read_edf, world_matrices


def main(path, out):
    os.makedirs(out, exist_ok=True)
    m = read_edf(path)
    o = m["objects"][0]
    pos = o["pos"].astype(np.float64).copy()
    nrm = o["nrm"].astype(np.float64).copy()
    batches = []
    for n, w in zip(o["nodes"], world_matrices(o)):
        for g in n["groups"]:
            s = slice(g["v0"], g["v0"] + g["vn"])
            pos[s] = o["pos"][s] @ w[:3, :3].T + w[:3, 3]
            nn = o["nrm"][s] @ w[:3, :3].T
            nrm[s] = nn / np.maximum(np.linalg.norm(nn, axis=1, keepdims=True), 1e-9)
            mat = o["materials"][g["mat"]] if g["mat"] < len(o["materials"]) else None
            tex = (mat["tex"] - 1) if mat and mat["tex"] > 0 else -1
            batches.append((g["t0"], g["tn"], tex))
    used = sorted({b[2] for b in batches if b[2] >= 0})
    slot = {t: i for i, t in enumerate(used)}
    verts = np.hstack([pos, nrm, o["uv0"]]).astype(np.float32)
    tris = o["tri"].astype(np.uint32)
    with open(os.path.join(out, "mesh.bin"), "wb") as f:
        f.write(struct.pack("<III", len(verts), len(tris), len(batches)))
        f.write(verts.tobytes())
        f.write(tris.tobytes())
        for t0, tn, tex in batches:
            f.write(struct.pack("<IIi", t0, tn, slot.get(tex, -1)))
    for t in used:
        im = decode_image(m["textures"][t]["colour"])
        if im is None or im.shape[2] != 4:
            im = np.full((4, 4, 4), 200, np.uint8)
        with open(os.path.join(out, f"tex{slot[t]}.rgba"), "wb") as f:
            f.write(struct.pack("<II", im.shape[1], im.shape[0]))
            f.write(np.ascontiguousarray(im).tobytes())
        print("tex", slot[t], m["textures"][t]["colour"]["name"], im.shape)
    print(len(verts), "verts", len(tris), "tris", len(batches), "batches",
          "bounds", pos.min(0).round(3), pos.max(0).round(3))


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
