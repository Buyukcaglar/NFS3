"""C emitter: turns analysed x86 functions into C over the Cpu struct in src/x86/x86.h."""
import os
import collections
import re

from analysis import JCC, SUSPECT, TERMINATORS

# Functions with a native version on the hot path (src/runtime/native.c): hand-written equivalents
# that read and write guest memory in bulk. On the PS3 every guest float the lifted code touches goes
# integer register -> memory -> float register, a load-hit-store stall on the Cell each time.
NATIVE = {
    0x4bf4c0,   # transform an array of points (3x3 matrix, translation), project, clip outcodes
    0x4c12e0,   # draw a quad: trivial reject, or depth from rhw and straight to the driver (clipping stays lifted)
    0x4c79a0,   # join the depth buckets into one polygon list
    0x433840,   # send a run of polygons: cached driver states, UV copies, the quad routine
    0x41b300,   # a track chunk's polygons into render records: depth limit, clip, back faces, textures
    0x4e03b0,   # points through a 3x3 matrix
    0x4e0210,   # dot products with one vector
    0x49da30,   # light a car part's vertices
    0x49db70,   # environment-map coordinates for a car part
    0x49dbf0,   # queue a car part's visible triangles
    0x434380,   # draw the queued car triangles
    0x5033e5,   # the MMX copy behind memmove
    0x51f7ad,   # MMX sound mixing into a stereo buffer
}

C_, P_, A_, Z_, S_, O_ = 1, 2, 4, 8, 16, 32
ALL = 63
FLAGN = {C_: "CF", P_: "PF", A_: "AF", Z_: "ZF", S_: "SF", O_: "OF"}

RN = ["EAX", "ECX", "EDX", "EBX", "ESP", "EBP", "ESI", "EDI"]
R32 = {n: i for i, n in enumerate(["eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"])}
R16 = {n: i for i, n in enumerate(["ax", "cx", "dx", "bx", "sp", "bp", "si", "di"])}
R8L = {n: i for i, n in enumerate(["al", "cl", "dl", "bl"])}
R8H = {n: i for i, n in enumerate(["ah", "ch", "dh", "bh"])}
SEGS = ("es", "cs", "ss", "ds", "fs", "gs")

COND = {
    "o": ("OF", O_), "no": ("!OF", O_), "b": ("CF", C_), "ae": ("!CF", C_),
    "e": ("ZF", Z_), "ne": ("!ZF", Z_), "be": ("(CF | ZF)", C_ | Z_), "a": ("!(CF | ZF)", C_ | Z_),
    "s": ("SF", S_), "ns": ("!SF", S_), "p": ("PF", P_), "np": ("!PF", P_),
    "l": ("(SF != OF)", S_ | O_), "ge": ("(SF == OF)", S_ | O_),
    "le": ("(ZF | (SF != OF))", Z_ | S_ | O_), "g": ("(!ZF & (SF == OF))", Z_ | S_ | O_),
}
ALU = {"add": "+", "adc": "+", "sub": "-", "sbb": "-", "cmp": "-", "and": "&", "or": "|", "xor": "^", "test": "&"}
ALU_KIND = {"add": "add", "adc": "adc", "sub": "sub", "sbb": "sbb", "cmp": "sub", "and": "logic", "or": "logic", "xor": "logic", "test": "logic"}
STRINGS = {"movs": "x86_movs", "stos": "x86_stos", "lods": "x86_lods", "scas": "x86_scas", "cmps": "x86_cmps"}
FARITH = {"fadd": ("+", 0), "fmul": ("*", 0), "fsub": ("-", 0), "fsubr": ("-", 1), "fdiv": ("/", 0), "fdivr": ("/", 1)}
MMX2 = {
    "paddw", "paddd", "paddsw", "pmulhw", "pmaddwd", "packuswb", "packsswb", "packssdw",
    "punpcklbw", "punpckhbw", "punpcklwd", "punpckhwd", "punpckldq", "punpckhdq",
}
MMXSH = {"psrlw", "psrld", "psrad", "pslld", "psrlq", "psllq"}
MMXLOGIC = {"pand": "&", "por": "|", "pxor": "^"}


def split_rep(mn):
    parts = mn.split()
    if len(parts) == 2 and parts[0] in ("rep", "repe", "repne"):
        return parts[0], parts[1]
    return None, mn


def string_base(mn):
    rep, m = split_rep(mn)
    if m[:4] in STRINGS and m[4:] in ("b", "w", "d"):
        size = {"b": 1, "w": 2, "d": 4}[m[4:]]
        if m[:4] in ("scas", "cmps"):
            r = 0 if rep is None else 2 if rep == "repne" else 1
        else:
            r = 0 if rep is None else 1
        return m[:4], size, r
    return None


def flag_effect(ins):
    """(kills, uses) for liveness. 'kills' are flags certainly overwritten or left undefined."""
    mn = ins.mn[5:] if ins.mn.startswith("lock ") else ins.mn
    ops = ins.ops
    if mn in ("add", "sub", "cmp", "and", "or", "xor", "test", "neg", "xadd"):
        return ALL, 0
    if mn in ("adc", "sbb"):
        return ALL, C_
    if mn in ("inc", "dec"):
        return ALL & ~C_, 0
    if mn in ("shl", "sal", "shr", "sar"):
        if len(ops) < 2:
            return ALL, 0
        if ops[1][0] == "i":
            return (ALL, 0) if ops[1][1] & 31 else (0, 0)
        return 0, 0
    if mn in ("rol", "ror"):
        if len(ops) == 2 and ops[1][0] == "i" and ops[1][1] & 31:
            return C_ | O_, 0
        if len(ops) < 2:
            return C_ | O_, 0
        return 0, 0
    if mn in ("rcl", "rcr"):
        return C_ | O_, C_
    if mn in ("shld", "shrd"):
        if ops[2][0] == "i" and ops[2][1] & 31:
            return ALL, 0
        return 0, 0
    if mn in ("mul", "imul", "div", "idiv", "bsf", "bsr", "popfd"):
        return ALL, 0
    if mn in ("bt", "bts", "btr", "btc"):
        return C_, 0
    if mn == "sahf":
        return S_ | Z_ | A_ | P_ | C_, 0
    if mn == "lahf":
        return 0, S_ | Z_ | A_ | P_ | C_
    if mn == "pushfd":
        return 0, ALL
    if mn in ("clc", "stc"):
        return C_, 0
    if mn == "cmc":
        return C_, C_
    if mn in JCC:
        if mn in ("loope", "loopne"):
            return 0, Z_
        if mn in ("jecxz", "jcxz", "loop"):
            return 0, 0
        return 0, COND[mn[1:]][1]
    if mn.startswith("set") and mn[3:] in COND:
        return 0, COND[mn[3:]][1]
    if mn.startswith("cmov") and mn[4:] in COND:
        return 0, COND[mn[4:]][1]
    sb = string_base(mn)
    if sb and sb[0] in ("scas", "cmps"):
        return (ALL, 0) if sb[2] == 0 else (0, 0)
    return 0, 0


# ---- register effects (bit i = RN[i]) --------------------------------------------------------
RALL = 0xFF
R_ESP = 1 << 4
# instructions whose only register reads and writes are their operands (and ESP); anything else
# is looked up in _R_IMPLICIT, or counts as reading every register
_R_PLAIN = {
    "mov", "lea", "movzx", "movsx", "add", "adc", "sub", "sbb", "cmp", "and", "or", "xor", "test", "inc", "dec",
    "neg", "not", "shl", "sal", "shr", "sar", "rol", "ror", "rcl", "rcr", "shld", "shrd", "xchg", "xadd",
    "lock xadd", "bswap", "bt", "bts", "btr", "btc", "bsf", "bsr", "jmp", "call", "ret", "push", "pop", "nop",
    "clc", "stc", "cmc", "cld", "std", "wait", "emms", "fnclex", "pushfd", "popfd", "movq", "movd", "int3",
    "int", "les",
} | set(MMX2) | set(MMXSH) | set(MMXLOGIC)
_R_WRITE_ONLY = {"mov", "lea", "movzx", "movsx", "pop", "movd"}   # a full 32-bit register destination is not read
_R_ALU_DEST = {"add", "adc", "sub", "sbb", "and", "or", "xor", "inc", "dec", "neg", "not", "shl", "sal", "shr",
               "sar", "rol", "ror", "rcl", "rcr", "shld", "shrd", "bswap", "xadd", "lock xadd"}
_EAX, _ECX, _EDX, _EBX, _EBP, _ESI, _EDI = 1, 2, 4, 8, 32, 64, 128
_R_IMPLICIT = {   # mnemonic: (extra uses, kills)
    "cdq": (_EAX, _EDX), "cwd": (_EAX | _EDX, 0), "cwde": (_EAX, 0), "cbw": (_EAX, 0),
    "leave": (_EBP, 0), "sahf": (_EAX, 0), "lahf": (_EAX, 0), "rdtsc": (0, _EAX | _EDX),
    "cpuid": (_EAX | _ECX, 0), "pushal": (RALL, 0), "popal": (0, RALL & ~R_ESP),
    "jecxz": (_ECX, 0), "jcxz": (_ECX, 0), "loop": (_ECX, 0), "loope": (_ECX, 0), "loopne": (_ECX, 0),
}


def _op_regs(op):
    if op[0] == "r":
        n = op[1]
        for t in (R32, R16, R8L, R8H):
            if n in t:
                return 1 << t[n]
        return 0
    if op[0] == "m":
        m = 0
        if op[2]:
            m |= 1 << R32[op[2]]
        if op[3]:
            m |= 1 << R32[op[3]]
        return m
    return 0


def reg_effect(ins):
    """(kills, uses) of the guest registers, for the register liveness. Uses may be too many,
    kills never too many."""
    mn, ops = ins.mn, ins.ops
    uses = 0
    for op in ops:
        uses |= _op_regs(op)
    kills = 0
    full = ops and ops[0][0] == "r" and ops[0][1] in R32
    if mn in JCC and mn not in _R_IMPLICIT:
        return 0, uses
    if mn.startswith("set") and mn[3:] in COND or mn.startswith("cmov") and mn[4:] in COND:
        return 0, uses
    if mn[0] == "f" and mn != "fnstsw" or mn == "fnstsw":
        return 0, uses                       # x87: operand addresses; fnstsw ax writes half of EAX
    if mn in _R_IMPLICIT:
        u, k = _R_IMPLICIT[mn]
        return k, uses | u
    if mn in ("mul", "imul", "div", "idiv"):
        if mn == "imul" and len(ops) >= 2:
            if len(ops) == 3 and full:       # imul r32, r/m, imm: the destination is only written
                return 1 << R32[ops[0][1]], _op_regs(ops[1])
            return 0, uses
        return 0, uses | _EAX | _EDX
    if string_base(mn) or mn.startswith("rep") :
        return 0, uses | _EAX | _ECX | _ESI | _EDI
    if mn not in _R_PLAIN:
        return 0, RALL                       # unknown: reads everything
    if full and mn in _R_WRITE_ONLY:
        d = 1 << R32[ops[0][1]]
        u = 0
        for op in ops[1:]:
            u |= _op_regs(op)
        return d, u
    if full and mn in ("xor", "sub") and len(ops) == 2 and ops[1][0] == "r" and ops[1][1] == ops[0][1]:
        return 1 << R32[ops[0][1]], 0        # xor r, r: zero, reads nothing
    return 0, uses


class Unsupported(Exception):
    pass


# fcom / fcomp / fcompp / ftst; fnstsw ax; sahf; jcc: the jump tests the compare's condition codes
# (kept in a local, x87_cc) directly. fnstsw and sahf go when nothing after the jump reads EAX or
# their flags. sahf puts C0 in CF, C2 in PF, C3 in ZF.
FCMP_FIRST = {"fcom", "fcomp", "fcompp", "fucom", "fucomp", "fucompp", "ftst"}
FCMP_JCC = {"e": "(x87_cc & 0x4000)", "ne": "!(x87_cc & 0x4000)", "b": "(x87_cc & 0x0100)", "ae": "!(x87_cc & 0x0100)",
            "be": "(x87_cc & 0x4100)", "a": "!(x87_cc & 0x4100)", "p": "(x87_cc & 0x0400)", "np": "!(x87_cc & 0x0400)"}


