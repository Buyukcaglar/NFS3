"""Operand shapes per mnemonic. Usage: python -I shapes.py <pe>"""
import os, sys, collections, re
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import analysis
an = analysis.analyse(sys.argv[1])
shapes = collections.defaultdict(collections.Counter)
ex = {}
for i in an.ins.values():
    sig = []
    for o in i.ops:
        if o[0] == "r":
            n = o[1]
            k = "st" if n.startswith("st") else "mm" if n.startswith("mm") else "sr" if n in ("es","cs","ss","ds","fs","gs") else "r"
            sig.append(f"{k}{o[2]*8}")
        elif o[0] == "i":
            sig.append(f"i{o[2]*8}")
        else:
            sig.append(f"m{o[6]*8}")
    s = ",".join(sig)
    shapes[i.mn][s] += 1
    ex.setdefault((i.mn, s), f"{i.addr:08x} {i.text}")
for mn in sorted(shapes):
    print(mn + ": " + "  ".join(f"[{s}]x{c} ({ex[(mn,s)]})" if c < 40 or mn.startswith('f') or mn.startswith('p') else f"[{s}]x{c}" for s, c in shapes[mn].most_common()))
