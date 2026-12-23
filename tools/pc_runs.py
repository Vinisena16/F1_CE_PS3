"""PC runs (dbg/perf_<name>): per-frame numbers averaged over the race windows. usage: python -I tools/pc_runs.py <name> [...]"""
import re, statistics as st, sys
from pathlib import Path
DBG = Path(__file__).resolve().parents[1] / "dbg"
def num(p, l):
    m = re.search(p, l); return float(m.group(1)) if m else None
def run(d):
    log = d / "f1ce_recomp.log"
    lines = log.read_text(errors="replace").splitlines()
    start = next((i for i, l in enumerate(lines) if "3D scene detected" in l), None)
    if start is None: return None
    win, cur = [], None
    for l in lines[start:]:
        if "perf: " in l and " fps |" in l:
            cur = {"fps": num(r"perf: ([\d.]+) fps", l), "draws": num(r"\| (\d+) draws", l), "verts": num(r"draws (\d+) verts", l)}
            win.append(cur)
        elif cur is None: continue
        elif "perf gpu: busy" in l: cur["gpu"] = num(r"busy ([\d.]+) ms", l)
        elif "perf gpu passes" in l: cur["mainp"] = num(r"00740000 \d+x\d+(?: msaa)? ([\d.]+) ms", l)
        elif "pacing: " in l and "frames, ms p50" in l:
            for k, p in (("p50", r"p50 ([\d.]+)"), ("p90", r"p90 ([\d.]+)"), ("p99", r"p99 ([\d.]+)"), ("low", r"1% low ([\d.]+)")): cur[k] = num(p, l)
        elif "cpu: " in l and "cores at" in l: cur["cores"] = num(r"cpu: ([\d.]+) cores", l)
        elif "thread cpu:" in l:
            for k in ("rsx", "rsx parse", "ppu main", "ppu Audio_Threa"):
                v = num(re.escape(k) + r" ([\d.]+)", l)
                if v is not None: cur[k] = v
            cur["spu"] = sum(float(x) for x in re.findall(r"spu w\d ([\d.]+)", l))
            cur["task"] = sum(float(x) for x in re.findall(r"spu task ([\d.]+)", l))
        elif "perf front:" in l:
            cur["dc"] = num(r"draw calls ([\d.]+)", l); cur["attr"] = num(r"attributes ([\d.]+)", l)
        elif "perf vtx:" in l:
            cur["idx"] = num(r"([\d.]+) indices rebuilt", l); cur["perdraw"] = num(r"per draw ([\d.]+)", l); cur["tidx"] = num(r"index ([\d.]+) hash", l)
        elif "perf queue:" in l: cur["ridle"] = num(r"renderer idle ([\d.]+)", l)
        elif "geom hle:" in l and "cores in jobs" in l:
            cur["gjobs"] = num(r"geom hle: (\d+) jobs/s", l); cur["gc"] = num(r"([\d.]+) cores in jobs", l); cur["gg"] = num(r"([\d.]+) in grabs", l)
        elif "geom ring" in l and "MB" in l: cur["ring"] = num(r"([\d.]+) MB", l)
    race = [w for w in win if (w.get("draws") or 0) >= 1500][1:]
    def a(k):
        v = [w[k] for w in race if w.get(k) is not None]; return st.mean(v) if v else float("nan")
    r = {k: a(k) for k in ("fps","draws","verts","gpu","mainp","p50","p90","p99","low","cores","rsx","rsx parse","ppu main","spu","task","dc","attr","idx","perdraw","tidx","ridle","gjobs","gc","gg")}
    r["n"] = len(race); return r
print(f"{'run':18s} n  {'fps':>5} {'p50':>5} {'p90':>5} {'p99':>5} {'1%lo':>5} | cpu ms/frame: {'all':>5} {'rsx':>5} {'parse':>5} {'main':>5} {'spu':>5} | {'draws':>5} {'verts':>8} {'idx copied':>10} {'us/dr':>5} | {'GPU ms':>6} {'main p':>6} | geom us/job jobs/fr cores grabs | idle")
for n in sys.argv[1:]:
    d = DBG / f"perf_{n}"
    r = run(d) if d.exists() else None
    if not r: print(n, "no data"); continue
    f = r["fps"]
    ms = lambda k: r[k] * 1000 / f
    print(f"{n:18s} {r['n']:2d} {f:5.1f} {r['p50']:5.1f} {r['p90']:5.1f} {r['p99']:5.1f} {r['low']:5.1f} |              {ms('cores'):6.1f} {ms('rsx'):5.1f} {ms('rsx parse'):5.1f} {ms('ppu main'):5.1f} {ms('spu'):5.1f} | {r['draws']:5.0f} {r['verts']:8.0f} {r['idx']:10.0f} {1000*ms('rsx')/r['draws']:5.2f} | {r['gpu']:6.2f} {r['mainp']:6.2f} | {1e6*r['gc']/r['gjobs']:6.1f} {r['gjobs']/f:6.0f} {r['gc']:.2f} {r['gg']:.2f} | {r['ridle']:.2f}")