# cmp / test directly followed by a conditional jump: one C comparison of the operands instead of
# flags computed and then combined (a signed "jl" was SF != OF, about a dozen host instructions).
# The flags are then only computed where something after the jump still reads them.
FUSE_CMP = {"e": "a_ == b_", "ne": "a_ != b_", "b": "a_ < b_", "ae": "a_ >= b_", "be": "a_ <= b_", "a": "a_ > b_",
            "l": "(S)a_ < (S)b_", "ge": "(S)a_ >= (S)b_", "le": "(S)a_ <= (S)b_", "g": "(S)a_ > (S)b_",
            "s": "(S)(T)(a_ - b_) < 0", "ns": "(S)(T)(a_ - b_) >= 0"}
FUSE_TEST = {"e": "r_ == 0", "ne": "r_ != 0", "s": "(S)r_ < 0", "ns": "(S)r_ >= 0", "l": "(S)r_ < 0", "ge": "(S)r_ >= 0",
             "le": "(S)r_ <= 0", "g": "(S)r_ > 0", "b": "0", "ae": "1", "be": "r_ == 0", "a": "r_ != 0"}


class Lifter:
    def __init__(self, an, prefix):
        self.an = an
        self.prefix = prefix
        self.entries = an.entries
        self.table_entries = {t for ts in an.table_addrs.values() for t in ts}
        self.import_index = {}
        self.import_list = []
        for slot, (dll, name) in sorted(an.img.imports.items()):
            self.import_index[slot] = len(self.import_list)
            self.import_list.append((slot, dll, name))
        self.unsupported = collections.Counter()
        self.effects = {a: flag_effect(i) for a, i in an.ins.items()}
        self.need = collections.defaultdict(int)        # flags a function must leave valid at ret
        self.entry_live = collections.defaultdict(int)  # flags a function reads before writing
        self.need_indirect = 0
        self.live = {}                                  # entry -> {addr: live_out}
        # the same for the guest registers (bit i = RN[i])
        self.reffects = {a: reg_effect(i) for a, i in an.ins.items()}
        self.rneed = collections.defaultdict(int)
        self.rentry = collections.defaultdict(int)
        self.rneed_indirect = 0
        self.rlive = {}
        self.chp = self.find_chp()

    CHP = 0x4dfd56                                      # Watcom __CHP in this nfs3.exe

    def x87_touchers(self):
        """Entries that may use the x87 stack: an x87 instruction of their own, an indirect call or a
        call into undecoded code, or a call (or tail jump) to such an entry. A call to any other
        function leaves the stack alone, so the caller may keep its x87 values in locals across it."""
        if hasattr(self, "_x87_touch"):
            return self._x87_touch
        touch, calls = set(), {}
        for e, addrs in self.an.functions.items():
            inset, cs = set(addrs), set()
            for a in addrs:
                ins = self.an.ins[a]
                if ins.mn.startswith("f") or ins.mn == "wait":
                    touch.add(e)
                elif ins.mn in ("call", "jmp"):
                    if ins.ops[0][0] == "i":
                        t = ins.ops[0][1]
                        if t in self.entries and t not in inset:
                            cs.add(t)
                        elif ins.mn == "call" and t not in inset:
                            touch.add(e)
                    elif ins.mn == "call" or ins.addr not in self.an.tables:
                        touch.add(e)            # indirect call or jump, import
            calls[e] = cs
        changed = True
        while changed:
            changed = False
            for e, cs in calls.items():
                if e not in touch and any(t in touch or t not in calls for t in cs):
                    touch.add(e)
                    changed = True
        self._x87_touch = touch
        return touch

    def find_chp(self):
        """__CHP's address if its code is exactly the expected one (else calls stay calls)"""
        body = self.an.functions.get(self.CHP)
        if not body:
            return None
        ins = [self.an.ins[a] for a in body]
        want = ["push 0xc3f", "fnstcw word ptr [esp + 2]", "fldcw word ptr [esp]", "frndint",
                "fldcw word ptr [esp + 2]", "lea esp, [esp + 4]", "ret"]
        return self.CHP if [i.text for i in ins] == want else None

    def fname(self, a):
        return f"{self.prefix}_{a:08x}"

    # ---- flag liveness ------------------------------------------------------------
    def is_tail(self, entry, ins):
        if ins.mn == "jmp" and ins.ops[0][0] == "i":
            t = ins.ops[0][1]
            return t in self.entries and t != entry and t not in self.table_entries
        return False

    def flow(self, entry):
        """Per function: list of (ins, intra successors, exit kind, exit target)."""
        addrs = self.an.functions[entry]
        inset = set(addrs)
        out = []
        for a in addrs:
            ins = self.an.ins[a]
            succ, call = self.an.successors(ins)
            kind = None
            target = None
            if ins.mn == "ret":
                kind = "ret"
                succ = []
            elif ins.mn == "jmp":
                if self.is_tail(entry, ins) and ins.ops[0][1] not in inset:
                    kind, target, succ = "tail", ins.ops[0][1], []
                elif ins.ops[0][0] != "i" and ins.addr not in self.an.tables:
                    kind, succ = "itail", []
            elif ins.mn == "call":
                if call is not None:
                    kind, target = "call", call
                elif ins.ops[0][0] != "i":
                    kind = "icall"
            # jumps that leave the function for another entry (conditional, jump table, or ones
            # is_tail turned down) run that function in place of the rest: tail exits too
            xt = [s for s in succ if s not in inset and s in self.entries] if kind not in ("tail", "call") else []
            out.append((ins, [s for s in succ if s in inset], kind, target, xt))
        return out

    def liveness(self):
        flows = {e: self.flow(e) for e in self.an.functions}
        callers = collections.defaultdict(set)
        tails = collections.defaultdict(set)
        for e, fl in flows.items():
            for ins, _, kind, target, xt in fl:
                if kind == "call":
                    callers[target].add(e)
                elif kind == "tail":
                    callers[target].add(e)
                    tails[e].add(target)
                for t in xt:
                    callers[t].add(e)
                    tails[e].add(t)
        work = collections.deque(flows)
        queued = set(flows)
        rounds = 0
        while work:
            e = work.popleft()
            queued.discard(e)
            rounds += 1
            fl = flows[e]
            live_in = {}
            live_out = {}
            changed = True
            need = self.need[e] | self.need_indirect
            while changed:
                changed = False
                for ins, succ, kind, target, xt in reversed(fl):
                    lo = 0
                    for s in succ:
                        lo |= live_in.get(s, 0)
                    for t in xt:
                        lo |= self.entry_live[t]
                    kills, uses = self.effects[ins.addr]
                    if kind == "ret":
                        lo = need
                    elif kind == "tail":
                        lo = 0
                        uses = self.entry_live[target]
                    elif kind == "itail":
                        lo = 0
                    elif kind == "call":
                        kills, uses = ALL, self.entry_live[target]
                    elif kind == "icall":
                        kills, uses = ALL, 0
                    li = uses | (lo & ~kills)
                    if live_out.get(ins.addr) != lo or live_in.get(ins.addr) != li:
                        live_out[ins.addr] = lo
                        live_in[ins.addr] = li
                        changed = True
            self.live[e] = live_out
            # propagate requirements
            for ins, _, kind, target, xt in fl:
                lo = live_out.get(ins.addr, 0)
                if kind == "itail" and need & ~self.need_indirect:
                    # an indirect tail jump: whatever runs there must leave this function's flags
                    self.need_indirect |= need
                    for f in flows:
                        if f not in queued:
                            work.append(f); queued.add(f)
                if kind == "call" and lo & ~self.need[target]:
                    self.need[target] |= lo
                    if target in flows and target not in queued:
                        work.append(target); queued.add(target)
                elif kind == "icall" and lo & ~self.need_indirect:
                    self.need_indirect |= lo
                    for f in flows:
                        if f not in queued:
                            work.append(f); queued.add(f)
            for t in tails[e]:
                if need & ~self.need[t]:
                    self.need[t] |= need
                    if t in flows and t not in queued:
                        work.append(t); queued.add(t)
            el = live_in.get(e, 0)
            if el != self.entry_live[e]:
                self.entry_live[e] = el
                for cal in callers[e]:
                    if cal not in queued:
                        work.append(cal); queued.add(cal)
        return rounds

    def indirect_targets(self, flows):
        """Functions that may be entered other than by a direct call or jump: their address is
        stored somewhere (relocated value), the sweep found them, or nothing calls them (roots)."""
        ref = self.an.referenced_addrs()
        called = set()
        for fl in flows.values():
            for ins, _, kind, target, xt in fl:
                if kind in ("call", "tail"):
                    called.add(target)
                called.update(xt)
        sweep = getattr(self.an, "sweep_entries", set())
        return {e for e in self.an.functions if e in ref or e in sweep or e not in called}

    def reg_liveness(self):
        """Which guest registers a function reads before writing (rentry) and must leave valid at
        return (rneed). As liveness(), but indirect calls read every register, and what is read
        after them only has to come back from functions that can be called indirectly. Those
        always return EAX and EDX and keep EBX, EBP, ESI and EDI, as Windows callbacks must (the
        runtime and the imports call some of them). Imports (host code) read only the stack and
        leave the Cpu's registers to the caller: they are spilled and reloaded in full there."""
        import preserve
        flows = {e: self.flow(e) for e in self.an.functions}
        self.indirect = self.indirect_targets(flows)
        # registers each function gives back unchanged: callers keep them across the call
        self.pres, self.pops = preserve.analyse(self)
        P = self.pres
        base = _EAX | _EDX | _EBX | _EBP | _ESI | _EDI
        for e in self.indirect:
            self.rneed[e] |= base
        callers = collections.defaultdict(set)
        tails = collections.defaultdict(set)
        for e, fl in flows.items():
            for ins, _, kind, target, xt in fl:
                if kind in ("call", "tail"):
                    callers[target].add(e)
                if kind == "tail":
                    tails[e].add(target)
                for t in xt:
                    callers[t].add(e)
                    tails[e].add(t)
        work = collections.deque(flows)
        queued = set(flows)
        rounds = 0
        while work:
            e = work.popleft()
            queued.discard(e)
            rounds += 1
            fl = flows[e]
            live_in, live_out = {}, {}
            need = self.rneed[e] | (self.rneed_indirect if e in self.indirect else 0)
            changed = True
            while changed:
                changed = False
                for ins, succ, kind, target, xt in reversed(fl):
                    lo = 0
                    for s_ in succ:
                        lo |= live_in.get(s_, 0)
                    for t in xt:
                        lo |= self.rentry[t]
                    kills, uses = self.reffects[ins.addr]
                    imp = kind in ("icall", "itail") and self.import_of(ins.ops[0]) is not None
                    if kind == "ret":
                        lo = need
                    elif kind == "tail":
                        lo, uses = 0, uses | self.rentry[target]
                    elif kind == "itail":
                        lo, uses = 0, (need | uses) if imp else RALL
                    elif kind == "call":
                        kills, uses = RALL & ~P.get(target, 0), uses | self.rentry[target]
                    elif kind == "icall":
                        kills, uses = (0, uses) if imp else (RALL, RALL)
                    li = uses | (lo & ~kills)
                    if live_out.get(ins.addr) != lo or live_in.get(ins.addr) != li:
                        live_out[ins.addr] = lo
                        live_in[ins.addr] = li
                        changed = True
            self.rlive[e] = live_out
            for ins, _, kind, target, xt in fl:
                lo = live_out.get(ins.addr, 0)
                if kind == "call" and lo & ~P.get(target, 0) & ~self.rneed[target]:
                    self.rneed[target] |= lo & ~P.get(target, 0)
                    if target in flows and target not in queued:
                        work.append(target); queued.add(target)
                elif kind in ("icall", "itail") and self.import_of(ins.ops[0]) is None:
                    m = lo if kind == "icall" else need
                    if m & ~self.rneed_indirect:
                        self.rneed_indirect |= m
                        for f in self.indirect:
                            if f in flows and f not in queued:
                                work.append(f); queued.add(f)
            for t in tails[e]:
                if need & ~self.rneed[t]:
                    self.rneed[t] |= need
                    if t in flows and t not in queued:
                        work.append(t); queued.add(t)
            el = live_in.get(e, 0)
            if el != self.rentry[e]:
                self.rentry[e] = el
                for cal in callers[e]:
                    if cal not in queued:
                        work.append(cal); queued.add(cal)
        return rounds

    def native_return_live(self, slots=(0x9ef900, 0x9efa00)):
        """For the PC check build's native log only (nothing generated changes): after each direct
        call to a NATIVE routine, the registers its caller reads back from the Cpu (return address ->
        mask, ESP always in; not those the routine is shown to give back unchanged, which the caller
        keeps itself). As reg_liveness, with one difference: an indirect call through the renderer
        table (slots in [lo, hi)) reads only the stack and writes only EAX. Those slots hold the
        driver's entries, host code taking stack arguments (src/thrash/thrash.c); reg_liveness has to
        assume any indirect call reads every register."""
        P = self.pres
        out = {}
        callers = {e for e in self.an.functions
                   for a in self.an.functions[e]
                   if self.an.ins[a].mn == "call" and self.an.successors(self.an.ins[a])[1] in NATIVE}
        for e in callers:
            fl = self.flow(e)
            need = self.rneed[e] | (self.rneed_indirect if e in self.indirect else 0)
            live_in, live_out = {}, {}
            changed = True
            while changed:
                changed = False
                for ins, succ, kind, target, xt in reversed(fl):
                    lo = 0
                    for s_ in succ:
                        lo |= live_in.get(s_, 0)
                    for t in xt:
                        lo |= self.rentry[t]
                    kills, uses = self.reffects[ins.addr]
                    op = ins.ops[0] if ins.ops else None
                    imp = kind in ("icall", "itail") and self.import_of(op) is not None
                    drv = (kind == "icall" and op[0] == "m" and op[2] is None and op[3] is None
                           and slots[0] <= op[5] < slots[1])
                    if kind == "ret":
                        lo = need
                    elif kind == "tail":
                        lo, uses = 0, uses | self.rentry[target]
                    elif kind == "itail":
                        lo, uses = 0, (need | uses) if imp else RALL
                    elif kind == "call":
                        kills, uses = RALL & ~P.get(target, 0), uses | self.rentry[target]
                    elif drv:
                        kills, uses = _EAX, uses | R_ESP
                    elif kind == "icall":
                        kills, uses = (0, uses) if imp else (RALL, RALL)
                    li = uses | (lo & ~kills)
                    if live_out.get(ins.addr) != lo or live_in.get(ins.addr) != li:
                        live_out[ins.addr] = lo
                        live_in[ins.addr] = li
                        changed = True
            for ins, _, kind, target, _ in fl:
                if kind == "call" and target in NATIVE:   # less what the routine gives back unchanged:
                    # the generated caller keeps its own copy of those (X86_CALLM reload mask)
                    out[ins.next] = (live_out.get(ins.addr, RALL) & ~P.get(target, 0)) | R_ESP
        return out

    # ---- operands -----------------------------------------------------------------
    def ea(self, op):
        _, seg, base, index, scale, disp, _ = op
        parts = []
        if seg in ("fs", "gs"):
            parts.append("c->fs_base")
        if base:
            parts.append(RN[R32[base]])
        if index:
            parts.append(RN[R32[index]] if scale == 1 else f"{RN[R32[index]]} * {scale}u")
        if disp or not parts:
            parts.append(f"0x{disp:x}u")
        return " + ".join(parts)

    def prep(self, ins):
        """Return (decls, readers, writers) for each operand; memory addresses are evaluated once."""
        decls, rds, wrs = [], [], []
        for k, op in enumerate(ins.ops):
            if op[0] == "r":
                name, size = op[1], op[2]
                if name in R32:
                    r = RN[R32[name]]
                    rds.append(r)
                    wrs.append(lambda v, r=r: f"{r} = {v};")
                elif name in R16:
                    r = RN[R16[name]]
                    rds.append(f"(uint16_t){r}")
                    wrs.append(lambda v, r=r: f"{r} = ({r} & 0xFFFF0000u) | (uint16_t)({v});")
                elif name in R8L:
                    r = RN[R8L[name]]
                    rds.append(f"(uint8_t){r}")
                    wrs.append(lambda v, r=r: f"{r} = ({r} & 0xFFFFFF00u) | (uint8_t)({v});")
                elif name in R8H:
                    r = RN[R8H[name]]
                    rds.append(f"(uint8_t)({r} >> 8)")
                    wrs.append(lambda v, r=r: f"{r} = ({r} & 0xFFFF00FFu) | ((uint32_t)(uint8_t)({v}) << 8);")
                elif name.startswith("mm"):
                    r = f"c->mm[{int(name[2:])}]"
                    rds.append(r)
                    wrs.append(lambda v, r=r: f"{r} = {v};")
                elif name.startswith("st"):
                    i = int(name[3]) if "(" in name else 0
                    rds.append(f"ST({i})")
                    wrs.append(lambda v, i=i: f"ST({i}) = {v};")
                elif name in SEGS:
                    rds.append("0u")
                    wrs.append(lambda v: "")
                else:
                    raise Unsupported(f"register {name}")
            elif op[0] == "i":
                bits = op[2] * 8
                rds.append(f"(uint{bits}_t)0x{op[1] & ((1 << bits) - 1):x}u")
                wrs.append(None)
            else:
                size = op[6]
                decls.append(f"uint32_t m{k} = {self.ea(op)};")
                if size in (1, 2, 4, 8):
                    rds.append(f"LD{size * 8}(m{k})")
                    wrs.append(lambda v, k=k, size=size: f"ST{size * 8}(m{k}, {v});")
                else:
                    rds.append(None)
                    wrs.append(None)
        return decls, rds, wrs

    @staticmethod
    def bits(op):
        return (op[6] if op[0] == "m" else op[2]) * 8

    # ---- flags --------------------------------------------------------------------
    def flags(self, kind, bits, live):
        if not live:
            return ""
        sh = bits - 1
        sign = 1 << sh
        out = []
        cf = {"add": "r < a", "adc": "(r < a) | (cin & (r == a))", "sub": "a < b",
              "sbb": "(a < b) | (cin & (a == b))", "logic": "0", "neg": "a != 0"}
        of = {"add": f"(((a ^ r) & (b ^ r)) >> {sh}) & 1", "sub": f"(((a ^ b) & (a ^ r)) >> {sh}) & 1",
              "logic": "0", "inc": f"r == 0x{sign:x}u", "dec": f"r == 0x{sign - 1:x}u", "neg": f"a == 0x{sign:x}u"}
        of["adc"], of["sbb"] = of["add"], of["sub"]
        af = {"logic": "0", "inc": "(r & 15) == 0", "dec": "(r & 15) == 15", "neg": "(r & 15) != 0"}
        if live & C_ and kind in cf:
            out.append(f"CF = {cf[kind]};")
        if live & O_:
            out.append(f"OF = {of[kind]};")
        if live & A_:
            out.append(f"AF = {af.get(kind, '((a ^ b ^ r) >> 4) & 1')};")
        if live & Z_:
            out.append("ZF = r == 0;")
        if live & S_:
            out.append(f"SF = (r >> {sh}) & 1;")
        if live & P_:
            out.append("PF = PAR(r);")
        return " ".join(out)

    # ---- control helpers ----------------------------------------------------------
    def goto(self, target):
        if target in self.cur_set:
            return f"goto L_{target:08x};"
        if target in self.entries:
            return f"{{ X86_TICK(); X86_TAILM(0x{self.entry_live[target]:x}, 0x{self.rentry[target] | R_ESP:x}, {self.fname(target)}(c)); }}"
        return f'TRAP(0x{target:x}u, "jump to undecoded code");'

    def import_of(self, op):
        if op[0] == "m" and op[2] is None and op[3] is None and op[1] in (None, "ds") and op[5] in self.import_index:
            return self.import_index[op[5]]
        return None

    # ---- one instruction ----------------------------------------------------------
    def lift(self, ins, live):
        mn = ins.mn[5:] if ins.mn.startswith("lock ") else ins.mn
        ops = ins.ops
        if mn in SUSPECT or mn in ("int3", "hlt", "ud2", "retf", "iretd"):
            return f'TRAP(0x{ins.addr:x}u, "{mn}");'
        decls, rd, wr = self.prep(ins)
        D = " ".join(decls)
        n = len(ops)
        b0 = self.bits(ops[0]) if n else 0
        T = f"uint{b0}_t" if b0 in (8, 16, 32, 64) else None

        def blk(body):
            return f"{{ {D} {body} }}" if D else f"{{ {body} }}"

        if mn in ("nop", "wait", "emms", "fnclex", "fwait", "lock"):
            return ";"
        if mn == "mov":
            if ops[0][0] == "r" and ops[0][1] in SEGS:
                return ";"
            return blk(wr[0](rd[1]))
        if mn == "lea":
            return blk(wr[0]("m1")) if b0 == 32 else blk(wr[0]("(uint16_t)m1"))
        if mn in ("movzx", "movsx"):
            sb = self.bits(ops[1])
            src = rd[1] if mn == "movzx" else f"(int{b0}_t)(int{sb}_t){rd[1]}"
            return blk(wr[0](f"({T}){src}"))
        if mn in ALU:
            kind = ALU_KIND[mn]
            cin = "uint32_t cin = CF; " if mn in ("adc", "sbb") else ""
            extra = (" + cin" if mn == "adc" else " - cin" if mn == "sbb" else "")
            body = f"{cin}{T} a = {rd[0]}, b = ({T}){rd[1]}; {T} r = ({T})(a {ALU[mn]} b{extra}); "
            if mn not in ("cmp", "test"):
                body += wr[0]("r") + " "
            body += self.flags(kind, b0, live)
            return blk(body)
        if mn in ("inc", "dec"):
            body = f"{T} r = ({T})({rd[0]} {'+' if mn == 'inc' else '-'} 1); {wr[0]('r')} " + self.flags(mn, b0, live & ~C_)
            return blk(body)
        if mn == "neg":
            return blk(f"{T} a = {rd[0]}; {T} r = ({T})(0 - a); {wr[0]('r')} " + self.flags("neg", b0, live))
        if mn == "not":
            return blk(wr[0](f"({T})~{rd[0]}"))
        if mn in ("shl", "sal", "shr", "sar", "rol", "ror"):
            cnt = rd[1] if n == 2 else "1"
            sh = b0 - 1
            body = f"uint32_t n = (uint32_t){cnt} & 31; if (n) {{ {T} a = {rd[0]}; {T} r; "
            fl = []
            if mn in ("shl", "sal"):
                body += f"uint64_t t = (uint64_t)a << n; r = ({T})t; "
                if live & C_: fl.append(f"CF = (t >> {b0}) & 1;")
                if live & O_: fl.append(f"OF = ((r >> {sh}) ^ (t >> {b0})) & 1;")
            elif mn == "shr":
                body += f"r = ({T})((uint32_t)a >> n); "
                if live & C_: fl.append("CF = ((uint32_t)a >> (n - 1)) & 1;")
                if live & O_: fl.append(f"OF = (a >> {sh}) & 1;")
            elif mn == "sar":
                body += f"r = ({T})((int32_t)(int{b0}_t)a >> n); "
                if live & C_: fl.append(f"CF = ((int32_t)(int{b0}_t)a >> (n - 1)) & 1;")
                if live & O_: fl.append("OF = 0;")
            else:
                body += f"n %= {b0}; "
                if mn == "rol":
                    body += f"r = n ? ({T})((a << n) | ((uint32_t)a >> ({b0} - n))) : a; "
                    if live & C_: fl.append("CF = r & 1;")
                    if live & O_: fl.append(f"OF = ((r >> {sh}) ^ r) & 1;")
                else:
                    body += f"r = n ? ({T})(((uint32_t)a >> n) | (a << ({b0} - n))) : a; "
                    if live & C_: fl.append(f"CF = (r >> {sh}) & 1;")
                    if live & O_: fl.append(f"OF = ((r >> {sh}) ^ (r >> {sh - 1})) & 1;")
            body += wr[0]("r") + " "
            if mn not in ("rol", "ror"):
                if live & Z_: fl.append("ZF = r == 0;")
                if live & S_: fl.append(f"SF = (r >> {sh}) & 1;")
                if live & P_: fl.append("PF = PAR(r);")
                if live & A_: fl.append("AF = 0;")
            return blk(body + " ".join(fl) + " }")
        if mn in ("rcl", "rcr"):
            cnt = rd[1] if n == 2 else "1"
            return blk(wr[0](f"({T})x86_{mn}(c, {rd[0]}, {cnt}, {b0})"))
        if mn in ("shld", "shrd"):
            return blk(wr[0](f"({T})x86_{mn}(c, {rd[0]}, {rd[1]}, {rd[2]}, {b0})"))
        if mn == "imul" and n >= 2:
            a, b = (rd[0], rd[1]) if n == 2 else (rd[1], rd[2])
            body = f"int64_t t = (int64_t)(int{b0}_t){a} * (int64_t)(int{b0}_t)({T}){b}; {wr[0](f'({T})t')} "
            if live & (C_ | O_):
                body += f"{{ uint8_t o = t != (int64_t)(int{b0}_t)t; " + ("CF = o; " if live & C_ else "") + ("OF = o; " if live & O_ else "") + "}"
            return blk(body)
        if mn in ("mul", "imul"):
            sx = "" if mn == "mul" else f"(int64_t)(int{b0}_t)"
            fl = ""
            if b0 == 32:
                body = f"uint64_t t = (uint64_t)({sx}EAX * {sx}{rd[0]}); EAX = (uint32_t)t; EDX = (uint32_t)(t >> 32); "
                ov = "EDX != 0" if mn == "mul" else "(int64_t)t != (int64_t)(int32_t)t"
            elif b0 == 16:
                s16 = "" if mn == "mul" else "(int32_t)(int16_t)"
                body = f"uint32_t t = (uint32_t)({s16}(uint16_t)EAX * {s16}{rd[0]}); EAX = (EAX & 0xFFFF0000u) | (t & 0xFFFF); EDX = (EDX & 0xFFFF0000u) | (t >> 16); "
                ov = "(t >> 16) != 0" if mn == "mul" else "(int32_t)t != (int32_t)(int16_t)t"
            else:
                s8 = "" if mn == "mul" else "(int32_t)(int8_t)"
                body = f"uint32_t t = (uint32_t)({s8}(uint8_t)EAX * {s8}{rd[0]}) & 0xFFFF; EAX = (EAX & 0xFFFF0000u) | t; "
                ov = "(t >> 8) != 0" if mn == "mul" else "(int16_t)t != (int16_t)(int8_t)t"
            if live & (C_ | O_):
                fl = f"{{ uint8_t o = {ov}; " + ("CF = o; " if live & C_ else "") + ("OF = o; " if live & O_ else "") + "}"
            return blk(body + fl)
        if mn in ("div", "idiv"):
            return blk(f"x86_{mn}{b0}(c, {rd[0]});")
        if mn == "xadd":
            return blk(f"{T} a = {rd[0]}, b = {rd[1]}; {T} r = ({T})(a + b); {wr[1]('a')} {wr[0]('r')} " + self.flags("add", b0, live))
        if mn == "xchg":
            return blk(f"{T} a = {rd[0]}, b = {rd[1]}; {wr[0]('b')} {wr[1]('a')}")
        if mn == "bswap":
            return blk(wr[0](f"x86_bs32({rd[0]})"))
        if mn == "cwde":
            return "EAX = (uint32_t)(int32_t)(int16_t)EAX;"
        if mn == "cbw":
            return "EAX = (EAX & 0xFFFF0000u) | (uint16_t)(int16_t)(int8_t)EAX;"
        if mn == "cdq":
            return "EDX = (uint32_t)((int32_t)EAX >> 31);"
        if mn == "cwd":
            return "EDX = (EDX & 0xFFFF0000u) | (uint16_t)((int16_t)EAX >> 15);"
        if mn == "push":
            if ops[0][0] == "r" and ops[0][1] in SEGS:
                return "PUSH32(c, 0);"
            if b0 == 16:
                return blk(f"uint16_t v = {rd[0]}; ESP -= 2; ST16(ESP, v);")
            return blk(f"uint32_t v = {rd[0]}; PUSH32(c, v);")
        if mn == "pop":
            if ops[0][0] == "r" and ops[0][1] in SEGS:
                return "ESP += 4;"
            if b0 == 16:
                if ops[0][0] == "m":
                    return f"{{ uint16_t v = LD16(ESP); ESP += 2; {{ {D} {wr[0]('v')} }} }}"
                return f"{{ uint16_t v = LD16(ESP); ESP += 2; {wr[0]('v')} }}"
            if ops[0][0] == "m":
                return f"{{ uint32_t v = POP32(c); {{ {D} {wr[0]('v')} }} }}"
            return f"{{ uint32_t v = POP32(c); {wr[0]('v')} }}"
        if mn == "pushal":
            return "{ uint32_t s = ESP; PUSH32(c, EAX); PUSH32(c, ECX); PUSH32(c, EDX); PUSH32(c, EBX); PUSH32(c, s); PUSH32(c, EBP); PUSH32(c, ESI); PUSH32(c, EDI); }"
        if mn == "popal":
            return "{ EDI = POP32(c); ESI = POP32(c); EBP = POP32(c); ESP += 4; EBX = POP32(c); EDX = POP32(c); ECX = POP32(c); EAX = POP32(c); }"
        if mn == "pushfd":
            return "PUSH32(c, x86_get_eflags(c));"
        if mn == "popfd":
            return "x86_set_eflags(c, POP32(c));"
        if mn == "lahf":
            return "EAX = (EAX & 0xFFFF00FFu) | ((x86_get_eflags(c) & 0xD7u) << 8);"
        if mn == "sahf":
            fl = [f"{FLAGN[f]} = (ah >> {s}) & 1;" for f, s in ((C_, 0), (P_, 2), (A_, 4), (Z_, 6), (S_, 7)) if live & f]
            return "{ uint32_t ah = EAX >> 8; (void)ah; " + " ".join(fl) + " }" if fl else ";"
        if mn == "leave":
            return "{ ESP = EBP; EBP = POP32(c); }"
        if mn.startswith("set") and mn[3:] in COND:
            return blk(wr[0](f"({COND[mn[3:]][0]}) ? 1 : 0"))
        if mn.startswith("cmov") and mn[4:] in COND:
            return blk(f"if ({COND[mn[4:]][0]}) {{ {wr[0](rd[1])} }}")
        if mn in ("bt", "bts", "btr", "btc"):
            pre = ""
            if ops[0][0] == "m" and ops[1][0] == "r":
                pre = f"m0 += (uint32_t)(((int32_t){rd[1]} >> 5) * 4); "
            body = pre + f"{T} a = {rd[0]}; uint32_t n = (uint32_t){rd[1]} & {b0 - 1}; "
            if live & C_:
                body += "CF = (a >> n) & 1; "
            if mn != "bt":
                op = {"bts": "a | ", "btr": "a & ~", "btc": "a ^ "}[mn]
                body += wr[0](f"({T})({op}(({T})1 << n))")
            return blk(body)
        if mn in ("bsf", "bsr"):
            return blk(f"uint32_t a = {rd[1]}; ZF = a == 0; if (a) {{ {wr[0](f'x86_{mn}(a)')} }}")
        if mn == "clc":
            return "CF = 0;"
        if mn == "stc":
            return "CF = 1;"
        if mn == "cmc":
            return "CF ^= 1;"
        if mn == "cld":
            return "DF = 0;"
        if mn == "std":
            return "DF = 1;"
        if mn == "rdtsc":
            return "x86_rdtsc(c);"
        if mn == "cpuid":
            return "x86_cpuid(c);"
        sb = string_base(mn)
        if sb:
            return f"{STRINGS[sb[0]]}(c, {sb[1]}, {sb[2]});"
        if mn.startswith("repne ") or mn.startswith("rep "):
            # 'repne movsb' and friends: the prefix acts as plain rep
            m = mn.split()[1]
            if m[:4] in STRINGS:
                return f"{STRINGS[m[:4]]}(c, {dict(b=1, w=2, d=4)[m[4:]]}, 1);"
        # ---- control flow ----
        if mn in JCC:
            t = ops[0][1]
            if mn == "jecxz":
                cond = "ECX == 0"
            elif mn == "jcxz":
                cond = "(uint16_t)ECX == 0"
            elif mn == "loop":
                cond = "--ECX != 0"
            elif mn == "loope":
                cond = "(--ECX != 0) & ZF"
            elif mn == "loopne":
                cond = "(--ECX != 0) & !ZF"
            else:
                cond = COND[mn[1:]][0]
            return f"if ({cond}) {self.goto(t)}"
        if mn == "jmp":
            if ops[0][0] == "i":
                return self.goto(ops[0][1])
            if ins.addr in self.an.tables:
                _, targets = self.an.tables[ins.addr]
                idx = RN[R32[ops[0][3]]]
                groups = collections.OrderedDict()
                for i, t in enumerate(targets):
                    groups.setdefault(t, []).append(i)
                cases = " ".join("".join(f"case {i}: " for i in idxs) + self.goto(t) for t, idxs in groups.items())
                return f'switch ({idx}) {{ {cases} default: TRAP(0x{ins.addr:x}u, "jump table index out of range"); }}'
            if self.bits(ops[0]) != 32:
                return f'TRAP(0x{ins.addr:x}u, "far jump");'
            k = self.import_of(ops[0])
            if k is not None:
                return f"{{ X86_TICK(); x86_imports[{k}](c); return; }}"
            return blk(f"uint32_t t = {rd[0]}; X86_TICK(); x86_icall(c, t); return;")
        if mn == "call":
            nxt = f"0x{ins.next:x}u"
            if ops[0][0] == "i":
                t = ops[0][1]
                if t == ins.next:
                    return f"PUSH32(c, {nxt});"
                if t == self.chp:
                    # Watcom's __CHP (truncate ST0) in place: its push of 0x0c3f with the saved control
                    # word over the upper half, and the call's return address, land in the same stack
                    # bytes; no flags, the control word ends as it was. The x87 block runs on.
                    return (f"{{ PUSH32(c, {nxt}); X86_TICK(); ST32(ESP - 4u, 0xc3fu); ST16(ESP - 2u, c->fcw); "
                            f"ST(0) = x87_trunc_i(ST(0)); ESP += 4u; }}")
                if t in self.entries:
                    # flags: the callee's inputs go out, the ones read after the call come back
                    rl = self.cur_rlive.get(ins.addr, RALL) & ~self.pres.get(t, 0)   # preserved: kept in place
                    return (f"{{ PUSH32(c, {nxt}); X86_TICK(); X86_CALLM(0x{self.entry_live[t]:x}, 0x{live:x}, "
                            f"0x{self.rentry[t] | R_ESP:x}, 0x{rl | R_ESP:x}, {self.fname(t)}(c)); }}")
                return f'TRAP(0x{ins.addr:x}u, "call to undecoded code");'
            k = self.import_of(ops[0])
            if k is not None:
                return f"{{ PUSH32(c, {nxt}); X86_TICK(); x86_imports[{k}](c); }}"
            return blk(f"uint32_t t = {rd[0]}; PUSH32(c, {nxt}); X86_TICK(); x86_icall(c, t);")
        if mn == "ret":
            return f"{{ ESP += {4 + (ops[0][1] if n else 0)}u; X86_RETM(0x{self.cur_need:x}, 0x{self.cur_rneed | R_ESP:x}, 0x{self.pres.get(self.cur_entry, 0):x}); }}"
        # ---- x87 ----
        if mn[0] == "f":
            return self.lift_x87(ins, D, rd, wr)
        # ---- MMX ----
        if mn in ("movq", "movd"):
            if ops[0][0] == "r" and ops[0][1].startswith("mm"):
                src = rd[1] if (ops[1][0] == "r" and ops[1][1].startswith("mm")) or self.bits(ops[1]) == 64 else f"(uint64_t)(uint32_t){rd[1]}"
                return blk(wr[0](src))
            return blk(wr[0](rd[1] if mn == "movq" else f"(uint32_t){rd[1]}"))
        if mn in MMX2:
            src = rd[1] if self.bits(ops[1]) == 64 or ops[1][0] == "r" else f"(uint64_t){rd[1]}"
            return blk(wr[0](f"mmx_{mn}({rd[0]}, {src})"))
        if mn in MMXSH:
            return blk(wr[0](f"mmx_{mn}({rd[0]}, (uint32_t){rd[1]})"))
        if mn in MMXLOGIC:
            return blk(wr[0](f"{rd[0]} {MMXLOGIC[mn]} {rd[1]}"))
        raise Unsupported(mn)

    def lift_x87(self, ins, D, rd, wr):
        mn, ops = ins.mn, ins.ops
        n = len(ops)

        def blk(body):
            return f"{{ {D} {body} }}" if D else f"{{ {body} }}"

        def sti(k=0):
            name = ops[k][1]
            return int(name[3]) if "(" in name else 0

        def fmem(k=0):
            size = ops[k][6]
            return {4: f"(double)LDF32(m{k})", 8: f"LDF64(m{k})", 10: f"x87_ld80(m{k})"}[size]

        def imem(k=0):
            size = ops[k][6]
            return {2: f"(double)(int16_t)LD16(m{k})", 4: f"(double)(int32_t)LD32(m{k})"}[size]

        ismem = n and ops[0][0] == "m"
        if mn in FARITH:
            op, rev = FARITH[mn]
            if n == 2:
                d, s = sti(0), sti(1)
                return f"ST({d}) = ST({s}) {op} ST({d});" if rev else f"ST({d}) = ST({d}) {op} ST({s});"
            x = fmem() if ismem else f"ST({sti()})"
            return blk(f"ST(0) = {x} {op} ST(0);" if rev else f"ST(0) = ST(0) {op} {x};")
        if mn[:-1] in FARITH and mn.endswith("p"):
            op, rev = FARITH[mn[:-1]]
            i = sti() if n else 1
            return (f"{{ ST({i}) = ST(0) {op} ST({i}); FPOP(c); }}" if rev else f"{{ ST({i}) = ST({i}) {op} ST(0); FPOP(c); }}")
        if mn[:2] == "fi" and "f" + mn[2:] in FARITH:
            op, rev = FARITH["f" + mn[2:]]
            x = imem()
            return blk(f"ST(0) = {x} {op} ST(0);" if rev else f"ST(0) = ST(0) {op} {x};")
        if mn == "fld":
            if ismem:
                return blk(f"FPUSH(c, {fmem()});")
            return f"{{ double t = ST({sti()}); FPUSH(c, t); }}"
        if mn in ("fst", "fstp"):
            pop = " FPOP(c);" if mn == "fstp" else ""
            if ismem:
                size = ops[0][6]
                st = {4: "STF32(m0, (float)ST(0));", 8: "STF64(m0, ST(0));", 10: "x87_st80(m0, ST(0));"}[size]
                return blk(st + pop)
            i = sti()
            if i == 0:
                return pop.strip() or ";"
            return f"{{ ST({i}) = ST(0); c->stiv[(c->ftop + {i}) & 7] = 0;{pop} }}"
        if mn == "fild":
            if ops[0][6] == 8:
                return blk("x87_fild64(c, m0);")
            return blk(f"FPUSH(c, {imem()});")
        if mn in ("fist", "fistp"):
            pop = " FPOP(c);" if mn == "fistp" else ""
            size = ops[0][6]
            if size == 8:
                return blk("x87_fistp64(c, m0);" + pop)
            return blk(f"ST{size * 8}(m0, (uint{size * 8}_t)x87_toint_i(c, ST(0), {size * 8}));" + pop)
        if mn in ("fcom", "fcomp", "fucom", "fucomp"):
            x = "ST(1)" if n == 0 else fmem() if ismem else f"ST({sti()})"
            pop = " FPOP(c);" if mn.endswith("p") else ""
            return blk(f"c->fsw = x87_cmp(ST(0), {x});{pop}")
        if mn in ("fcompp", "fucompp"):
            return "{ c->fsw = x87_cmp(ST(0), ST(1)); FPOP(c); FPOP(c); }"
        if mn in ("ficom", "ficomp"):
            pop = " FPOP(c);" if mn.endswith("p") else ""
            return blk(f"c->fsw = x87_cmp(ST(0), {imem()});{pop}")
        if mn == "ftst":
            return "c->fsw = x87_cmp(ST(0), 0.0);"
        if mn == "fxch":
            i = max(sti(k) for k in range(n)) if n else 1
            return f"x87_fxch(c, {i});"
        if mn == "fnstsw":
            return blk(wr[0]("x87_sw(c)"))
        if mn == "fnstcw":
            return blk("ST16(m0, c->fcw);")
        if mn == "fldcw":
            return blk("c->fcw = LD16(m0);")
        if mn == "fninit":
            return "x87_fninit(c);"
        if mn == "fnsave":
            return blk("x87_fnsave(c, m0);")
        if mn == "frstor":
            return blk("x87_frstor(c, m0);")
        simple = {
            "fchs": "ST(0) = -ST(0);", "fabs": "ST(0) = x87_abs(ST(0));", "fsqrt": "ST(0) = x87_sqrt(ST(0));",
            "fsin": "ST(0) = x87_sin(ST(0));", "fcos": "ST(0) = x87_cos(ST(0));",
            "fptan": "{ ST(0) = x87_tan(ST(0)); FPUSH(c, 1.0); }",
            "fpatan": "{ ST(1) = x87_atan2(ST(1), ST(0)); FPOP(c); }",
            "frndint": "ST(0) = x87_round_i(c, ST(0));",
            "fprem": "ST(0) = x87_fprem(c, ST(0), ST(1));",
            "f2xm1": "ST(0) = x87_f2xm1(ST(0));", "fscale": "ST(0) = x87_scale(ST(0), ST(1));",
            "fyl2x": "{ ST(1) = x87_yl2x(ST(0), ST(1)); FPOP(c); }",
            "fldz": "FPUSH(c, 0.0);", "fld1": "FPUSH(c, 1.0);",
            "fldpi": "FPUSH(c, 3.14159265358979323846);", "fldl2e": "FPUSH(c, 1.44269504088896340736);",
            "fldln2": "FPUSH(c, 0.69314718055994530942);", "fldl2t": "FPUSH(c, 3.32192809488736234787);",
            "fldlg2": "FPUSH(c, 0.30102999566398119521);",
            "fdecstp": "c->ftop = (c->ftop - 1) & 7;", "fincstp": "c->ftop = (c->ftop + 1) & 7;",
            "ffree": ";",
        }
        if mn in simple:
            return simple[mn]
        raise Unsupported(mn)

    def fused_jcc(self, prev, ins):
        """the jump of a cmp/test + jcc pair as one comparison, or None"""
        cc = ins.mn[1:]
        table = FUSE_CMP if prev.mn == "cmp" else FUSE_TEST
        if cc not in table:
            return None
        decls, rd, _ = self.prep(prev)
        b0 = self.bits(prev.ops[0])
        if b0 not in (8, 16, 32) or None in rd[:2]:
            return None
        T, S = f"uint{b0}_t", f"int{b0}_t"
        cond = table[cc].replace("(S)", f"({S})").replace("(T)", f"({T})")
        if prev.mn == "cmp":
            vals = f"{T} a_ = {rd[0]}, b_ = ({T}){rd[1]}; (void)a_; (void)b_;"
        else:
            vals = f"{T} r_ = ({T})({rd[0]} & ({T}){rd[1]}); (void)r_;"
        return "{ " + " ".join(decls + [vals]) + f" if ({cond}) {self.goto(ins.ops[0][1])} }}"

    # ---- one function -------------------------------------------------------------
    def pop_n(self):
        """entry -> the N of its ret N (0 for ret), None when its returns differ or it has none."""
        if getattr(self, "_pop_n", None) is None:
            d = {}
            for e, adr in self.an.functions.items():
                ns = {(self.an.ins[a].ops[0][1] if self.an.ins[a].ops else 0)
                      for a in adr if self.an.ins[a].mn == "ret"}
                d[e] = ns.pop() if len(ns) == 1 else None
            self._pop_n = d
        return self._pop_n

    def slot_plan(self, entry, addrs, labels, live, fuse):
        """frame_slots, checked against the code each access lifts to: slots any access cannot
        take as a local are left in memory."""
        r = frame_slots(self.an, entry, addrs, labels, self.pop_n())
        if not r or not r[0]:
            return None
        sl, where = r
        jcc_of = {p: j for p, j in fuse.items()}
        for _ in range(4):
            drop = set()
            for a, (k, off) in where.items():
                if off not in sl:
                    continue
                ins = self.an.ins[a]
                var, kind = slot_var(off, sl[off]), sl[off]
                try:
                    codes = [self.lift(ins, live.get(a, ALL))]
                    if a in jcc_of:
                        codes.append(self.lift(ins, live.get(jcc_of[a], ALL)))
                        fj = self.fused_jcc(ins, self.an.ins[jcc_of[a]])
                        if fj is not None:
                            codes.append(fj)
                except (Unsupported, KeyError, IndexError, TypeError):
                    codes = [None]
                if any(c is None or slot_code(c, k, var, kind) is None for c in codes):
                    drop.add(off)
            if not drop:
                break
            for o in drop:
                sl.pop(o, None)
        where = {a: v for a, v in where.items() if v[1] in sl}
        return (sl, where) if sl else None

    def function(self, entry):
        addrs = self.an.functions[entry]
        self.cur_set = set(addrs)
        self.cur_entry = entry
        self.cur_need = self.need[entry] | self.need_indirect
        self.cur_rneed = self.rneed[entry] | (self.rneed_indirect if entry in self.indirect else 0)
        self.cur_rlive = self.rlive.get(entry, {})
        live = self.live.get(entry, {})
        labels = set()
        for a in addrs:
            ins = self.an.ins[a]
            if ins.mn in JCC or (ins.mn == "jmp" and ins.ops[0][0] == "i"):
                if ins.ops[0][1] in self.cur_set:
                    labels.add(ins.ops[0][1])
            if a in self.an.tables:
                labels.update(t for t in self.an.tables[a][1] if t in self.cur_set)
        # explicit gotos where fall-through is not the next emitted instruction
        fall = {}
        for k, a in enumerate(addrs):
            ins = self.an.ins[a]
            falls = ins.mn not in TERMINATORS and ins.mn not in SUSPECT and ins.mn != "ret" and ins.mn != "jmp"
            if falls:
                nxt = addrs[k + 1] if k + 1 < len(addrs) else None
                if nxt != ins.next:
                    fall[a] = ins.next
                    if ins.next in self.cur_set:
                        labels.add(ins.next)
        if entry != addrs[0]:
            labels.add(entry)
        name = self.fname(entry) + ("_lifted" if entry in NATIVE else "")
        out = [f"void {name}(Cpu *X86_RESTRICT c) {{", f"    X86_ENTER(0x{entry:x}u);"]
        if entry != addrs[0]:
            out.append(f"    goto L_{entry:08x};")
        # cmp/test + jcc pairs to fuse: the jump follows directly, nothing else jumps to it
        fuse = {}
        for k in range(1, len(addrs)):
            p_, j_ = self.an.ins[addrs[k - 1]], self.an.ins[addrs[k]]
            if (j_.mn in JCC and j_.mn[1:] in FUSE_CMP and p_.mn in ("cmp", "test") and p_.next == j_.addr
                    and j_.addr not in labels and p_.addr not in fall):
                fuse[p_.addr] = j_.addr
        fused = {}                               # jcc -> its producer, once the producer was emitted
        # x87 compare + fnstsw ax + sahf + jcc
        fcmp = {}                                # address -> role: "cmp", "drop", or the jcc's condition
        for k in range(len(addrs) - 3):
            i0, i1, i2, i3 = (self.an.ins[addrs[k + j]] for j in range(4))
            if (i0.mn in FCMP_FIRST and i1.mn == "fnstsw" and i1.ops[0][0] == "r" and i1.ops[0][1] == "ax"
                    and i2.mn == "sahf" and i3.mn in JCC and i3.mn[1:] in FCMP_JCC
                    and all(addrs[k + j] not in labels and addrs[k + j - 1] not in fall for j in (1, 2, 3))
                    and all(self.an.ins[addrs[k + j]].next == addrs[k + j + 1] for j in range(3))):
                after_r = self.cur_rlive.get(i3.addr, RALL)
                after_f = live.get(i3.addr, ALL)
                fcmp[i0.addr] = "cmp"
                if not (after_r & 1) and not (after_f & (C_ | P_ | A_ | Z_ | S_)):
                    fcmp[i1.addr] = fcmp[i2.addr] = "drop"
                fcmp[i3.addr] = FCMP_JCC[i3.mn[1:]]
        uses_cc = bool(fcmp)
        plan = self.slot_plan(entry, addrs, labels, live, fuse) if FRAME_SLOTS else None
        sl, sl_where = plan if plan else ({}, {})
        if sl:
            init = ["uint32_t fb_ = ESP;"]
            for off in sorted(sl):
                v = slot_var(off, sl[off])
                init.append(f"float {v} = LDF32(fb_ + 0x{off & 0xFFFFFFFF:x}u);" if sl[off] == "f"
                            else f"uint32_t {v} = LD32(fb_ + 0x{off & 0xFFFFFFFF:x}u);")
            out.insert(2, "    " + " ".join(init))
            self.slot_stats = getattr(self, "slot_stats", [0, 0, 0])
            self.slot_stats[0] += 1; self.slot_stats[1] += len(sl); self.slot_stats[2] += len(sl_where)
        fw_st, fw_ld = float_store_forwards(self.an, addrs, labels, fall) if FLOAD_FWD else ({}, {})
        fq_pos, fq_first = float_load_batches(self.an, addrs, labels, fall, set(fw_ld) | set(sl_where)) if FLOAD_BATCH else ({}, {})
        fq_addr = {}                             # load -> its address expression, filled below
        for a in addrs:
            ins = self.an.ins[a]
            if a in labels:
                out.append(f"L_{a:08x}:")
            if a in fq_first:                    # the run's float loads, issued together
                exprs = []
                for b in fq_first[a]:
                    try:
                        code_b = self.lift(self.an.ins[b], live.get(b, ALL))
                    except (Unsupported, KeyError, IndexError, TypeError):
                        code_b = ""
                    m = re.search(r"uint32_t m0 = ([^;]+);", code_b)
                    if not m or code_b.count("LDF32(m0)") != 1:
                        exprs = None
                        break
                    exprs.append(m.group(1))
                if exprs:
                    run = fq_pos[fq_first[a][0]][0]
                    out.append(f"    ; uint32_t fq_{run}[{len(exprs)}]; "
                               + " ".join(f"FQ_LD(fq_{run}, {i}, {e});" for i, e in enumerate(exprs))
                               + f" FQ_END(fq_{run});")
                    for b in fq_first[a]:
                        fq_addr[b] = run
            try:
                code = None
                role = fcmp.get(a)
                if role == "cmp":
                    code = self.lift(ins, live.get(a, ALL)).replace("c->fsw = x87_cmp(", "c->fsw = x87_cc = x87_cmp(")
                    if "x87_cc" not in code:
                        raise Unsupported("fcmp")
                elif role == "drop":
                    code = ";"
                elif role is not None:
                    code = f"if ({role}) {self.goto(ins.ops[0][1])}"
                elif a in fused:
                    code = self.fused_jcc(self.an.ins[fused[a]], ins)
                    if code is None:             # not fusable after all: flags were kept for it
                        raise Unsupported("fusion")
                elif a in fuse and self.fused_jcc(ins, self.an.ins[fuse[a]]) is not None:
                    # the producer computes only the flags still read after the jump
                    code = self.lift(ins, live.get(fuse[a], ALL))
                    fused[fuse[a]] = a
                if code is None:
                    code = self.lift(ins, live.get(a, ALL))
                for src in ([a] if a in sl_where else []) + ([fused[a]] if a in fused and fused[a] in sl_where else []):
                    k, off = sl_where[src]
                    code2 = slot_code(code, k, slot_var(off, sl[off]), sl[off])
                    if code2 is None:
                        raise Unsupported("stack slot")
                    code = code2
                if a in fw_st:
                    if code.count("STF32(m0, (float)ST(0));") != 1:
                        raise Unsupported("float store forward")
                    out.append(f"    ; float {fw_st[a]};")
                    code = code.replace("STF32(m0, (float)ST(0));", f"{fw_st[a]} = (float)ST(0); STF32(m0, {fw_st[a]});")
                if a in fw_ld:
                    if code.count("LDF32(m0)") != 1:
                        raise Unsupported("float load forward")
                    code = code.replace("LDF32(m0)", fw_ld[a])
                if a in fq_addr and code.count("LDF32(m0)") == 1:
                    run, i = fq_pos[a]
                    code = code.replace("LDF32(m0)", f"FQ(fq_{run}, {i})")
                elif a in fq_addr:
                    raise Unsupported("float load batch")
            except (Unsupported, KeyError, IndexError, TypeError) as e:
                self.unsupported[ins.mn] += 1
                self.unsupported_ex = getattr(self, "unsupported_ex", {})
                self.unsupported_ex.setdefault(ins.mn, f"{ins.addr:08x} {ins.text} [{type(e).__name__}: {e}] in {entry:08x}")
                code = f'TRAP(0x{ins.addr:x}u, "unsupported instruction");'
            out.append(f"    /* {a:08x} {ins.text} */ {code}")
            if a in fall:
                out.append("    " + self.goto(fall[a]))
        if sl:
            wb = " ".join((f"STF32(fb_ + 0x{off & 0xFFFFFFFF:x}u, {slot_var(off, 'f')});" if sl[off] == "f"
                           else f"ST32(fb_ + 0x{off & 0xFFFFFFFF:x}u, {slot_var(off, 'i')});") for off in sorted(sl)) + " "
            for n in range(3, len(out)):
                ln = out[n]
                m = re.search(r"X86_RETM?\(|X86_TAILM\(|\breturn;", ln)
                if m:
                    out[n] = ln[:m.start()] + wb + ln[m.start():]
        out.append("}")
        lines = localize(out, self.entry_live[entry], self.rentry[entry] | R_ESP, self.x87_touchers())
        if uses_cc:
            lines.insert(3, "    uint16_t x87_cc = 0;")
        return "\n".join(lines)


