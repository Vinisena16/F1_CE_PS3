"""Deck runs: per-frame CPU ms per thread, GPU cycles per frame (busy ms x clock), energy per frame.

usage: python -I tools/deck_cycles.py <deck_bench dir> [...]   (its runs: deck_*/ in it or in its dbg/)
Uses the driving windows only (perf lines 4.. after the 3D scene), like tools/deck_bench.sh's summary.
"""
import re
import statistics as st
import sys
from pathlib import Path


def num(pat, line):
    m = re.search(pat, line)
    return float(m.group(1)) if m else None


def run(d):
    log = d / "f1ce_recomp.log"
    if not log.exists():
        return None
    lines = log.read_text(errors="replace").splitlines()
    start = next((i for i, l in enumerate(lines) if "3D scene detected" in l), None)
    if start is None:
        return None
    win, cur = [], None
    zp = []
    for l in lines[start:]:
        if "perf: " in l and " fps |" in l:
            cur = {"fps": num(r"perf: ([\d.]+) fps", l), "draws": num(r"\| (\d+) draws", l),
                   "prog": num(r"program ([\d.]+)", l), "tex": num(r"textures ([\d.]+)", l),
                   "upl": num(r"uploads ([\d.]+)", l), "vtx": num(r"vertices ([\d.]+)", l),
                   "fifoidle": num(r"fifo idle ([\d.]+)", l)}
            win.append(cur)
        elif cur is None:
            continue
        elif "perf gpu: busy" in l:
            cur["gpu"] = num(r"busy ([\d.]+) ms", l)
            cur["gmax"] = num(r"longest submission ([\d.]+)", l)
        elif "perf gpu passes" in l:
            cur["main"] = num(r"00740000 \d+x\d+(?: msaa)? ([\d.]+) ms", l)
            cur["between"] = num(r"between passes ([\d.]+) ms", l)
        elif "pacing: " in l and "frames, ms p50" in l:
            for k, p in (("p50", r"p50 ([\d.]+)"), ("p90", r"p90 ([\d.]+)"), ("p99", r"p99 ([\d.]+)"), ("low", r"1% low ([\d.]+)")):
                cur[k] = num(p, l)
        elif "cpu: " in l and "cores at" in l:
            cur["cores"] = num(r"cpu: ([\d.]+) cores", l)
        elif "thread cpu:" in l:
            for k in ("rsx", "rsx parse", "ppu main", "ppu Audio_Threa"):
                v = num(re.escape(k) + r" ([\d.]+)", l)
                if v is not None:
                    cur[k] = v
            cur["spu"] = sum(float(x) for x in re.findall(r"spu w\d ([\d.]+)", l))
            cur["task"] = sum(float(x) for x in re.findall(r"spu task ([\d.]+)", l))
        elif "perf front:" in l:
            cur["dc"] = num(r"draw calls ([\d.]+)", l)
            cur["attr"] = num(r"attributes ([\d.]+)", l)
            cur["clr"] = num(r"clears ([\d.]+)", l)
            cur["flip"] = num(r"flip ([\d.]+)", l)
        elif "perf queue:" in l:
            cur["ridle"] = num(r"renderer idle ([\d.]+)", l)
        elif "geom hle:" in l and "cores in jobs" in l:
            cur["gjobs"] = num(r"geom hle: (\d+) jobs/s", l)
            cur["gcores"] = num(r"([\d.]+) cores in jobs", l)
            cur["ggrab"] = num(r"([\d.]+) in grabs", l)
        elif "zpass:" in l and "flips waited" in l:
            zp.append(num(r"\(([\d.]+) ms total", l))
    race = win[3:]
    sens = []
    for l in (d / "sensors.txt").read_text().splitlines() if (d / "sensors.txt").exists() else []:
        p = l.split()
        if len(p) == 5 and p[0] == "1":
            sens.append([float(x) for x in p])
    sens = sens[15:]  # skip the grid

    def a(k):
        v = [w[k] for w in race if w.get(k) is not None]
        return st.mean(v) if v else float("nan")

    fps = a("fps")
    mhz = st.mean(s[2] for s in sens) if sens else float("nan")
    watt = st.mean(s[1] for s in sens) / 1000 if sens else float("nan")
    cmhz = st.mean(s[4] for s in sens) if sens else float("nan")
    r = {k: a(k) for k in ("fps", "draws", "p50", "p90", "p99", "low", "cores", "rsx", "rsx parse", "ppu main", "spu", "task",
                           "dc", "attr", "clr", "flip", "ridle", "gpu", "main", "between", "gmax", "gcores", "ggrab", "gjobs", "prog", "tex", "vtx", "upl")}
    r["rsx_ms"] = r["rsx"] * 1000 / fps
    r["spu_ms"] = r["spu"] * 1000 / fps
    r["main_ms"] = r["ppu main"] * 1000 / fps
    r["cpu_ms"] = r["cores"] * 1000 / fps
    r["mhz"], r["watt"], r["cmhz"] = mhz, watt, cmhz
    r["gcyc"] = r["gpu"] * mhz / 1000  # Mcycles per frame
    r["mJ"] = watt * 1000 / fps
    r["zp"] = st.mean(zp[1:]) if len(zp) > 1 else float("nan")
    return r


for root in sys.argv[1:]:
    print("##", root)
    print(f"{'run':16s} {'fps':>5} {'p50':>5} {'p90':>5} {'p99':>5} {'1%lo':>5} | {'rsx ms':>6} {'idle':>5} {'draws':>5} {'us/dr':>5} | "
          f"{'main':>5} {'spu':>5} {'all cpu':>7} | {'GPU ms':>6} {'MHz':>5} {'Mcyc':>5} {'W':>5} {'mJ/f':>5} {'cpuMHz':>6} | zpass ms/10s | geom cores/grabs")
    for d in sorted([*Path(root).glob("deck_*"), *(Path(root) / "dbg").glob("deck_*")]):
        if not d.is_dir():
            continue
        r = run(d)
        if not r:
            continue
        print(f"{d.name[5:]:16s} {r['fps']:5.1f} {r['p50']:5.1f} {r['p90']:5.1f} {r['p99']:5.1f} {r['low']:5.1f} | {r['rsx_ms']:6.2f} {r['ridle']:5.2f} {r['draws']:5.0f} "
              f"{1000*r['rsx_ms']/r['draws']:5.2f} | {r['main_ms']:5.1f} {r['spu_ms']:5.1f} {r['cpu_ms']:7.1f} | {r['gpu']:6.2f} {r['mhz']:5.0f} {r['gcyc']:5.2f} {r['watt']:5.1f} "
              f"{r['mJ']:5.0f} {r['cmhz']:6.0f} | {r['zp']:6.0f} | {r['gcores']:.2f}/{r['ggrab']:.2f} {r['gjobs']:.0f}/s")
