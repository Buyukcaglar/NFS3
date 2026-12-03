"""Which guest registers each lifted function gives back unchanged ("preserved"), and how many bytes
of arguments its ret pops.

Watcom code saves the registers it uses with push at the start and restores them with pop before
ret. A caller that knows a callee preserves a register can keep it in a host register across the
call instead of reloading it from the Cpu (emit.py: reg_liveness, X86_CALLM).

The proof is a forward pass per function over its instructions with this state: the stack offset
from the entry ESP (or unknown), what each register holds (its own entry value, entry ESP plus a
constant, or unknown) and what the tracked stack slots hold. push/pop move values between registers
and slots; sub/add/lea on ESP, mov ebp, esp / mov esp, ebp and leave keep the offset; anything else
writing a register makes it unknown; a memory write through ESP or EBP at a known offset makes that
slot unknown (an unknown index through them: all slots). Calls apply the callee's own result
(preserved set, bytes popped). Imports keep EBX, EBP, ESI and EDI (Windows ABI) but pop an unknown
number of bytes; indirect calls keep nothing. A register is preserved if at every ret the stack is
back at the entry offset and the register holds its entry value; tail jumps need the same plus the
target preserving it. Recursion: the sets start full and shrink until nothing changes (the usual
greatest fixed point: a proof may assume what it proves for deeper calls).

Assumed, not proven: memory writes through other registers never hit a saved-register slot (code
from a C compiler does not do that). The PC check build (X86_CHECK_PRESERVE) traps if a function
returns with a preserved register changed.
"""
from analysis import JCC
from emit import R32, R16, R8L, R8H, string_base, COND

ESP_I, EBP_I = 4, 5
SITE_PUSHES = {}                             # indirect call site -> bytes pushed right before it
DEBUG = set()                                # function entries to trace (development aid)
RALL = 0xFF
_EAX, _ECX, _EDX, _EBX, _EBP, _ESI, _EDI = 1, 2, 4, 8, 32, 64, 128
_NOWRITE = {"cmp", "test", "push", "bt", "nop", "clc", "stc", "cmc", "cld", "std", "wait", "emms", "fnclex",
            "sahf", "pushfd", "int", "int3", "jmp", "call", "ret"}
_MEM_RO = {"cmp", "test", "push", "bt", "jmp", "call", "fld", "fild", "fcom", "fcomp", "fucom", "fucomp",
           "ficom", "ficomp", "fadd", "fmul", "fsub", "fsubr", "fdiv", "fdivr", "fiadd", "fimul", "fisub",
           "fisubr", "fidiv", "fidivr", "fldcw", "frstor", "movzx", "movsx", "lea", "les"}
_IMPLICIT_W = {"cdq": _EDX, "cwd": _EDX, "cwde": _EAX, "cbw": _EAX, "fnstsw": _EAX, "lahf": _EAX,
               "rdtsc": _EAX | _EDX, "cpuid": _EAX | _EBX | _ECX | _EDX, "popal": RALL & ~(1 << ESP_I),
               "loop": _ECX, "loope": _ECX, "loopne": _ECX, "mul": _EAX | _EDX, "div": _EAX | _EDX,
               "idiv": _EAX | _EDX}


def _reg(op):
    if op[0] != "r":
        return None
    n = op[1]
    for t in (R32, R16, R8L, R8H):
        if n in t:
            return t[n]
    return None


def reg_writes(ins):
    """registers an instruction may write, ESP included (handled apart)"""
    mn, ops = ins.mn[5:] if ins.mn.startswith("lock ") else ins.mn, ins.ops
    if mn in JCC and mn not in _IMPLICIT_W:
        return 0
    w = _IMPLICIT_W.get(mn, 0)
    if mn == "imul" and len(ops) == 1:
        w |= _EAX | _EDX
    if string_base(mn) or mn.startswith("rep"):
        return w | _EAX | _ECX | _ESI | _EDI
    if mn in ("xchg", "xadd"):
        for op in ops:
            r = _reg(op)
            if r is not None:
                w |= 1 << r
        return w
    if mn in _NOWRITE or (mn[0] == "f" and mn != "fnstsw"):
        return w
    if mn == "leave":
        return w | (1 << EBP_I) | (1 << ESP_I)
    if mn in ("pop",) or ops:
        r = _reg(ops[0]) if ops else None
        if r is not None:
            w |= 1 << r
    return w