# ---- guest registers in C locals ------------------------------------------------------------
# Each lifted function keeps the guest registers and flags in locals (X86_LOAD in x86.h) and
# writes them back to the Cpu only where other code can see them: around calls that take the
# Cpu (lifted functions, imports, indirect calls, string and divide helpers) and before returns.
# The compiler then keeps them in host registers; with the Cpu fields alone it reloaded them after
# every guest store, as those go through byte pointers (very slow on the PS3's in-order PPU).
_SYNC_CALL = re.compile(r"\b((?:[A-Za-z_]\w*_[0-9a-f]{8}|x86_imports\[\d+\])\(c\)|"
                        r"x86_(?:icall|movs|stos|lods|scas|cmps|div8|div16|div32|idiv8|idiv16|idiv32|rdtsc|cpuid)\(c\b[^;]*\));")
_FLAG_CALL = re.compile(r"\bx86_(?:shrd|shld|rcl|rcr)\(c,")


def _wrap_flag_calls(code):
    """x86_shrd(c, ...) -> X86_FLAGCALL(x86_shrd(c, ...)): these helpers read and set the flags."""
    out, i = [], 0
    for m in _FLAG_CALL.finditer(code):
        if m.start() < i:
            continue
        depth, j = 0, m.end() - 3                  # at the "("
        while j < len(code):
            if code[j] == "(":
                depth += 1
            elif code[j] == ")":
                depth -= 1
                if depth == 0:
                    break
            j += 1
        out.append(code[i:m.start()] + "X86_FLAGCALL(" + code[m.start():j + 1] + ")")
        i = j + 1
    out.append(code[i:])
    return "".join(out)


