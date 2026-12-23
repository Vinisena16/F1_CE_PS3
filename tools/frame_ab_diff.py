"""frame_ab_diff.py <run folder>: picture check of a renderer switch that alternates two ways of drawing every frame
(F1CE_VK_SPEC=2, F1CE_VK_SPLIT_RESOLVE=2). Run the race with F1CE_DUMP_FRAMES=1 F1CE_DUMP_FROM=1400 F1CE_DUMP_COUNT=240
(1 GB), then this compares the mean image of the even and of the odd frames, against the same frames split so that both
halves hold as many of each (the noise floor). Needs numpy."""
import re, sys
import numpy as np
from pathlib import Path
fs = sorted(Path(sys.argv[1]).glob("frame_[0-9]*.argb"))
n = len(fs) // 4 * 4
w, h = map(int, re.search(r"_(\d+)x(\d+)\.argb", fs[0].name).groups())
acc = np.zeros((4, h, w, 3))
for i, f in enumerate(fs[:n]):
    a = np.fromfile(f, dtype="<u4").reshape(h, w)
    acc[i % 4] += np.stack([(a >> 16) & 255, (a >> 8) & 255, a & 255], -1)
acc /= n / 4
def rep(name, x, y):
    d = x - y
    print(f"{name}: mean diff {d.mean():+.4f}, mean |diff| {np.abs(d).mean():.4f}, p99.9 {np.percentile(np.abs(d), 99.9):.2f}, max {np.abs(d).max():.2f}",
          "per brightness band", " ".join(f"{d[(y >= lo) & (y < hi)].mean():+.3f}" if ((y >= lo) & (y < hi)).any() else "-" for lo, hi in ((0, 16), (16, 48), (48, 96), (96, 160), (160, 256))))
print(n, "frames", w, "x", h)
rep("one way vs the other (even - odd)", (acc[0] + acc[2]) / 2, (acc[1] + acc[3]) / 2)
rep("noise floor (01 - 23)           ", (acc[0] + acc[1]) / 2, (acc[2] + acc[3]) / 2)
rep("noise floor (03 - 12)           ", (acc[0] + acc[3]) / 2, (acc[1] + acc[2]) / 2)
