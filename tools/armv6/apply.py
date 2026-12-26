#!/usr/bin/env python3
"""Branche h264_fast.h dans les sources de FFmpeg 7.1. Usage : apply.py <sources ffmpeg>"""
import os
import re
import shutil
import sys

src = os.path.join(sys.argv[1], "libavcodec")
shutil.copy(os.path.join(os.path.dirname(os.path.abspath(__file__)), "h264_fast.h"), src)


def chain(name, patches):
    """Ajoute l'appel en tête du corps de fonctions écrites dans une macro."""
    path = os.path.join(src, name)
    if "h264f_" in open(path).read():
        return
    for args in patches:
        head = re.compile(r"(static void " + args[0] + r"\([^\n]*\)[ \t]*\\?\n?\{[ \t]*\\\n)")
        text = open(path).read()
        text, count = head.subn(lambda m: m.group(1) + "    if (BIT_DEPTH == 8) { " + args[1] + " return; }\\\n", text)
        if count != 1:
            sys.exit("%s : %d fonction(s) %s trouvee(s)" % (name, count, args[0]))
        open(path, "w").write(text)


chain("h264qpel_template.c", [
    (r"FUNC\(OPNAME ## h264_qpel8_%s_lowpass\)" % kind,
     "h264f_ ## OPNAME ## _%s8(_dst, _src, dstStride, srcStride);" % kind)
    for kind in ("h", "v", "hv")])
chain("h264chroma_template.c", [
    (r"FUNCC\(OPNAME ## h264_chroma_mc8\)", "h264f_ ## OPNAME ## _chroma8(_dst, _src, stride, h, x, y);")])

# L'en-tête est inclus une seule fois par fichier, avant les gabarits.
for name in ("h264qpel.c", "h264chroma.c"):
    path = os.path.join(src, name)
    text = open(path).read()
    if "h264_fast.h" not in text:
        text = text.replace("#include ", '#include "h264_fast.h"\n#include ', 1)
        open(path, "w").write(text)