def localize(lines, entry_flags=ALL, entry_regs=RALL, x87_touch=None):
    res = []
    for k, line in enumerate(lines):
        if k == 0:                                 # signature
            res.append(line)
            continue
        if k == 1 and "X86_ENTER" in line:
            res.append(line)
            res.append(f"    X86_LOADM(0x{entry_flags:x}, 0x{entry_regs:x});")
            continue
        head, sep, code = line.partition("*/ ")
        if not sep:
            head, code = "", line
        code = _SYNC_CALL.sub(r"X86_CALL(\1);", code)
        if "x86_s" in code or "x86_r" in code:
            code = _wrap_flag_calls(code)
        code = re.sub(r"\breturn;", "X86_RET();", code)
        res.append(head + sep + code)
    if x87_touch is not None and X87_FUNCTION:
        try:
            return x87_localize_fn(res, x87_touch)
        except _X87Fallback:
            pass
    return x87_localize(res)


# ---- x87 stack in C locals, per straight-line block ------------------------------------------
# Inside a block (it ends at labels, branches, calls, returns and traps) the stack depth relative
# to the block's start is known, so ST(i) becomes a fixed local double (fx<slot + 8>). Slots read
# before being written are loaded from the Cpu at the block's start; written slots and the new top
# go back at its end. The Cpu's x87 stack with its run-time top otherwise costs a store and a
# dependent load per instruction. Functions storing 64-bit integers (fistp qword, which keeps a
# value from fild qword exact past 2^53) or saving the FPU state keep the plain form. A fild qword
# becomes a local push of its value as a double; the exact copy only matters when that value leaves
# the block unchanged on the stack, and then the function keeps the plain form too.
_X87_BARRIER = re.compile(r"x87_(?:fistp64|fninit|fnsave|frstor)\(")
_X87_ANY = re.compile(r"FPUSH\(c, |FPOP\(c\)|\bST\(\d\)|x87_fxch\(c, |x87_sw\(c\)|c->stiv\[|x87_fild64\(c, ")
_BOUNDARY = re.compile(r"\bgoto\b|\bswitch\b|X86_CALLM?\(|X86_RETM?\(|X86_TAILM\(|TRAP\(|^L_[0-9a-f]+:|^\s*}\s*$")


