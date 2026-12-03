"""Code discovery for a Watcom-built Win32 PE: instructions, functions, jump tables.

The result of analyse() is everything the C emitter needs. Nothing here is specific to a
host platform.
"""
import collections
import re
import struct

import capstone
import capstone.x86 as X
import pefile

JCC = {
    "jo", "jno", "jb", "jae", "je", "jne", "jbe", "ja", "js", "jns", "jp", "jnp",
    "jl", "jge", "jle", "jg", "jecxz", "jcxz", "loop", "loope", "loopne",
}
# Instructions that never appear in real ring-3 game code. Meeting one while decoding a
# weak candidate means the candidate is data, not code.
SUSPECT = {
    "in", "out", "insb", "insd", "insw", "outsb", "outsd", "outsw", "hlt", "iretd", "iret",
    "retf", "lcall", "ljmp", "int1", "into", "arpl", "bound", "les", "lds", "lfs", "lgs", "lss",
    "aaa", "aas", "aam", "aad", "daa", "das", "salc", "xlatb", "enter", "int", "cli", "sti",
    "pushaw", "popaw", "pushfw", "popfw", "lahf_", "sldt", "str", "lar", "lsl", "clts",
}
STRING_MNEMONICS = {s + w for s in ("movs", "stos", "lods", "scas", "cmps") for w in "bwd"}
TERMINATORS = ("ret", "retf", "iretd", "int3", "hlt", "ud2")
FILLER = re.compile(r"^(nop|int3|(mov|xchg) (e?[a-ds][xipl]|[a-d][lh]), |lea (e[a-ds][xip]), \[( \+ 0)?\]|add byte ptr \[eax\], al)$")


class Ins:
    __slots__ = ("addr", "size", "mn", "ops", "imm_reloc", "disp_reloc", "text")

    def __init__(self, addr, size, mn, ops, text):
        self.addr = addr
        self.size = size
        self.mn = mn
        self.ops = ops
        self.text = text
        self.imm_reloc = False
        self.disp_reloc = False

    @property
    def next(self):
        return self.addr + self.size


# Changes to the game's own defaults, made to the code before it is lifted: (address, original bytes,
# new bytes, offsets of the new bytes that hold a relocated address). Each is checked against the
# original and must keep the length. They hold no game code beyond the bytes they replace.
PATCHES = [
    # Default cameras 1-4: Heli Cam, In Car, None, None -> Heli Cam, In Car, Roof Cam, Bumper Cam
    # (0 none, 1 in car, 2 bumper, 3 heli, 4 roof; camera 3 is 0x6fbbb4, camera 4 0x6fbbb0). Same stores, the values built up by inc eax.
    (0x472298,
     "31c0 a3b0bb6f00 a3b4bb6f00 b001 a3ccd16f00 a3acbb6f00 b003 a3a8bb6f00 a3b8bb6f00 a3bcbb6f00",
     "31c0 40 a3ccd16f00 a3acbb6f00 40 a3b0bb6f00 40 a3a8bb6f00 a3b8bb6f00 a3bcbb6f00 40 a3b4bb6f00",
     (4, 9, 15, 21, 26, 31, 37)),
]