def _mem_write_op(ins):
    """the memory operand an instruction may write, or None"""
    mn = ins.mn[5:] if ins.mn.startswith("lock ") else ins.mn
    ops = ins.ops
    if not ops or ops[0][0] != "m" or mn in _MEM_RO or mn in JCC:
        return None
    return ops[0]


def _tag_eq(a, b):
    return a == b


class State:
    __slots__ = ("off", "tags", "slots")

    def __init__(self, off, tags, slots):
        self.off, self.tags, self.slots = off, tags, slots

    def key(self):
        return (self.off, self.tags, tuple(sorted(self.slots.items())))


def _merge(a, b):
    off = a.off if a.off == b.off else None
    tags = tuple(x if x == y else None for x, y in zip(a.tags, b.tags))
    slots = {k: v for k, v in a.slots.items() if b.slots.get(k) == v} if off is not None else {}
    return State(off, tags, slots)


def import_pops(lf, flows):
    """bytes of arguments each import pops: Win32 imports are stdcall, so the pushes right before
    each call; imports whose calls are followed by add esp (cdecl, wsprintfA) pop none. Sites that
    disagree or cannot be read leave it unknown."""
    an = lf.an
    seen = {}
    cdecl = set()
    for e, fl in flows.items():
        addrs = an.functions[e]
        targets = set()
        for ins, succ, kind, target, xt in fl:
            if len(succ) > 1 or (succ and succ[0] != ins.next):
                targets.update(succ)
        for k, a in enumerate(addrs):
            ins = an.ins[a]
            if ins.mn != "call" or not ins.ops or ins.ops[0][0] == "i":
                continue
            imp = lf.import_of(ins.ops[0])
            if imp is not None and k + 1 < len(addrs):
                nx = an.ins[addrs[k + 1]]
                if nx.mn == "add" and nx.ops[0][0] == "r" and nx.ops[0][1] == "esp":
                    cdecl.add(imp)
            n, j, ok = 0, k - 1, True
            while j >= 0 and addrs[j] not in targets and addrs[j + 1] not in targets:
                pi = an.ins[addrs[j]]
                if pi.next != addrs[j + 1]:
                    break
                if pi.mn == "push":
                    n += 4 if not (pi.ops[0][0] == "r" and pi.ops[0][1] in R16) else 2
                elif pi.mn in ("call", "ret") or pi.mn in JCC or pi.mn == "jmp":
                    break
                elif pi.mn in ("pop", "pushal", "popal", "pushfd", "popfd", "leave") or (
                        pi.ops and pi.ops[0][0] == "r" and pi.ops[0][1] == "esp"):
                    ok = False
                    break
                j -= 1
            if ok:
                SITE_PUSHES[a] = n
                if imp is not None:
                    seen.setdefault(imp, set()).add(n)
    out = {}
    for imp, ns in seen.items():
        if imp in cdecl:
            out[imp] = 0
        elif len(ns) == 1:
            out[imp] = ns.pop()
    return out


