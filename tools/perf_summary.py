"""Summary of tools/perf_bench.sh runs: race windows only (5 s windows after the 3D scene whose perf line has >= 1500
draws; the first one, which holds the load, is skipped).

usage: python -I tools/perf_summary.py <run name> [<run name> ...]   (reads dbg/perf_<name>/f1ce_recomp.log)

Per run: fps, frame pacing (p99 frame time and 1% low, averaged over the windows, worst window in brackets), frames over
40 ms, GPU busy ms per frame and the longest submission, the 4x MSAA main pass and "between passes" (resolves,
barriers), process cores and per-thread cores, the renderer's semaphore waits and draw-call time, draws per frame.
Then the occlusion report waits of cellGcmSetFlip (zpass lines: ms waited per 10 s / longest single wait) and the
frames over 45 ms (the race-start physics burst is one of them).
"""
import re
import statistics as st
import sys
from pathlib import Path

DBG = Path(__file__).resolve().parent.parent / "dbg"


def num(pat, line, cast=float):
    m = re.search(pat, line)
    return cast(m.group(1)) if m else None


def summ(name):
    p = DBG / f"perf_{name}" / "f1ce_recomp.log"
    if not p.exists():
        return f"{name}: no log ({p})"
    lines = p.read_text(errors="replace").splitlines()
    start = next((i for i, l in enumerate(lines) if "3D scene detected" in l), None)
    if start is None:
        return f"{name}: no 3D scene"
    win, cur, slow, zp = [], None, [], []
    zp_seen = False
    for l in lines[start:]:
        if "perf: " in l and " fps |" in l:
            cur = {"fps": num(r"perf: ([\d.]+) fps", l), "draws": num(r"\| (\d+) draws", l)}
            win.append(cur)
        elif "pacing: slow frame" in l:
            slow.append(num(r"slow frame ([\d.]+) ms", l))
        elif "zpass:" in l and "flips waited" in l:
            # (the first line after the scene covers mostly the boot loading screen, whose flips all wait at vsync)
            pre_scene = not zp_seen
            zp_seen = True
            if pre_scene:
                continue
            zp.append((num(r"\(([\d.]+) ms total", l), num(r"longest ([\d.]+) ms", l)))
        elif cur is None:
            continue
        elif "perf gpu: busy" in l:
            cur["gpu"] = num(r"busy ([\d.]+) ms", l)
            cur["gmax"] = num(r"longest submission ([\d.]+)", l)
            cur["subs"] = num(r"([\d.]+) submissions at pass breaks", l)
        elif "perf gpu passes" in l:
            cur["main"] = num(r"00740000 \d+x\d+(?: msaa)? ([\d.]+) ms", l)
            cur["between"] = num(r"between passes ([\d.]+) ms", l)
        elif "pacing: " in l and "frames, ms p50" in l:
            cur["p99"] = num(r"p99 ([\d.]+)", l)
            cur["low"] = num(r"1% low ([\d.]+)", l)
            cur["o40"] = num(r">40 ms (\d+)", l)
        elif "cpu: " in l and "cores at" in l:
            cur["cores"] = num(r"cpu: ([\d.]+) cores", l)
        elif "thread cpu:" in l:
            for k in ("rsx", "rsx parse", "ppu main", "usbd"):
                v = num(re.escape(k) + r" ([\d.]+)", l)
                if v is not None:
                    cur[k] = v
            cur["spu"] = sum(float(x) for x in re.findall(r"spu w\d ([\d.]+)", l))
        elif "perf front:" in l:
            cur["sem"] = num(r"semaphore waits ([\d.]+)", l)
            cur["dc"] = num(r"draw calls ([\d.]+)", l)
    race = [w for w in win if (w.get("draws") or 0) >= 1500][1:]
    if not race:
        return f"{name}: no race windows"

    def vals(k):
        return [w[k] for w in race if w.get(k) is not None]

    def avg(k):
        v = vals(k)
        return st.mean(v) if v else float("nan")

    def ext(k, f):
        v = vals(k)
        return f(v) if v else float("nan")

    out = (f"{name}: {len(race)} windows | fps {avg('fps'):.1f} (min {ext('fps', min):.1f}) | p99 {avg('p99'):.1f} ms "
           f"(worst {ext('p99', max):.1f}) 1% low {avg('low'):.1f} (min {ext('low', min):.1f}) >40 ms {sum(w.get('o40') or 0 for w in race):.0f}"
           f" | GPU {avg('gpu'):.1f} ms, longest submission {avg('gmax'):.1f}, {avg('subs'):.1f} submissions at pass breaks, main pass {avg('main'):.1f}, between passes {avg('between'):.1f}"
           f" | cores {avg('cores'):.2f}: rsx {avg('rsx'):.2f} parse {avg('rsx parse'):.2f} main {avg('ppu main'):.2f} "
           f"SPU workers {avg('spu'):.2f} usbd {avg('usbd'):.2f} | renderer semaphore waits {avg('sem'):.1f} ms, draw calls {avg('dc'):.1f} ms"
           f" | {avg('draws'):.0f} draws")
    if zp:
        out += "\n   report waits per 10 s (ms total / longest): " + " ".join(f"{a:.0f}/{b:.1f}" for a, b in zp)
    if slow:
        out += "\n   frames over 45 ms: " + " ".join(f"{x:.0f}" for x in slow)
    return out


if __name__ == "__main__":
    for n in sys.argv[1:]:
        print(summ(n))