class Image:
    def __init__(self, path):
        self.pe = pe = pefile.PE(path)
        oh = pe.OPTIONAL_HEADER
        self.base = oh.ImageBase
        self.size = oh.SizeOfImage
        self.entry = self.base + oh.AddressOfEntryPoint
        self.sections = []
        for s in pe.sections:
            name = s.Name.rstrip(b"\0").decode("latin1")
            va = self.base + s.VirtualAddress
            size = max(s.Misc_VirtualSize, s.SizeOfRawData)
            uninit = bool(s.Characteristics & 0x80) and not s.Characteristics & 0x40
            data = b"" if uninit else s.get_data()[:size]
            self.sections.append((name, va, size, data, s.Characteristics))
            if s.Characteristics & 0x20000000 and not hasattr(self, "code_lo"):
                self.code_lo, self.code_hi, self.code = va, va + len(data), data
        self.relocs = set()
        for blk in getattr(pe, "DIRECTORY_ENTRY_BASERELOC", []):
            for e in blk.entries:
                if e.type == 3:
                    self.relocs.add(self.base + e.rva)
        self.apply_patches()
        self.imports = {}  # IAT slot address -> (dll, name)
        for imp in getattr(pe, "DIRECTORY_ENTRY_IMPORT", []):
            dll = imp.dll.decode().upper().rsplit(".", 1)[0]
            for i in imp.imports:
                self.imports[i.address] = (dll, i.name.decode() if i.name else f"ord{i.ordinal}")
        self.exports = {}
        exps = getattr(pe, "DIRECTORY_ENTRY_EXPORT", None)
        if exps:
            for e in exps.symbols:
                self.exports[self.base + e.address] = e.name.decode() if e.name else f"ord{e.ordinal}"

    def apply_patches(self):
        code = bytearray(self.code)
        for addr, old, new, relocs in PATCHES:
            old, new = bytes.fromhex(old.replace(" ", "")), bytes.fromhex(new.replace(" ", ""))
            off = addr - self.code_lo
            if len(old) != len(new) or bytes(code[off:off + len(old)]) != old:
                raise SystemExit(f"patch at {addr:#x} does not match this executable")
            code[off:off + len(new)] = new
            self.relocs -= set(range(addr, addr + len(old)))
            self.relocs |= {addr + r for r in relocs}
        self.code = bytes(code)
        for k, (name, va, size, data, ch) in enumerate(self.sections):
            if va == self.code_lo:
                self.sections[k] = (name, va, size, self.code + data[len(self.code):], ch)

    def in_code(self, a):
        return self.code_lo <= a < self.code_hi

    def u32(self, a):
        for _, va, size, data, _ in self.sections:
            if va <= a < va + size:
                off = a - va
                if off + 4 <= len(data):
                    return struct.unpack_from("<I", data, off)[0]
                return 0
        return None