def analyse(lf):
    an = lf.an
    flows = {e: lf.flow(e) for e in an.functions}
    ipops = import_pops(lf, flows)
    _KEEP = _EBX | _EBP | _ESI | _EDI
    pres = {e: RALL & ~(1 << ESP_I) for e in flows}
    pops = {e: None for e in flows}          # bytes of arguments popped by ret (None: unknown or mixed)
    # ret sizes: those of the function's own rets; tails take their target's
    for e, fl in flows.items():
        n = {ins.ops[0][1] if ins.ops else 0 for ins, _, kind, _, _ in fl if kind == "ret"}
        for ins, _, kind, _, _ in fl:
            if kind == "itail" and lf.import_of(ins.ops[0]) is not None:
                n.add(ipops.get(lf.import_of(ins.ops[0]), "?"))
        if "?" in n:
            pops[e] = None
            continue
        pops[e] = n.pop() if len(n) == 1 else (None if n else "none")
    for _ in range(20):
        changed = False
        for e, fl in flows.items():
            if pops[e] == "none":
                ts = {pops.get(t) for ins, _, kind, t, xt in fl for t in ([t] if kind == "tail" else []) + xt}
                ts.discard("none")
                if len(ts) == 1 and None not in ts:
                    pops[e] = ts.pop()
                    changed = True
        if not changed:
            break
    for e in pops:
        if pops[e] == "none":
            pops[e] = None

    def one(e):
        fl = flows[e]
        by = {ins.addr: (ins, succ, kind, target, xt) for ins, succ, kind, target, xt in fl}
        init = State(0, tuple(("E", i) for i in range(8)), {})
        states = {e: init}
        work = [e]
        result = RALL & ~(1 << ESP_I)
        seen_exit = False
        steps = 0
        while work:
            steps += 1
            if steps > 200000:
                return 0
            a = work.pop()
            if a not in by:
                continue
            ins, succ, kind, target, xt = by[a]
            st = states[a]
            off, tags, slots = st.off, list(st.tags), dict(st.slots)
            mn = ins.mn
            ops = ins.ops

            def exit_check(tgt_pres):
                nonlocal result, seen_exit
                seen_exit = True
                if e in DEBUG:
                    print("exit", hex(a), mn, "off", off, "tags", tags, "target pres", hex(tgt_pres))
                if off != 0:
                    result = 0
                    return
                m = 0
                for i in range(8):
                    if i != ESP_I and tags[i] == ("E", i):
                        m |= 1 << i
                result &= m & tgt_pres

            # ---- exits ----
            if kind == "ret":
                exit_check(RALL)
                continue
            if kind == "tail":
                exit_check(pres.get(target, 0))
                continue
            if kind == "itail":
                exit_check(_KEEP if lf.import_of(ops[0]) is not None else 0)
                continue
            for t in xt:                     # a conditional or table jump into another function
                exit_check(pres.get(t, 0))
            # ---- memory writes through the stack ----
            mo = _mem_write_op(ins)
            if mo is not None:
                _, seg, base, index, scale, disp, size = mo
                addr = None
                if base == "esp" and off is not None:
                    addr = off + disp
                elif base == "ebp" and tags[EBP_I] and tags[EBP_I][0] == "S":
                    addr = tags[EBP_I][1] + disp
                if base in ("esp", "ebp") or index in ("esp", "ebp"):
                    if addr is None or index is not None:
                        slots = {}
                    else:
                        for k in list(slots):
                            if k < addr + (size or 4) and addr < k + 4:
                                slots[k] = None
            # ---- the instruction ----
            r0 = _reg(ops[0]) if ops else None
            full0 = bool(ops) and ops[0][0] == "r" and ops[0][1] in R32
            if mn == "push":
                if off is not None:
                    off -= 4
                    v = None
                    if full0:
                        v = tags[r0] if r0 != ESP_I else (("S", off + 4) if off is not None else None)
                    slots[off] = v
            elif mn == "pop":
                v = slots.pop(off, None) if off is not None else None
                if off is not None:
                    off += 4
                if full0:
                    if r0 == ESP_I:
                        off = None
                    else:
                        tags[r0] = v
                elif r0 is not None:
                    tags[r0] = None
            elif kind == "call":
                if off is not None:
                    for k in [k for k in slots if k < off]:
                        del slots[k]
                p = pres.get(target, 0)
                for i in range(8):
                    if i != ESP_I and not (p >> i) & 1:
                        tags[i] = None
                n = pops.get(target)
                if off is not None and n is not None:
                    off += n
                    for k in [k for k in slots if k < off]:
                        del slots[k]
                else:
                    off = None
            elif kind == "icall" or mn == "call":
                imp = lf.import_of(ops[0]) if ops else None
                keep = _KEEP if imp is not None else 0
                for i in range(8):
                    if i != ESP_I and not (keep >> i) & 1:
                        tags[i] = None
                # imports: as measured over their sites; calls through pointers into game code (Watcom:
                # the callee pops its stack arguments): the bytes pushed right before this call
                n = ipops.get(imp) if imp is not None else SITE_PUSHES.get(a)
                if off is not None and n is not None:
                    off += n
                    for k in [k for k in slots if k < off]:
                        del slots[k]
                else:
                    off = None
            elif mn in ("sub", "add") and full0 and r0 == ESP_I and ops[1][0] == "i":
                if off is not None:
                    v = ops[1][1] & 0xFFFFFFFF
                    v = v - (1 << 32) if v & 0x80000000 else v
                    off = off - v if mn == "sub" else off + v
                    for k in [k for k in slots if k < off]:
                        del slots[k]
            elif mn == "lea" and full0 and r0 == ESP_I:
                _, seg, base, index, scale, disp, _ = ops[1]
                d = disp - (1 << 32) if disp & 0x80000000 else disp
                if index is None and base == "esp" and off is not None:
                    off += d
                elif index is None and base == "ebp" and tags[EBP_I] and tags[EBP_I][0] == "S":
                    off = tags[EBP_I][1] + d
                else:
                    off = None
                if off is not None:
                    for k in [k for k in slots if k < off]:
                        del slots[k]
                else:
                    slots = {}
            elif mn == "lea" and full0:
                _, seg, base, index, scale, disp, _ = ops[1]
                d = disp - (1 << 32) if disp & 0x80000000 else disp
                if index is None and base == "esp" and off is not None:
                    tags[r0] = ("S", off + d)
                elif index is None and base and R32.get(base) is not None and tags[R32[base]] and tags[R32[base]][0] == "S":
                    tags[r0] = ("S", tags[R32[base]][1] + d)
                else:
                    tags[r0] = None
            elif mn == "mov" and full0 and ops[1][0] == "r" and ops[1][1] in R32:
                src = R32[ops[1][1]]
                if r0 == ESP_I:
                    t = ("S", off) if src == ESP_I and off is not None else tags[src]
                    if t and t[0] == "S":
                        off = t[1]
                        for k in [k for k in slots if k < off]:
                            del slots[k]
                    else:
                        off, slots = None, {}
                else:
                    tags[r0] = ("S", off) if src == ESP_I else tags[src]
                    if src == ESP_I and off is None:
                        tags[r0] = None
            elif mn == "leave":
                t = tags[EBP_I]
                if t and t[0] == "S":
                    off = t[1]
                    for k in [k for k in slots if k < off]:
                        del slots[k]
                    tags[EBP_I] = slots.pop(off, None)
                    off += 4
                else:
                    off, slots = None, {}
                    tags[EBP_I] = None
            elif mn in ("pushal", "pushfd"):
                if off is not None:
                    n = 32 if mn == "pushal" else 4
                    off -= n
                    for k in range(off, off + n, 4):
                        slots[k] = None
            elif mn in ("popal", "popfd"):
                if off is not None:
                    n = 32 if mn == "popal" else 4
                    for k in range(off, off + n, 4):
                        slots.pop(k, None)
                    off += n
                if mn == "popal":
                    for i in range(8):
                        if i != ESP_I:
                            tags[i] = None
            else:
                w = reg_writes(ins)
                if (w >> ESP_I) & 1:
                    off, slots = None, {}
                for i in range(8):
                    if i != ESP_I and (w >> i) & 1:
                        tags[i] = None
            if e in DEBUG and st.off is not None and off is None:
                print("lost", hex(a), ins.text)
            new = State(off, tuple(tags), slots)
            for s_ in succ:
                old = states.get(s_)
                m = new if old is None else _merge(old, new)
                if old is None or m.key() != old.key():
                    states[s_] = m
                    work.append(s_)
        return result if seen_exit else RALL & ~(1 << ESP_I)

    for it in range(30):
        changed = 0
        for e in flows:
            r = one(e) & pres[e]
            if r != pres[e]:
                pres[e] = r
                changed += 1
        if not changed:
            break
    return pres, pops
