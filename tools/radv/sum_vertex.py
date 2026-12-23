from collections import defaultdict
from pathlib import Path
from statistics import median
H=Path(__file__).resolve().parents[2]/"out/radv"
rows=defaultdict(dict)
for l in (H/"vertex_stats.txt").read_text().splitlines():
    p=l.split("\t"); d=dict(x.split("=",1) for x in p[2:]); rows[int(p[1][1:])][p[1][0]]={k:float(v) for k,v in d.items()}
v=[l.split() for l in (H/"vertex_variants.txt").read_text().splitlines()]
print("variants",len(v),"| programs",len({(a[1],a[2]) for a in v}),"| without the vertex words",len({tuple(a[:22]) for a in v}),"| vertex programs",len({a[1] for a in v}),"| vertex program + formats",len({(a[1],*a[22:]) for a in v}))
pairs=[(r["g"],r["s"]) for r in rows.values() if len(r)==2]
for k in ["Instructions","VALU","SALU","Branches","Code size","VMEM","Latency","Inverse Throughput","VGPRs"]:
    g=[a[k] for a,_ in pairs]; s=[b[k] for _,b in pairs]
    print(f"  {k:20s} generic: median {median(g):7.0f} max {max(g):7.0f} | specialised: median {median(s):6.0f} max {max(s):6.0f} | ratio of sums {sum(g)/max(1,sum(s)):.2f}")
import collections
c=collections.Counter(x for a in v for x in a[23:] if x!="0"); print("format words:",[(int(k)&15,(int(k)>>4)&15,"ring" if int(k)&512 else "heap","mod" if int(k)&256 else "","whole" if int(k)&1024 else "UNALIGNED","" if int(k)&2048 else "DIV",n) for k,n in c.most_common(30)])