class _X87Fallback(Exception):
    pass


def _match_paren(code, j):
    """index of the ")" closing the "(" at j"""
    depth = 0
    while j < len(code):
        if code[j] == "(":
            depth += 1
        elif code[j] == ")":
            depth -= 1
            if depth == 0:
                return j
        j += 1
    raise _X87Fallback("unbalanced")


class _Block:
    def __init__(self):
        self.d, self.written, self.need, self.used = 0, set(), set(), False
        self.fild = set()                    # slots holding a fild qword value, unchanged

    def slot(self, k):
        if not -8 <= k <= 8:
            raise _X87Fallback("deep")
        return f"fx{k + 8}"

    def read(self, k):
        if k not in self.written:
            self.need.add(k)
        return self.slot(k)

    def expr(self, code):
        """rewrite x87 references in code (reads at the current depth, pushes and pops in order)"""
        out, i = [], 0
        while i < len(code):
            m = _X87_ANY.search(code, i)
            if not m:
                out.append(code[i:])
                break
            out.append(code[i:m.start()])
            t = m.group(0)
            self.used = True
            if t == "FPUSH(c, ":
                e = _match_paren(code, m.start() + 5)
                inner = self.expr(code[m.end():e])
                self.d -= 1
                self.written.add(self.d)
                self.fild.discard(self.d)
                out.append(f"({self.slot(self.d)} = {inner})")
                i = e + 1
            elif t == "x87_fild64(c, ":
                e = _match_paren(code, m.start() + 10)
                addr = code[m.end():e]
                self.d -= 1
                self.written.add(self.d)
                self.fild.add(self.d)
                out.append(f"({self.slot(self.d)} = (double)(int64_t)LD64({addr}))")
                i = e + 1
            elif t == "FPOP(c)":
                self.d += 1
                out.append("(void)0")
                i = m.end()
            elif t == "x87_fxch(c, ":
                e = _match_paren(code, m.start() + 8)
                n = int(code[m.end():e])
                a, b = self.read(self.d), self.read(self.d + n)
                self.written.update((self.d, self.d + n))
                fa, fb = self.d in self.fild, self.d + n in self.fild
                self.fild.discard(self.d)
                self.fild.discard(self.d + n)
                if fa:
                    self.fild.add(self.d + n)
                if fb:
                    self.fild.add(self.d)
                out.append(f"do {{ double x87_t_ = {a}; {a} = {b}; {b} = x87_t_; }} while (0)")
                i = e + 1
            elif t == "x87_sw(c)":
                out.append(f"X87_SW_AT({self.d})")
                i = m.end()
            elif t == "c->stiv[":            # fst st(i): ... c->stiv[(c->ftop + i) & 7] = 0;
                e = code.index(";", m.end())
                out.append("(void)0")
                i = e
            else:                            # ST(i): an assignment target or a read
                n = int(t[3])
                rest = code[m.end():]
                am = re.match(r" = (?!=)", rest)
                if am:
                    e = code.index(";", m.end())
                    rhs = self.expr(code[m.end() + am.end():e])
                    self.written.add(self.d + n)
                    self.fild.discard(self.d + n)
                    out.append(f"{self.slot(self.d + n)} = {rhs}")
                    i = e
                else:
                    out.append(self.read(self.d + n))
                    i = m.end()
        return "".join(out)

    def start(self):
        return [f"    x87_b = c->ftop; " + " ".join(f"{self.slot(k)} = c->st[(x87_b + {k & 7}) & 7];" for k in sorted(self.need))]

    def end(self):
        if any(k >= self.d for k in self.fild):
            raise _X87Fallback("fild qword value leaves the block")
        st = [f"c->st[(x87_b + {k & 7}) & 7] = {self.slot(k)}; c->stiv[(x87_b + {k & 7}) & 7] = 0;" for k in sorted(self.written) if k >= self.d]   # popped slots are empty: no need
        if self.d:
            st.append(f"c->ftop = (x87_b + {self.d & 7}) & 7;")
        return ["    " + " ".join(st)] if st else []


