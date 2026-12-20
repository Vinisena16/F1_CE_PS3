"""F1CE_ZPASS_TRACE timeline: report waits per second relative to "3D scene detected", with the renderer's share.
usage: python -I zpass_timeline.py <dbg/perf_X/f1ce_recomp.log> [seconds before] [seconds after]"""
import re
import sys
from collections import defaultdict

log, before, after = sys.argv[1], float(sys.argv[2]) if len(sys.argv) > 2 else 20, float(sys.argv[3]) if len(sys.argv) > 3 else 25
lines = open(log, errors="replace").read().splitlines()
scene = None
for l in lines:
    m = re.search(r"3D scene detected .* at ([\d.]+) s", l)
    if m:
        scene = float(m.group(1))
        break
if scene is None:
    sys.exit("no scene line")
W = re.compile(r"zpass wait: ([\d.]+) ms at ([\d.]+) s, frame (\d+) wants (\d+) \(oldest (-?\d+)\) \| renderer: GPU ([\d.]+) swapchain ([\d.]+) "
               r"idle ([\d.]+) semaphores ([\d.]+) ms, at flip (\d+), frame (\d+) draws")
S = re.compile(r"pacing: slow frame ([\d.]+) ms at ([\d.]+) s")
bins = defaultdict(lambda: [0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0, 0])   # n, ms, gpu, swap, idle, sem, longest, draws, lag
slow = defaultdict(list)
for l in lines:
    m = W.search(l)
    if m:
        dt, t = float(m.group(1)), float(m.group(2)) - scene
        if -before <= t <= after:
            b = bins[int(t // 1)]
            b[0] += 1; b[1] += dt; b[2] += float(m.group(6)); b[3] += float(m.group(7)); b[4] += float(m.group(8)); b[5] += float(m.group(9))
            b[6] = max(b[6], dt); b[7] = max(b[7], int(m.group(11))); b[8] = max(b[8], int(m.group(3)) - int(m.group(10)))
        continue
    m = S.search(l)
    if m:
        t = float(m.group(2)) - scene
        if -before <= t <= after:
            slow[int(t // 1)].append(float(m.group(1)))
print(f"scene at {scene:.2f} s; per second: waits, ms waited (longest) | renderer during the waits: GPU / swapchain / idle / semaphores ms | max PPU-RSX flip lag, draws | slow frames")
for s in range(int(-before), int(after) + 1):
    b = bins.get(s)
    sl = " ".join(f"{x:.0f}" for x in slow.get(s, []))
    if not b and not sl:
        continue
    b = b or [0] * 9
    rest = b[1] - b[2] - b[3] - b[4] - b[5]
    print(f"{s:+4d} s: {b[0]:3d} waits {b[1]:7.1f} ms (max {b[6]:5.1f}) | GPU {b[2]:6.1f} swap {b[3]:5.1f} idle {b[4]:6.1f} sem {b[5]:6.1f} "
          f"other {rest:7.1f} | lag {b[8]} draws {b[7]:5d} | {sl}")
