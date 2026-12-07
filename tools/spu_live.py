"""Are SPU registers live at a pc of workload w0's job? Explores every path from the pc (direct branches, the switch at
0x5298, calls followed and returned from) until each register of interest is written, and reports a path that reads
one first. Used to tell which registers a native piece of w0_cmd.cpp must leave exact (W0_JOB.md).

Conservative where it cannot follow: an indirect call (`bisl`, the job manager's services) reads r3-r12; leaving the
job (`bi` of the link register with no caller on the stack) reads r80-r127 (callee-saved); an unknown indirect branch
reads everything.
usage: python -I tools/spu_live.py <pc hex> <reg> [<reg> ...]    e.g. 5ba4 8 11 21
"""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import spu  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
GUEST, LS, SIZE = 0x10094700, 0x4000, 0xA040
SEG_VADDR, SEG_OFF = 0x10040000, 0x750000
JUMP_TABLES = {0x05298: (0x052A0, 10)}

d = (ROOT / "input" / "EBOOT.elf").read_bytes()
base = SEG_OFF + (GUEST - SEG_VADDR)


def word(pc):
    if not LS <= pc < LS + SIZE:
        return None
    return struct.unpack(">I", d[base + pc - LS:base + pc - LS + 4])[0]


def regs_rw(w):
    """(reads, writes, kind, target) of one instruction."""
    m, f = spu.decode(w)
    rt, ra, rb, rc = w & 0x7F, (w >> 7) & 0x7F, (w >> 14) & 0x7F, (w >> 21) & 0x7F
    if m is None:
        return set(), set(), "stop", None
    if f == "RRR":   # destination in bits 21-27, sources ra rb and the low field
        return {ra, rb, rt}, {rc}, None, None
    if f == "RI18":
        return set(), ({rt} if m == "ila" else set()), None, None
    if f == "RI10":
        if m == "stqd":
            return {rt, ra}, set(), None, None
        return {ra}, {rt}, None, None
    if f == "RI16":
        i16 = spu.sext(w >> 7, 16)
        if m in ("br",):
            return set(), set(), "jump", i16 * 4
        if m in ("bra",):
            return set(), set(), "jumpa", (i16 * 4) & 0x3FFFF
        if m in ("brsl",):
            return set(), {rt}, "call", i16 * 4
        if m in ("brasl",):
            return set(), {rt}, "calla", (i16 * 4) & 0x3FFFF
        if m in ("brnz", "brz", "brhnz", "brhz"):
            return {rt}, set(), "cond", i16 * 4
        if m in ("lqa", "lqr"):
            return set(), {rt}, None, None
        if m in ("stqa", "stqr"):
            return {rt}, set(), None, None
        if m == "iohl":
            return {rt}, {rt}, None, None
        return set(), {rt}, None, None   # il ilh ilhu fsmbi
    if f in ("RI8", "RI7"):
        return {ra}, {rt}, None, None
    # RR
    if m in ("stop", "stopd"):
        return set(), set(), "stop", None
    if m in ("lnop", "nop", "sync", "dsync", "hbr"):
        return set(), set(), None, None
    if m == "rdch" or m == "rchcnt" or m == "mfspr":
        return set(), {rt}, None, None
    if m in ("wrch", "mtspr"):
        return {rt}, set(), None, None
    if m == "stqx":
        return {rt, ra, rb}, set(), None, None
    if m == "bi":
        return {ra}, set(), "bi", ra
    if m in ("biz", "binz", "bihz", "bihnz"):
        return {ra, rt}, set(), "bicond", ra
    if m in ("bisl", "bisled"):
        return {ra}, {rt}, "bisl", ra
    if m == "iret":
        return set(), set(), "stop", None
    if m in ("addx", "sfx", "cgx", "bgx", "mpyhha", "mpyhhau"):
        return {ra, rb, rt}, {rt}, None, None
    if m in ("frest", "frsqest", "xsbh", "xshw", "xswd", "fsm", "fsmh", "fsmb", "gb", "gbh", "gbb", "clz", "cntb",
             "fesd", "frds", "orx"):   # (one source: the rb field is unused)
        return {ra}, {rt}, None, None
    return {ra, rb}, {rt}, None, None


def live(start, want):
    want = frozenset(want)
    todo = [(start, want, ())]
    seen = set()
    found = {}
    while todo:
        pc, regs, stack = todo.pop()
        while regs:
            key = (pc, regs, stack)
            if key in seen:
                break
            seen.add(key)
            w = word(pc)
            if w is None:
                for r in regs: found.setdefault(r, f"leaves the image at {pc:05x}")
                break
            reads, writes, kind, tgt = regs_rw(w)
            hit = regs & reads
            for r in hit:
                found.setdefault(r, f"read at {pc:05x} ({spu.disasm(w, pc)})")
            regs = regs - hit - writes
            if not regs:
                break
            if kind is None:
                pc += 4
            elif kind == "stop":
                break
            elif kind == "jump":
                pc = (pc + tgt) & 0x3FFFF
            elif kind == "jumpa":
                pc = tgt
            elif kind == "cond":
                todo.append(((pc + tgt) & 0x3FFFF, regs, stack))
                pc += 4
            elif kind in ("call", "calla"):
                t = (pc + tgt) & 0x3FFFF if kind == "call" else tgt
                rt = w & 0x7F
                nxt = pc + 4
                # brsl rN,next; ai rN,rN,8; bi rN: the pc into a register (interrupt toggles): just go on
                if t == nxt:
                    pc = nxt
                    continue
                if len(stack) > 12:
                    break
                stack = stack + ((rt, nxt),)
                pc = t
            elif kind == "bisl":
                for r in regs & set(range(3, 13)):
                    found.setdefault(r, f"indirect call at {pc:05x}")
                regs = regs - set(range(3, 13)) - writes
                pc += 4
            elif kind == "bi":
                ra = tgt
                prev = word(pc - 4)
                if prev is not None and spu.disasm(prev, pc - 4) == f"ai r{ra},r{ra},8":
                    pc += 4   # the interrupt-toggle idiom
                    continue
                if pc in JUMP_TABLES:
                    tab, n = JUMP_TABLES[pc]
                    for i in range(n):
                        todo.append(((tab + struct.unpack(">I", d[base + tab - LS + 4 * i:base + tab - LS + 4 * i + 4])[0]) & 0x3FFFF, regs, stack))
                    break
                if stack and stack[-1][0] == ra:
                    pc = stack[-1][1]
                    stack = stack[:-1]
                    continue
                if ra == 0 and not stack:
                    for r in regs & set(range(80, 128)):
                        found.setdefault(r, f"callee-saved at the return {pc:05x}")
                    break
                for r in regs:
                    found.setdefault(r, f"unknown indirect branch at {pc:05x}")
                break
            elif kind == "bicond":
                for r in regs:
                    found.setdefault(r, f"conditional indirect branch at {pc:05x}")
                break
    return found


if __name__ == "__main__":
    pc = int(sys.argv[1], 16)
    regs = [int(r) for r in sys.argv[2:]]
    f = live(pc, regs)
    for r in regs:
        print(f"r{r}: {'LIVE - ' + f[r] if r in f else 'dead'}")