def x87_localize(lines):
    if len(lines) < 3 or "X86_LOAD" not in lines[2]:
        return lines
    body = lines[3:]
    if not any(_X87_ANY.search(l) for l in body) or any(_X87_BARRIER.search(l) for l in body):
        return lines
    try:
        out, blk, buf, slots, used = list(lines[:3]), _Block(), [], set(), [False]

        def close():
            nonlocal blk, buf
            if blk.used:
                if len(set(k & 7 for k in blk.written | blk.need)) != len(blk.written | blk.need):
                    raise _X87Fallback("slot alias")
                slots.update(blk.written | blk.need)
                used[0] = True
                out.extend(blk.start() + buf + blk.end())
            else:
                out.extend(buf)
            blk, buf = _Block(), []

        for line in body:
            head, sep, code = line.partition("*/ ")
            if not sep:
                head, code = "", line
            if _BOUNDARY.search(code) or _BOUNDARY.search(line):
                if _X87_ANY.search(code):
                    raise _X87Fallback("x87 on a boundary line")
                close()                          # flush before labels, branches, calls and returns
                out.append(line)
                continue
            if _X87_ANY.search(code):
                code = blk.expr(code)
            buf.append(head + sep + code)
        close()
        if used[0]:                              # after the signature, X86_ENTER and X86_LOAD
            out.insert(3, "    " + "".join(f"double fx{k + 8} = 0; " for k in sorted(slots)) + "uint32_t x87_b;")
        return out
    except _X87Fallback:
        return lines


