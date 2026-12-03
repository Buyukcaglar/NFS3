"""Hex + disassembly peek. Usage: python -I peek.py <pe> <hexaddr> [count]"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import analysis  # noqa: E402
import capstone  # noqa: E402

img = analysis.Image(sys.argv[1])
for arg in sys.argv[2].split(","):
    addr = int(arg, 16)
    n = int(sys.argv[3]) if len(sys.argv) > 3 else 12
    off = addr - img.code_lo
    print(f"--- {addr:08x}: " + img.code[off:off + 32].hex(" "))
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    for k, i in enumerate(md.disasm(img.code[off:off + 16 * n], addr)):
        if k >= n:
            break
        print(f"  {i.address:08x} {'R' if any((i.address + b) in img.relocs for b in range(i.size)) else ' '} {i.mnemonic} {i.op_str}")
