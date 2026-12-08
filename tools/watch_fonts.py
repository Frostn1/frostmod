# Writes src/watch_fonts.h: the watch face's two OFL fonts, cut to the characters it draws.
#   python tools/watch_fonts.py <Manrope-VF.ttf> <BarlowCondensed-Bold.ttf>
# Licences: docs/animate/fonts/OFL.txt. Both fonts are unmodified apart from the subset (and
# Manrope's weight fixed at 800); neither declares a Reserved Font Name.
import io
import pathlib
import sys
from fontTools import subset
from fontTools.ttLib import TTFont
from fontTools.varLib import instancer

CHARS = "0123456789:.+-\u2212/ ABEGHKLMNPSTV"
root = pathlib.Path(__file__).resolve().parent.parent


def cut(path, axes=None):
    font = TTFont(path)
    if axes:
        font = instancer.instantiateVariableFont(font, axes)
    opts = subset.Options()
    opts.layout_features = ["tnum", "kern"]
    opts.name_IDs = ["*"]
    s = subset.Subsetter(opts)
    s.populate(text=CHARS)
    s.subset(font)
    out = io.BytesIO()
    font.save(out)
    return out.getvalue()


def array(name, data):
    rows = [", ".join(str(b) for b in data[i:i + 32]) for i in range(0, len(data), 32)]
    return f"inline const unsigned char {name}[{len(data)}] = {{\n" + ",\n".join(rows) + "\n};\n"


head = ("// watch_fonts.h - written by tools/watch_fonts.py: Manrope ExtraBold and Barlow Condensed Bold,\n"
        "// cut to the characters the watch face draws. SIL Open Font License 1.1, docs/animate/fonts/OFL.txt.\n"
        "#pragma once\n\n")
text = head + array("kManrope", cut(sys.argv[1], {"wght": 800})) + "\n" + array("kBarlow", cut(sys.argv[2]))
(root / "src" / "watch_fonts.h").write_text(text, newline="\n")
print("ok")