# ---- x87 stack in C locals across a whole function -------------------------------------------
# The per-block form above writes the stack back and reads it again at every label, jump and call.
# Here each point of the function has a state (anchor, depth): an anchor is where the stack's base
# was taken from c->ftop (the function's start, the return from a call into code that may use the
# x87 stack, a trap, and labels whose incoming paths disagree on the state or that a jump table
# reaches); depth is the stack position relative to it, so ST(i) is a fixed local for the whole
# region. The stack goes back to the Cpu ("flush") only before such calls, returns, tail calls,
# traps, jump tables and jumps into a label that re-anchors; elsewhere, plain jumps, loops and calls
# into functions that never touch the x87 stack keep it in locals. At an anchor every slot the
# region uses is loaded, so a flush can store all slots it may have written. Functions this cannot
# handle (a slot collision, fild qword, x87 work on a boundary line) keep the per-block form.
X87_FUNCTION = os.environ.get("NFS3_LIFT_X87FN", "1") != "0"   # off: per-block form only
FLOAD_BATCH = os.environ.get("NFS3_LIFT_FQ", "1") != "0"        # off: each float load where it is
FRAME_SLOTS = os.environ.get("NFS3_LIFT_SLOTS", "0") == "1"     # on: stack slots in C locals (no gain measured on PS3)
FLOAD_FWD = os.environ.get("NFS3_LIFT_FWD", "0") == "1"         # on: a float stored and read back keeps its value in a local (no gain measured)

# x87 instructions that write memory or a guest register (they end a batch of float loads)
_FQ_BARRIER = {"fst", "fstp", "fist", "fistp", "fisttp", "fnstsw", "fstsw", "fnstcw", "fstcw", "fnsave", "fsave",
               "fnstenv", "fstenv", "fbstp", "fninit", "finit", "frstor", "fldenv", "fwait", "wait"}
_FQ_LOADS = {"fld", "fadd", "fsub", "fsubr", "fmul", "fdiv", "fdivr", "fcom", "fcomp"}


# ---- stack slots in C locals -----------------------------------------------------------------
# A function that sets up an EBP frame in its prologue (pushes, mov ebp, esp, sub esp, N, maybe
# sub ebp, K: Watcom biases EBP for short offsets) and never copies ESP or EBP anywhere else keeps
# the dword slots of its local area in C locals, when every access to a slot's four bytes is that
# same dword operand, all of them integer or all float, and the slot lies below every frame
# address the function takes (lea): nothing else can reach it then. ESP is tracked through the
# function (pushes, pops, callees' ret N) so stack-top operands ([esp]) are known not to touch a
# slot. The locals are loaded from guest memory at entry (a read before any write sees what the
# original would) and written back at every return and tail jump (whatever reads that dead stack
# later sees the same). On the PPU each slot access through guest memory was a byte-swapped store
# and load, and a float one a load-hit-store stall on top.
_FLT32 = {"fld", "fst", "fstp", "fadd", "fsub", "fsubr", "fmul", "fdiv", "fdivr", "fcom", "fcomp"}


def _s32(v):
    return v - (1 << 32) if v & 0x80000000 else v


def _isreg(o, n):
    return o[0] == "r" and o[1] == n


def _esp_step(i, e, ebp, pro, pop_n):
    """ESP after instruction i, from e before it (entry-relative; None: unknown)."""
    if e is None:
        return None
    mn, ops = i.mn, i.ops
    if mn == "push":
        if ops[0][0] == "r":
            return e - ops[0][2]
        if ops[0][0] == "m":
            return e - ops[0][6]
        return e - 4
    if mn == "pop":
        return e + (ops[0][2] if ops[0][0] == "r" else ops[0][6])
    if mn in ("pushal", "pushad"):
        return e - 32
    if mn in ("popal", "popad"):
        return e + 32
    if mn in ("pushfd", "pushf"):
        return e - 4
    if mn in ("popfd", "popf"):
        return e + 4
    if mn == "call":
        t = ops[0][1] if ops[0][0] == "i" else None
        n = pop_n.get(t)
        return e + n if n is not None else None
    if mn in ("add", "sub") and ops and _isreg(ops[0], "esp") and ops[1][0] == "i":
        return e + (_s32(ops[1][1]) if mn == "add" else -_s32(ops[1][1]))
    if mn == "lea" and _isreg(ops[0], "esp") and ops[1][2] == "ebp" and not ops[1][3] and ebp is not None:
        return ebp + _s32(ops[1][5])
    if mn == "mov" and ops and _isreg(ops[0], "esp") and _isreg(ops[1], "ebp") and ebp is not None:
        return ebp
    if ops and _isreg(ops[0], "esp") and mn not in ("cmp", "test"):
        return None
    return e


def frame_slots(an, entry, addrs, labels, pop_n, why=None):
    def no(r):
        if why is not None:
            why.append(r)
        return None

    """({slot offset from the entry ESP: 'i' or 'f'}, {instruction: (operand, offset)}) or None."""
    if entry not in addrs or entry in labels:
        return no("entry")
    k0 = addrs.index(entry)
    esp, ebp, lo, hi, pro = 0, None, None, None, set()
    for a in addrs[k0:k0 + 16]:
        i = an.ins[a]
        if i.mn == "push" and i.ops[0][0] == "r" and lo is None and i.ops[0][2] == 4:
            esp -= 4; pro.add(a); continue
        if i.mn == "mov" and _isreg(i.ops[0], "ebp") and _isreg(i.ops[1], "esp") and ebp is None:
            ebp = esp; pro.add(a); continue
        if i.mn == "sub" and _isreg(i.ops[0], "esp") and i.ops[1][0] == "i" and lo is None:
            hi = esp; esp -= i.ops[1][1]; lo = esp; pro.add(a); continue
        if i.mn == "sub" and _isreg(i.ops[0], "ebp") and i.ops[1][0] == "i" and ebp is not None and lo is not None:
            ebp -= i.ops[1][1]; pro.add(a); continue
        break
    if lo is None:
        return no("prologue")
    fp = ebp is not None                 # an EBP frame; else EBP is an ordinary register
    pos = {a: k for k, a in enumerate(addrs)}
    at = {entry: 0}
    work = [entry]
    while work:
        a = work.pop()
        i = an.ins[a]
        e = at[a]
        if a in pro:
            nxt = None if e is None else e - (i.ops[1][1] if i.mn == "sub" and _isreg(i.ops[0], "esp")
                                              else 4 if i.mn == "push" else 0)
        else:
            nxt = _esp_step(i, e, ebp, pro, pop_n)
        mn, ops = i.mn, i.ops
        if mn == "ret" or (mn == "jmp" and (ops[0][0] != "i" or ops[0][1] not in pos)):
            succ = [t for t in an.tables[a][1]] if a in an.tables else []
        elif mn == "jmp":
            succ = [ops[0][1]]
        elif mn in JCC:
            succ = [i.next] + ([ops[0][1]] if ops[0][0] == "i" else [])
        else:
            succ = [i.next]
        for b in succ:
            if b not in pos:
                continue
            if b not in at:
                at[b] = nxt
                work.append(b)
            elif at[b] is not None and at[b] != nxt:
                at[b] = None
                work.append(b)
    if len(at) != len(addrs):
        return no("reach")                      # code reached some other way
    acc, esc = [], None
    for a in addrs:
        if a in pro:
            continue
        i = an.ins[a]
        e = at.get(a)
        if i.ops and _isreg(i.ops[0], "esp") and len(i.ops) == 2 and (
                (i.mn in ("add", "sub") and i.ops[1][0] == "i")
                or (fp and i.mn == "mov" and _isreg(i.ops[1], "ebp"))
                or (fp and i.mn == "lea" and i.ops[1][2] == "ebp" and not i.ops[1][3])):
            continue                         # the epilogue's (and call cleanups') ESP
        for j, o in enumerate(i.ops):
            if o[0] == "r" and o[1] == "ebp" and not fp:
                continue
            if o[0] == "r" and o[1] in ("ebp", "esp"):
                if i.mn == "pop" and o[1] == "ebp":
                    k = pos[a] + 1           # the epilogue: only pops, then ret
                    while (k < len(addrs) and an.ins[addrs[k]].mn == "pop"
                           and an.ins[addrs[k]].ops[0][1] != "ebp" and addrs[k] == an.ins[addrs[k - 1]].next):
                        k += 1
                    if k < len(addrs) and an.ins[addrs[k]].mn == "ret" and addrs[k] == an.ins[addrs[k - 1]].next:
                        continue
                    return no("ebp pop")
                if j == 0 and o[1] == "esp" and ((i.mn in ("add", "sub") and i.ops[1][0] == "i")
                                                 or (i.mn == "lea" and i.ops[1][2] == "ebp")
                                                 or (i.mn == "mov" and _isreg(i.ops[1], "ebp"))):
                    continue
                return no("ebp/esp register")
            fr = ("ebp", "esp") if fp else ("esp",)
            if o[0] != "m" or not (o[2] in fr or o[3] in fr):
                continue
            if o[3] or o[1]:
                return no("indexed")                  # an indexed or segment frame access
            if o[2] == "ebp":
                off = ebp + _s32(o[5])
            elif e is None:
                return no("esp unknown")
            else:
                off = e + _s32(o[5])
            if i.mn == "lea":
                esc = off if esc is None else min(esc, off)
                continue
            kind = "f" if (i.mn in _FLT32 and o[6] == 4) else "i"
            acc.append((a, j, off, o[6], kind))
    top = hi if esc is None else min(hi, esc)
    cand = {}
    for a, j, off, size, kind in acc:
        if size == 4 and lo <= off and off + 4 <= top:
            cand.setdefault(off, set()).add(kind)
    bad = {o for o, ks in cand.items() if len(ks) > 1}
    for a, j, off, size, kind in acc:
        for o in cand:
            if off < o + 4 and o < off + size and (o != off or size != 4):
                bad.add(o)
    slots = {o: next(iter(ks)) for o, ks in cand.items() if o not in bad}
    where = {a: (j, off) for a, j, off, size, kind in acc if off in slots}
    return slots, where


