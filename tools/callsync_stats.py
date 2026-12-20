"""Static count of the guest-register syncs around guest calls in the generated PPU code (tools/recomp.py localize()).

usage: python -I tools/callsync_stats.py [generated dir]   (default: generated/)

For every call site (a line with `c.lr = 0x...;` and a call of sub_XXXXXXXX / call_indirect taking the context) it
counts the locals written back to the context before the call and read again after it, and how many of those are
registers the PPU ABI says a callee preserves (r14-r31, CR fields 2-4 = cr8..cr19, v20-v31). Also counts the FPR
context references (c.f[n]) that localize() leaves in memory. Use it before / after a recomp.py change.
Baseline 2026-12-20 (main eaafcdd): 84191 call sites, 45.9 context accesses per site (GPR 17.1 stores + 17.1 loads,
7.0 + 7.0 of them r14-r31; CR 5.0 + 5.0 bytes; VR 0.8 + 0.8), 147147 c.f[n] references.
"""
import glob
import re
import sys
from collections import Counter
from pathlib import Path

gen = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parent.parent / "generated"
call = re.compile(r"c\.lr = 0x[0-9A-F]+;.*\b(sub_[0-9A-F]{8}|call_indirect)\(c[,)]")
pats = {"GPR stores": re.compile(r"\bc\.r\[(\d+)\] = r\d+;"), "GPR loads": re.compile(r"\br\d+ = c\.r\[(\d+)\];"),
        "CR stores": re.compile(r"\bc\.cr\[(\d+)\] = cr\d+;"), "CR loads": re.compile(r"\bcr\d+ = c\.cr\[(\d+)\];"),
        "VR stores": re.compile(r"\bc\.v\[(\d+)\] = v\d+;"), "VR loads": re.compile(r"\bv\d+ = c\.v\[(\d+)\];")}
preserved = {"GPR": lambda n: 14 <= n <= 31, "CR": lambda n: 8 <= n <= 19, "VR": lambda n: 20 <= n <= 31}
fpr = re.compile(r"\bc\.f\[\d+\]")

calls, fp_refs = 0, 0
tot, kept = Counter(), Counter()
for fn in sorted(glob.glob(str(gen / "ppu_*.cpp"))):
    if fn.endswith("ppu_table.cpp"):
        continue
    for line in open(fn, encoding="utf-8", errors="replace"):
        fp_refs += len(fpr.findall(line))
        if not call.search(line):
            continue
        calls += 1
        for k, rx in pats.items():
            regs = [int(x) for x in rx.findall(line)]
            tot[k] += len(regs)
            kept[k] += sum(1 for r in regs if preserved[k.split()[0]](r))
if not calls:
    sys.exit(f"no call sites found in {gen}")
print(f"{calls} guest call sites, {fp_refs} FPR context references (c.f[n])")
for k in pats:
    print(f"  {k:10s} {tot[k] / calls:5.1f} per call site ({kept[k] / calls:.1f} of them callee-preserved by the ABI)")
print(f"  total {sum(tot.values()) / calls:.1f} context accesses per call site")
