"""PE audit for the lifter: sections, imports, exports, relocations, instruction census.

Usage: python -I pe_audit.py <pe file> [--census]
"""
import sys
import collections
import pefile
import capstone


def main():
    path = sys.argv[1]
    census = "--census" in sys.argv
    pe = pefile.PE(path)
    oh = pe.OPTIONAL_HEADER
    print(f"file            {path}")
    print(f"machine         0x{pe.FILE_HEADER.Machine:x}  timestamp {pe.FILE_HEADER.TimeDateStamp}")
    print(f"image base      0x{oh.ImageBase:08x}  size 0x{oh.SizeOfImage:x}  entry 0x{oh.ImageBase + oh.AddressOfEntryPoint:08x}")
    print(f"subsystem       {oh.Subsystem}  stack reserve 0x{oh.SizeOfStackReserve:x}  heap reserve 0x{oh.SizeOfHeapReserve:x}")
    print("\nsections:")
    for s in pe.sections:
        name = s.Name.rstrip(b"\0").decode("latin1")
        ch = s.Characteristics
        flags = "".join(c for c, bit in (("R", 0x40000000), ("W", 0x80000000), ("X", 0x20000000), ("c", 0x20), ("i", 0x40), ("u", 0x80)) if ch & bit)
        print(f"  {name:8s} va 0x{oh.ImageBase + s.VirtualAddress:08x} vsize 0x{s.Misc_VirtualSize:07x} raw 0x{s.SizeOfRawData:07x} {flags}")

    print("\nimports:")
    total = 0
    for imp in getattr(pe, "DIRECTORY_ENTRY_IMPORT", []):
        names = [(i.name.decode() if i.name else f"#{i.ordinal}") for i in imp.imports]
        total += len(names)
        print(f"  {imp.dll.decode():14s} {len(names):4d}  " + " ".join(names))
    print(f"  total {total}")

    exps = getattr(pe, "DIRECTORY_ENTRY_EXPORT", None)
    if exps:
        print(f"\nexports ({len(exps.symbols)}):")
        print("  " + " ".join((e.name.decode() if e.name else f"#{e.ordinal}") for e in exps.symbols))

    nrel = 0
    for blk in getattr(pe, "DIRECTORY_ENTRY_BASERELOC", []):
        nrel += sum(1 for e in blk.entries if e.type == 3)
    print(f"\nrelocations (HIGHLOW): {nrel}")
    tls = getattr(pe, "DIRECTORY_ENTRY_TLS", None)
    print(f"tls directory: {'yes' if tls else 'no'}")

    if census:
        md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        md.skipdata = True
        counts = collections.Counter()
        groups = collections.Counter()
        n = 0
        for s in pe.sections:
            if not s.Characteristics & 0x20000000:
                continue
            data = s.get_data()
            base = oh.ImageBase + s.VirtualAddress
            for ins in md.disasm_lite(data, base):
                counts[ins[2]] += 1
                n += 1
        print(f"\nlinear-sweep census of executable sections: {n} instructions, {len(counts)} distinct mnemonics")
        def fam(m):
            if m.startswith("f"):
                return "x87"
            if m in ("emms",) or m.startswith(("p", "movq", "movd")) and m not in ("push", "pop", "pushal", "popal", "pushfd", "popfd", "pushaw", "popaw", "pushfw", "popfw", "pause"):
                return "mmx/sse?"
            if m in ("in", "out", "insb", "insd", "outsb", "outsd", "cli", "sti", "hlt", "int", "int3", "iretd", "rdtsc", "cpuid", "rdmsr", "wrmsr", "lgdt", "sgdt", "sidt", "lidt"):
                return "system"
            return "int"
        for m, c in counts.items():
            groups[fam(m)] += c
        print("  families:", dict(groups))
        for f in ("system", "mmx/sse?"):
            print(f"  {f}:", {m: c for m, c in sorted(counts.items()) if fam(m) == f})
        print("  x87:", " ".join(f"{m}:{c}" for m, c in sorted(counts.items()) if fam(m) == "x87"))
        print("  int:", " ".join(f"{m}:{c}" for m, c in sorted(counts.items(), key=lambda kv: -kv[1]) if fam(m) == "int"))


if __name__ == "__main__":
    main()