def slot_var(off, kind):
    return ("sf_" if kind == "f" else "sl_") + ("m%x" % -off if off < 0 else "p%x" % off)


def slot_code(code, k, var, kind):
    """The instruction's code with its operand m<k> as the local var, or None."""
    mk = f"m{k}"
    if kind == "f":
        code = code.replace(f"LDF32({mk})", f"SLF_LD({var})").replace(f"STF32({mk}, ", f"SLF_ST({var}, ")
    else:
        code = code.replace(f"LD32({mk})", f"SL_LD({var})").replace(f"ST32({mk}, ", f"SL_ST({var}, ")
    rest = re.sub(r"uint32_t " + mk + r" = [^;]+;", "", code)
    if re.search(r"\b" + mk + r"\b", rest):
        return None
    return code


def _addr_terms(ins):
    """A memory operand as (registers, offset) from the decoder's fields, or None."""
    o = ins.ops[0]
    try:
        seg, base, index, scale, disp = o[1], o[2], o[3], o[4], o[5]
    except IndexError:
        return None
    return ((seg or ""), (base or ""), (index or ""), scale or 0), (disp or 0) & 0xFFFFFFFF


def float_store_forwards(an, addrs, labels, fall):
    """In runs of x87 instructions (nothing jumps into them, no guest register writes, no guest store
    other than dword float stores), a dword float load from the operand a dword float store in the
    run wrote, with no store between that may overlap it: {store: var}, {load: var}. The store keeps
    its value in a local too and the load takes it from there. On the PPU the reload through guest
    memory is a load-hit-store stall, and so is its way into a float register."""
    stores, loads, avail, n = {}, {}, {}, 0
    for k, a in enumerate(addrs):
        ins = an.ins[a]
        if a in labels or (k and addrs[k - 1] in fall):
            avail = {}
        if _fq_store(ins):
            t = _addr_terms(ins)
            if t is None:
                avail = {}
                continue
            regs, off = t
            avail = {kk: v for kk, v in avail.items()
                     if kk[0] == regs and kk != t and 4 <= ((kk[1] - off) & 0xFFFFFFFF) <= 0xFFFFFFFC}
            var = f"fsv_{n}"; n += 1
            stores[a] = var
            avail[t] = var
        elif _fq_load(ins):
            t = _addr_terms(ins)
            if t is not None and t in avail:
                loads[a] = avail[t]
        elif not (ins.mn.startswith("f") and ins.mn not in _FQ_BARRIER):
            avail = {}
    used = set(loads.values())
    stores = {a: v for a, v in stores.items() if v in used}
    return stores, loads


def _fq_store(ins):
    return ins.mn in ("fst", "fstp") and len(ins.ops) == 1 and ins.ops[0][0] == "m" and ins.ops[0][6] == 4


def float_load_batches(an, addrs, labels, fall, skip=()):
    """Runs of x87 instructions (no guest stores, no guest register writes, nothing jumps into them)
    with two or more dword float loads from memory: {address: (run, index)} and {first address of
    the run: [loads]}. The run's loads are all issued at its start (FQ_LD in x86.h): on the PPU a
    float comes from an integer register only through memory, and with each load converted where
    it is used, every one stalls on the store just before it (load-hit-store)."""
    pos, first, cur = {}, {}, []

    def close():
        loads = [a for a in cur if _fq_load(an.ins[a]) and a not in skip]
        if len(loads) >= 2:
            first[cur[0]] = loads
        cur.clear()

    for k, a in enumerate(addrs):
        ins = an.ins[a]
        if a in labels or (k and addrs[k - 1] in fall):
            close()
        if ins.mn.startswith("f") and ins.mn not in _FQ_BARRIER:
            cur.append(a)
        else:
            close()
    close()
    for run, (a0, loads) in enumerate(first.items()):
        for i, a in enumerate(loads):
            pos[a] = (run, i)
    return pos, first


def _fq_load(ins):
    return ins.mn in _FQ_LOADS and ins.ops and ins.ops[0][0] == "m" and ins.ops[0][6] == 4

_LABEL_LINE = re.compile(r"^L_([0-9a-f]{8}):")
_GOTO_L = re.compile(r"\bgoto L_([0-9a-f]{8});")
_CALL_TARGET = re.compile(r"X86_CALLM?\((?:0x[0-9a-f]+, ){0,4}([A-Za-z_]\w*?)(?:_([0-9a-f]{8}))?(?:\[\d+\])?\(c\b")
_HELPERS = {"x86_movs", "x86_stos", "x86_lods", "x86_scas", "x86_cmps", "x86_div8", "x86_div16", "x86_div32",
            "x86_idiv8", "x86_idiv16", "x86_idiv32", "x86_rdtsc", "x86_cpuid"}


def _x87_kind(code, touch):
    """what a body line does to control flow: (kind, gotos)"""
    gotos = _GOTO_L.findall(code)
    cond = bool(re.search(r"\bif \(", code))
    if "switch (" in code:
        return "switch", gotos
    if "X86_RET" in code or "X86_TAILM" in code:
        return ("cexit" if cond else "ret"), gotos
    if "TRAP(" in code:
        return "trap", gotos
    m = _CALL_TARGET.search(code)
    if m:
        name, hexa = m.group(1), m.group(2)
        if hexa is not None:
            t = int(hexa, 16)
            return ("xcall" if t in touch else "call"), gotos
        if name in _HELPERS:
            return "call", gotos
        return "xcall", gotos                     # imports, indirect calls
    if gotos:
        return ("cgoto" if cond else "goto"), gotos
    if "X86_CALL" in code or "return" in code:
        raise _X87Fallback("unknown boundary")
    return "plain", gotos


def x87_localize_fn(lines, touch):
    if len(lines) < 3 or "X86_LOAD" not in lines[2]:
        return lines
    body = lines[3:]
    if not any(_X87_ANY.search(l) for l in body) or any(_X87_BARRIER.search(l) for l in body):
        return lines
    if any("x87_fild64(" in l for l in body):
        raise _X87Fallback("fild qword")
    items, labels = [], {}
    for line in body:
        head, sep, code = line.partition("*/ ")
        if not sep:
            head, code = "", line
        m = _LABEL_LINE.match(line)
        if m:
            labels[m.group(1)] = len(items)
            items.append(("label", line, head, sep, code, [m.group(1)], False))
            continue
        if re.match(r"^\s*}\s*$", line):
            items.append(("end", line, head, sep, code, [], False))
            continue
        x = bool(_X87_ANY.search(code))
        kind, gotos = _x87_kind(code, touch)
        if x and kind != "plain":
            raise _X87Fallback("x87 on a boundary line")
        for g in gotos:
            if g not in labels and not any(_LABEL_LINE.match(l) and l.startswith("L_" + g) for l in body):
                raise _X87Fallback("goto to an unknown label")
        items.append((kind, line, head, sep, code, gotos, x))
    TERM = {"goto", "ret", "switch", "end"}
    R = set()                                       # labels that re-anchor
    while True:
        state_in, at, end_at, anchors = {}, {}, {}, {}
        work, started, restart = [(0, ("F", 0))], set(), False

        def prop(lbl, st):
            nonlocal restart
            if lbl in R:
                if lbl not in started:
                    started.add(lbl)
                    work.append((labels[lbl], ("L" + lbl, 0)))
            elif lbl not in state_in:
                state_in[lbl] = st
                work.append((labels[lbl], st))
            elif state_in[lbl] != st:
                R.add(lbl)
                restart = True

        while work and not restart:
            i, st = work.pop()
            first = True
            while i < len(items):
                kind, line, head, sep, code, gotos, x = items[i]
                if kind == "label":
                    if not first:
                        prop(gotos[0], st)
                        break
                    if gotos[0] in R:
                        st = ("L" + gotos[0], 0)
                first = False
                at[i] = st
                a = anchors.setdefault(st[0], [set(), set(), False])
                if x:
                    a[2] = True
                    blk = _Block()
                    blk.d = st[1]
                    blk.expr(code)
                    a[0].update(blk.need)
                    a[1].update(blk.written)
                    st = (st[0], blk.d)
                elif kind == "xcall" or kind == "trap":
                    st = (("C", i), 0)
                    anchors.setdefault(st[0], [set(), set(), False])
                elif kind in ("goto", "cgoto"):
                    for g in gotos:
                        prop(g, st)
                elif kind == "switch":
                    for g in gotos:
                        if g not in R:
                            R.add(g)
                            restart = True
                end_at[i] = st
                if kind in TERM or restart:
                    break
                i += 1
        if restart:
            continue
        missing = [l for l in labels if labels[l] not in at and l not in R]
        if missing:                                 # never reached from the start: anchor them
            R.update(missing)
            continue
        break
    for name, (need, wr, used) in anchors.items():
        ks = need | wr
        for k in ks:
            if not -8 <= k <= 8:
                raise _X87Fallback("deep")
        if len(set(k & 7 for k in ks)) != len(ks):
            raise _X87Fallback("slot alias")

    def slot(k):
        return f"fx{k + 8}"

    def reload(name):
        need, wr, used = anchors.get(name, (set(), set(), False))
        if not used:                                # no x87 work until the next anchor
            return []
        return ["    x87_b = c->ftop; " + " ".join(f"{slot(k)} = c->st[(x87_b + {k & 7}) & 7];" for k in sorted(need | wr))]

    def flush(st):
        need, wr, used = anchors.get(st[0], (set(), set(), False))
        if not used:                                # depth 0 and nothing written since the anchor
            return []
        out = [f"c->st[(x87_b + {k & 7}) & 7] = {slot(k)}; c->stiv[(x87_b + {k & 7}) & 7] = 0;" for k in sorted(wr) if k >= st[1]]
        # always: an earlier conditional exit may have left c->ftop at another depth
        out.append(f"c->ftop = (x87_b + {st[1] & 7}) & 7;" if st[1] & 7 else "c->ftop = x87_b;")
        return ["    " + " ".join(out)]

    out = list(lines[:3])
    out.extend(reload("F"))
    prev = None                                     # (kind, end state) of the line before, if it falls through
    for i, (kind, line, head, sep, code, gotos, x) in enumerate(items):
        if kind == "label":
            lbl = gotos[0]
            if lbl in R and prev is not None:
                out.extend(flush(prev))
            out.append(line)
            if lbl in R:
                out.extend(reload("L" + lbl))
            prev = at.get(i) and end_at.get(i)
            continue
        if i not in at:                             # dead code after a jump: as lifted
            out.append(line)
            prev = None
            continue
        st = at[i]
        if x:
            blk = _Block()
            blk.d = st[1]
            out.append(head + sep + blk.expr(code))
        elif kind in ("xcall", "trap"):
            out.extend(flush(st))
            out.append(line)
            out.extend(reload(("C", i)))
        elif kind in ("goto", "cgoto"):
            if any(g in R for g in gotos):
                out.extend(flush(st))
            out.append(line)
        elif kind in ("ret", "cexit", "switch", "end"):
            out.extend(flush(st))
            out.append(line)
        else:
            out.append(line)
        prev = None if kind in TERM else end_at[i]
    slots = sorted({k for need, wr, used in anchors.values() for k in need | wr})
    out.insert(3, "    " + "".join(f"double {slot(k)} = 0; " for k in slots) + "uint32_t x87_b;")
    return out
