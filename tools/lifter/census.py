"""Print discovery statistics and the instruction census for a PE.

Usage: python -I census.py <pe file>
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import analysis  # noqa: E402


def main():
    an = analysis.analyse(sys.argv[1])
    summary, mn = an.report()
    print(summary)
    print("\nmnemonics:")
    print(" ".join(f"{m}:{c}" for m, c in sorted(mn.items(), key=lambda kv: -kv[1])))
    # operand shapes that need special care
    segs = {}
    indirect_jmp = indirect_call = 0
    for i in an.ins.values():
        for o in i.ops:
            if o[0] == "m" and o[1] not in (None, "ds", "ss", "cs"):
                segs.setdefault(o[1], []).append(i)
        if i.mn == "jmp" and i.ops[0][0] != "i" and i.addr not in an.tables:
            indirect_jmp += 1
        if i.mn == "call" and i.ops[0][0] != "i":
            indirect_call += 1
    print(f"\nindirect jmp without table: {indirect_jmp}   indirect calls: {indirect_call}")
    for s, lst in segs.items():
        print(f"segment {s}: {len(lst)} uses, e.g. " + "; ".join(f"{i.addr:08x} {i.text}" for i in lst[:6]))
    sizes = sorted((len(v), e) for e, v in an.functions.items())
    print("largest functions:", ", ".join(f"{e:08x}({n})" for n, e in sizes[-8:]))
    print("sample rejected:", "; ".join(f"{a:08x} {why}" for a, why in list(an.rejected.items())[:8]))
    # gaps: uncovered byte runs in the code section
    img = an.img
    gaps = []
    a = img.code_lo
    while a < img.code_hi:
        if a not in an.owner:
            b = a
            while b < img.code_hi and b not in an.owner:
                b += 1
            gaps.append((b - a, a))
            a = b
        else:
            a += 1
    gaps.sort(reverse=True)
    print(f"uncovered runs: {len(gaps)}; largest:", ", ".join(f"{a:08x}+{n}" for n, a in gaps[:12]))


if __name__ == "__main__":
    main()
