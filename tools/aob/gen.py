"""Generate src/aob_sites.h: one byte pattern per game function FrostMod hooks, patches or checks.

    python tools/aob/gen.py <beta21g.exe> [other builds ...] > table.md

Each .exe is an mxbikes.exe build with readable code, from your own copy; they are never
committed. The first one must be the build offsets.h is written for.

tools/aob/sites.txt lists one code RVA (beta21g) per function FrostMod touches; add a line when
a hook, patch or check window lands in a function that has none. Each is grouped into the
.pdata function chunk holding it, and that chunk gets a pattern from its first byte, with
every rel32, RIP displacement and relocated absolute masked out: those are the bytes that
change when the code around them moves. The pattern grows until it is unique in every build it is found in, and it must be unique in
the first. The same masks let a fixed window inside the chunk be checked on a build where the
code moved (hookutil::CodeMatches).

The other builds only feed the table printed to stdout, which is where each site turned up.
Needs pefile and capstone.
"""
import bisect
import os
import sys

import capstone
import pefile
from capstone import x86

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
MAX_PAT = 512


class Image:
    def __init__(self, path):
        pe = pefile.PE(path)
        self.mem = pe.get_memory_mapped_image()
        self.stamp = pe.FILE_HEADER.TimeDateStamp
        text = next(s for s in pe.sections if s.Name.rstrip(b"\0") == b".text")
        self.tb, self.te = text.VirtualAddress, text.VirtualAddress + text.Misc_VirtualSize
        self.chunks = sorted((e.struct.BeginAddress, e.struct.EndAddress)
                             for e in getattr(pe, "DIRECTORY_ENTRY_EXCEPTION", []))
        self.relocs = {e.rva for b in getattr(pe, "DIRECTORY_ENTRY_BASERELOC", [])
                       for e in b.entries if e.type == 10}

    def find(self, pat, mask):
        runs, start = [], None
        for i, c in enumerate(mask + "?"):
            if c == "x" and start is None:
                start = i
            elif c != "x" and start is not None:
                runs.append((i - start, start))
                start = None
        n, at = max(runs)
        key, fixed = pat[at:at + n], [i for i, c in enumerate(mask) if c == "x"]
        hits, j = [], self.mem.find(key, self.tb + at, self.te)
        while j != -1 and len(hits) < 2:
            s = j - at
            if all(self.mem[s + k] == pat[k] for k in fixed):
                hits.append(s)
            j = self.mem.find(key, j + 1, self.te)
        return hits


def fixups(img, begin, end):
    """Offsets from `begin` of every 4-byte field in [begin, end) that moves with the code."""
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    md.skipdata = True
    fix = set()
    for ins in md.disasm(img.mem[begin:end], begin):
        if ins.id == 0:  # skipped data
            continue
        o = ins.address - begin
        if ins.disp_offset and any(op.type == x86.X86_OP_MEM and op.mem.base == x86.X86_REG_RIP
                                   for op in ins.operands):
            fix.add(o + ins.disp_offset)
        if ins.imm_offset and ins.imm_size == 4 and ins.group(capstone.CS_GRP_BRANCH_RELATIVE):
            fix.add(o + ins.imm_offset)
    for r in img.relocs:
        if begin <= r < end:
            fix.update((r - begin, r - begin + 4))
    return sorted(fix)


def main():
    imgs = [Image(p) for p in sys.argv[1:]]
    g = imgs[0]
    starts = [c[0] for c in g.chunks]
    entries = [(name, int(rva, 16)) for name, rva in
               (line.split() for line in open(os.path.join(ROOT, "tools", "aob", "sites.txt"))
                if line.strip() and not line.startswith("#"))]
    # A leaf with no unwind info has no chunk: it starts at its listed RVA and runs to the next
    # chunk or the next such leaf.
    leaves = sorted(rva for _, rva in entries
                    if not (bisect.bisect_right(starts, rva) and rva < g.chunks[bisect.bisect_right(starts, rva) - 1][1]))
    sites = {}
    for name, rva in entries:
        i = bisect.bisect_right(starts, rva) - 1
        if i >= 0 and rva < g.chunks[i][1]:
            begin, end = g.chunks[i]
        else:
            begin = leaves[bisect.bisect_right(leaves, rva) - 1]
            nxt = [starts[bisect.bisect_right(starts, rva)]] + leaves[bisect.bisect_right(leaves, rva):][:1]
            end = min(nxt)
        sites.setdefault((begin, end), []).append(name)

    rows, fix_all, table = [], [], []
    for (begin, end), names in sorted(sites.items()):
        fix = fixups(g, begin, max(end, begin + MAX_PAT))
        masked = set()
        for f in fix:
            masked.update(range(f, f + 4))
        where = None
        for n in [*range(16, 128, 8), *range(128, MAX_PAT + 1, 32)]:
            pat = g.mem[begin:begin + n]
            mask = "".join("?" if k in masked else "x" for k in range(n))
            where = [im.find(pat, mask) for im in imgs]
            if where[0] == [begin] and all(len(h) <= 1 for h in where):
                break
        else:
            sys.exit(f"{names[0]} @ {begin:#x}: no pattern up to {MAX_PAT} bytes is unique in the first build")
        name = names[0]
        span_fix = [f for f in fix if f < end - begin]
        rows.append((name, begin, end, pat, mask, len(fix_all), len(span_fix)))
        fix_all += span_fix
        table.append((name, begin, [h[0] if h else None for h in where]))

    out = ["// Generated by tools/aob/gen.py from beta21g and tools/aob/sites.txt - do not edit.",
           "#pragma once", "", '#include "aob.h"', "",
           "namespace aob {", "",
           "inline constexpr uint32_t kFixups[] = {"]
    for i in range(0, len(fix_all), 12):
        out.append("    " + " ".join(f"{f:#x}," for f in fix_all[i:i + 12]))
    out += ["};", "", "inline constexpr Site kSites[] = {"]
    for name, begin, end, pat, mask, ff, fc in rows:
        out.append(f'    {{{{"{name}", {begin:#x}, "{"".join(f"\\x{b:02x}" for b in pat)}",')
        out.append(f'      "{mask}"}}, {end:#x}, {ff}, {fc}}},')
    out += ["};", "", "}  // namespace aob", ""]
    with open(os.path.join(ROOT, "src", "aob_sites.h"), "w", newline="\n") as f:
        f.write("\n".join(out))

    hdr = " | ".join(f"{im.stamp:#010x}" for im in imgs)
    print(f"| site | {hdr} |\n|---|" + "---|" * len(imgs))
    for name, begin, hits in table:
        print(f"| {name} | " + " | ".join(f"{h:#x}" if h is not None else "**not found**" for h in hits) + " |")


if __name__ == "__main__":
    main()
