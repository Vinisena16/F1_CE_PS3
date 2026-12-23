import re, sys
from collections import defaultdict
from pathlib import Path
from statistics import median
H=Path(__file__).resolve().parents[2]/"out/radv"
rows=defaultdict(dict)
for l in (H/"fragment_stats.txt").read_text().splitlines():
    p=l.split("\t"); d=dict(x.split("=",1) for x in p[2:])
    rows[(p[0],int(p[1][1:]))][p[1][0]]={k:float(v) for k,v in d.items()}
keys=["Instructions","VALU","SALU","Branches","Code size","VMEM","Latency","Inverse Throughput","VGPRs"]
pairs=[(k,v["g"],v["s"]) for k,v in rows.items() if len(v)==2]
print(len(pairs),"variants (RADV, VANGOGH)")
for k in keys:
    g=[a[k] for _,a,_ in pairs]; s=[b[k] for _,_,b in pairs]
    print(f"  {k:20s} generic: median {median(g):8.0f} max {max(g):8.0f} | specialised: median {median(s):7.0f} max {max(s):7.0f} | ratio of sums {sum(g)/max(1,sum(s)):.2f}")
print("  code over 32 KB (the instruction cache):", sum(a["Code size"]>32768 for _,a,_ in pairs),"generic,",sum(b["Code size"]>32768 for _,_,b in pairs),"specialised")
# optional weights (program, generic ms, specialised ms per line), e.g. from "perf gpu programs": the RX 6600's GPU time per fragment program (pc_gpu_ms.txt)
P=H/"pc_gpu_ms.txt"
if not P.exists(): sys.exit()
w=[l.split() for l in P.read_text().splitlines() if l[0]!="#"]
g={a[0]:float(a[1]) for a in w}; s={a[0]:float(a[2]) for a in w}
by=defaultdict(list)
for (fh,_),a,b in pairs: by[fh].append((a,b))
print("top programs by this PC's GPU time (generic ms -> specialised ms; RADV estimates for the Deck)")
wg=ws=0
for h,ms in sorted(g.items(),key=lambda x:-x[1])[:22]:
    if h not in by: print("  ",h,f"{ms:.2f} ms: no variant"); continue
    a,b=by[h][0]
    r=b["Inverse Throughput"]/a["Inverse Throughput"]
    wg+=ms; ws+=ms*r
    print(f"  {h} {ms:.2f} -> {s.get(h,0):.2f} ms | instructions {a['Instructions']:.0f} -> {b['Instructions']:.0f}, VALU {a['VALU']:.0f} -> {b['VALU']:.0f}, code {a['Code size']/1024:.0f} -> {b['Code size']/1024:.0f} KB, inverse throughput {a['Inverse Throughput']:.0f} -> {b['Inverse Throughput']:.0f}, latency {a['Latency']:.0f} -> {b['Latency']:.0f}")
print(f"weighted by time: estimated shader cost x{ws/wg:.2f}")