class Analysis:
    def __init__(self, image):
        self.img = image
        self.md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        self.md.detail = True
        self.ins = {}            # addr -> Ins (confirmed)
        self.owner = {}          # byte addr -> start addr of the instruction covering it
        self.call_targets = set()
        self.tables = {}         # jmp instruction addr -> (table addr, [targets])
        self.table_addrs = {}    # table addr -> [targets]
        self.weak = collections.OrderedDict()
        self.rejected = {}
        self.functions = {}      # entry -> sorted list of instruction addrs
        self.referenced = None
        self.overlaps = set()     # instructions decoded inside another one (branch targets)

    # ---- decoding -------------------------------------------------------------------
    def decode(self, addr):
        img = self.img
        if not img.in_code(addr):
            return None
        off = addr - img.code_lo
        got = None
        for i in self.md.disasm(img.code[off:off + 16], addr, 1):
            got = i
        if got is None:
            return None
        ops = []
        for o in got.operands:
            if o.type == X.X86_OP_REG:
                ops.append(("r", got.reg_name(o.reg), o.size))
            elif o.type == X.X86_OP_IMM:
                ops.append(("i", o.imm & 0xFFFFFFFF, o.size))
            elif o.type == X.X86_OP_MEM:
                m = o.mem
                ops.append((
                    "m",
                    got.reg_name(m.segment) if m.segment else None,
                    got.reg_name(m.base) if m.base else None,
                    got.reg_name(m.index) if m.index else None,
                    m.scale,
                    m.disp & 0xFFFFFFFF,
                    o.size,
                ))
        mn = got.mnemonic
        if mn in STRING_MNEMONICS:
            # capstone 5.0.7 drops an F2 prefix on some string forms (f2 a5 decodes as plain
            # 'movsd', while f2 a4 is 'repne movsb'). Watcom emits 'repne movsd' for memcpy.
            # Take the prefix from the bytes.
            for b in got.bytes[:-1]:
                if b == 0xF3:
                    mn = ("repe " if mn[:4] in ("scas", "cmps") else "rep ") + mn
                    break
                if b == 0xF2:
                    mn = "repne " + mn
                    break
                if b not in (0x26, 0x2E, 0x36, 0x3E, 0x64, 0x65, 0x66, 0x67, 0xF0):
                    break
        ins = Ins(addr, got.size, mn, tuple(ops), f"{mn} {got.op_str}".strip())
        enc = got.encoding
        if enc.imm_offset and (addr + enc.imm_offset) in img.relocs:
            ins.imm_reloc = True
        if enc.disp_offset and (addr + enc.disp_offset) in img.relocs:
            ins.disp_reloc = True
        return ins

    # ---- jump tables ----------------------------------------------------------------
    def referenced_addrs(self):
        if self.referenced is None:
            img = self.img
            self.referenced = set()
            for r in img.relocs:
                v = img.u32(r)
                if v is not None:
                    self.referenced.add(v)
        return self.referenced

    def read_table(self, t):
        if t in self.table_addrs:
            return self.table_addrs[t]
        img = self.img
        ref = self.referenced_addrs()
        out = []
        a = t
        while a in img.relocs and (a == t or a not in ref):
            v = img.u32(a)
            if v is None or not img.in_code(v):
                break
            out.append(v)
            a += 4
        self.table_addrs[t] = out
        return out

    def table_of(self, ins):
        """Jump table for 'jmp [index*4 + T]' (optionally with a base register)."""
        if ins.mn != "jmp" or not ins.ops or ins.ops[0][0] != "m":
            return None
        _, seg, base, index, scale, disp, _ = ins.ops[0]
        if index is None or scale != 4 or not ins.disp_reloc or seg not in (None, "ds", "cs"):
            return None
        if base is not None:
            return None
        targets = self.read_table(disp)
        return (disp, targets) if targets else None

    # ---- flow -----------------------------------------------------------------------
    def successors(self, ins):
        """Return (list of intra-procedural successors, call target or None, ends_block)."""
        mn = ins.mn
        ops = ins.ops
        if mn in JCC:
            return [ins.next, ops[0][1]], None
        if mn == "jmp":
            if ops[0][0] == "i":
                return [ops[0][1]], None
            t = self.table_of(ins)
            if t:
                self.tables[ins.addr] = t
                return list(t[1]), None
            return [], None
        if mn == "call":
            if ops[0][0] == "i":
                if ops[0][1] == ins.next:      # call $+5: a push of EIP, not a call
                    return [ins.next], None
                return [ins.next], ops[0][1]
            return [ins.next], None
        if mn in TERMINATORS or mn in SUSPECT:
            return [], None   # SUSPECT here means junk after a call that never returns
        return [ins.next], None

    def explore(self, root, trial, sweep=False):
        """Decode everything reachable from root.

        In trial mode the walk decides whether root is code at all. Only the stretch up to
        the first call is judged strictly ("hard"): past a call the bytes may be junk that
        follows a function which never returns, so problems there just end that path."""
        new = {}
        cover = {}
        calls = set()
        weak = []
        ovl = set()              # overlapping instructions of this walk
        work = [(root, False)]
        while work:
            a, soft = work.pop()
            if a in self.ins or a in new:
                continue
            hard = trial and not soft
            ins = self.decode(a)
            bad = ins is None
            only_own = True      # overlaps only instructions of this same exploration
            if not bad:
                for b in range(a, ins.next):
                    if b in cover or (b in self.owner):
                        bad = True
                        only_own = only_own and b not in self.owner
                # Watcom's hand-written string routines jump into the middle of an instruction
                # ('66 a9 89 cf' is 'test ax, imm16' hiding 'mov edi, ecx'). Accept such an
                # overlapping instruction when it is a branch target that ends exactly where an
                # instruction of the covering stream starts. In trial decoding (is this code at
                # all?) only overlaps within the same walk count, so data cannot pass as code by
                # overlapping real instructions.
                if (bad and ins is not None and (not trial or only_own) and a != root and ins.mn not in SUSPECT
                        and (ins.next in self.ins or ins.next in new)):
                    bad = False
                    ovl.add(a)
            if not bad and trial and ins.mn in SUSPECT:
                bad = True
            if bad:
                if hard:
                    return None
                continue
            new[a] = ins
            if a not in ovl:
                for b in range(a, ins.next):
                    cover[b] = a
            succ, call = self.successors(ins)
            nsoft = soft or ins.mn == "call"
            if call is not None:
                if not self.img.in_code(call):
                    if hard:
                        return None
                else:
                    calls.add(call)
                    work.append((call, True))
            for s in succ:
                if not self.img.in_code(s):
                    if hard:
                        return None
                    continue
                if sweep and s == ins.next and ins.mn != "call" and s in self.call_targets:
                    return None   # data that happens to decode, running into a real function
                work.append((s, nsoft))
            if ins.imm_reloc:
                for o in ins.ops:
                    if o[0] == "i" and self.img.in_code(o[1]):
                        weak.append(o[1])
        return new, calls, weak, ovl

    def commit(self, res):
        new, calls, weak, ovl = res
        self.overlaps |= ovl
        for a, ins in new.items():
            self.ins[a] = ins
            if a in self.overlaps:
                continue        # the covering instruction keeps owning these bytes
            for b in range(a, ins.next):
                self.owner[b] = a
        self.call_targets |= calls
        for w in weak:
            self.weak.setdefault(w, "imm")

    def run(self, extra_roots=()):
        img = self.img
        strong = [img.entry] + list(img.exports) + list(extra_roots)
        for r in strong:
            if img.in_code(r):
                self.commit(self.explore(r, trial=False))
                self.call_targets.add(r)
        # code pointers stored in data sections
        for r in sorted(img.relocs):
            if not img.in_code(r):
                v = img.u32(r)
                if v is not None and img.in_code(v):
                    self.weak.setdefault(v, "data")
        changed = True
        while changed:
            changed = False
            table_entries = {t for ts in self.table_addrs.values() for t in ts}
            for w in list(self.weak):
                if self.weak[w] == "done":
                    continue
                kind = self.weak[w]
                self.weak[w] = "done"
                if w in self.ins:
                    if w not in table_entries:
                        self.call_targets.add(w)
                    continue
                if w in self.owner:
                    self.rejected[w] = "inside an instruction"
                    continue
                res = self.explore(w, trial=True)
                if res is None:
                    self.rejected[w] = f"does not decode as code ({kind})"
                    continue
                self.commit(res)
                self.call_targets.add(w)
                changed = True
            # pointers held in data embedded in the code section (not covered by any instruction)
            for r in sorted(img.relocs):
                if img.in_code(r) and r not in self.owner:
                    v = img.u32(r)
                    if v is not None and img.in_code(v) and v not in self.weak and v not in table_entries:
                        self.weak[v] = "codedata"
                        changed = True
        self.sweep()
        self.partition()

    def sweep(self):
        """Lift code nothing refers to statically (dead code, or code reached only through
        computed pointers). Costs size, removes a class of runtime surprises."""
        img = self.img
        self.sweep_entries = set()
        a = img.code_lo
        while a < img.code_hi:
            if a in self.owner:
                a = self.ins[self.owner[a]].next
                continue
            ins = self.decode(a)
            if ins is None:
                a += 1
                continue
            if FILLER.match(ins.text) and all(b not in self.owner for b in range(a, ins.next)):
                a = ins.next
                continue
            res = self.explore(a, trial=True, sweep=True)
            if res is None or len(res[0]) < 3:
                a += 1
                continue
            self.commit(res)
            self.call_targets.add(a)
            self.sweep_entries.add(a)
        # weak pointers found by the sweep
        for w in list(self.weak):
            if self.weak[w] != "done":
                self.weak[w] = "done"
                if w in self.ins:
                    self.call_targets.add(w)
                elif w not in self.owner:
                    res = self.explore(w, trial=True)
                    if res:
                        self.commit(res)
                        self.call_targets.add(w)

    # ---- functions ------------------------------------------------------------------
    def partition(self):
        table_entries = {t for ts in self.table_addrs.values() for t in ts}
        entries = {e for e in self.call_targets if e in self.ins}
        self.entries = entries
        for e in sorted(entries):
            seen = set()
            work = [e]
            while work:
                a = work.pop()
                if a in seen or a not in self.ins:
                    continue
                seen.add(a)
                ins = self.ins[a]
                succ, _ = self.successors(ins)
                if ins.mn == "jmp" and ins.ops[0][0] == "i":
                    t = ins.ops[0][1]
                    if t in entries and t != e and t not in table_entries:
                        continue  # tail call
                for s in succ:
                    work.append(s)
            self.functions[e] = sorted(seen)

    def report(self):
        img = self.img
        covered = len(self.owner)
        total = img.code_hi - img.code_lo
        mn = collections.Counter(i.mn for i in self.ins.values())
        dup = sum(len(v) for v in self.functions.values())
        lines = [
            f"instructions      {len(self.ins)}",
            f"functions         {len(self.functions)}",
            f"lifted instr      {dup} (with blocks shared between functions duplicated)",
            f"jump tables       {len(self.table_addrs)} ({sum(len(v) for v in self.table_addrs.values())} entries)",
            f"code coverage     {covered}/{total} bytes ({100.0 * covered / total:.1f}%)",
            f"rejected pointers {len(self.rejected)}",
            f"sweep functions   {len(self.sweep_entries)}",
            f"overlapped instr  {len(self.overlaps)}",
            f"distinct mnemonics {len(mn)}",
        ]
        return "\n".join(lines), mn


def analyse(path, extra_roots=()):
    img = Image(path)
    an = Analysis(img)
    an.run(extra_roots)
    return an
