#!/usr/bin/env python3
# mklogo.py - makes logo.h (the HG0MV logo, pre-scaled RGBA) from data/hg0mv-logo.png.
# Needs Pillow. Run from the source folder: python3 data/mklogo.py
import sys
from PIL import Image
f = Image.open(sys.argv[1] if len(sys.argv) > 1 else "data/hg0mv-logo.png")
out = "."
badge = f.crop((0, 225, f.width, f.height))
def arr(name, img, h):
    w = round(img.width * h / img.height)
    r = img.resize((w, h), Image.LANCZOS)
    d = r.tobytes()
    s = [f"#define {name.upper()}_W {w}\n#define {name.upper()}_H {h}\nstatic const unsigned char {name}[{len(d)}] = {{"]
    for i in range(0, len(d), 24):
        s.append("\n    " + ",".join(str(b) for b in d[i:i+24]) + ",")
    s.append("\n};\n")
    return "".join(s), r
hdr, rh = arr("logo_small", badge, 30)
big, rb = arr("logo_big", f, 150)
open(out + '/logo.h', 'w').write(
"/* logo.h - the HG0MV logo, RGBA (straight alpha), pre-scaled for the main window.\n"
"   Generated from data/hg0mv-logo.png; do not edit by hand. */\n"
"#ifndef LOGO_H\n#define LOGO_H\n" + hdr + big + "#endif\n")
