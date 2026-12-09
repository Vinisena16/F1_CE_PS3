"""Reads w0_timeline.txt (F1CE_W0_TIMELINE, hle_joblist.cpp) and reports what the main PPU thread waits for:
its frame split (job manager waits per queue, sleeps, flip waits, the rest), the life of the w0 queue's jobs (push,
grab, start, end, completion seen in the queue line), the state of the SPU workers while main waits on the w0 queue,
and the native job manager's grabs per queue.
usage: python -I tools/w0_timeline.py <w0_timeline.txt> [--waits N]   (N: print the N longest w0 waits in detail)
"""
import bisect
import collections
import sys


def pct(v, n):
    return 100.0 * v / n if n else 0.0


def quantile(v, q):
    if not v:
        return 0.0
    v = sorted(v)
    return v[min(len(v) - 1, int(q * len(v)))]


def main():
    path = sys.argv[1]
    show = int(sys.argv[sys.argv.index("--waits") + 1]) if "--waits" in sys.argv else 0
    queues = {}
    ev = []
    for line in open(path, encoding="utf-8"):
        if line.startswith("# queues:"):
            p = line.split()
            queues = {int(p[i + 1], 16): p[i] for i in range(2, len(p), 2)}
            continue
        if line.startswith("#"):
            continue
        t, k, who, a, b, c, d = line.split()
        ev.append((float(t), k, int(who), int(a, 16), int(b, 16), int(c, 16), int(d)))
    w0q = next(q for q, n in queues.items() if n == "w0")
    qname = lambda q: queues.get(q, f"{q:08x}")  # noqa: E731
    t_end = ev[-1][0]

    # ---- main thread: frames, waits, sleeps, flips
    main_id = next(e[3] for e in ev if e[2] == 255 and e[3] & 0x80000000)
    flips = [e[0] for e in ev if e[1] == "F" and e[3] == main_id]
    waits, open_w = [], {}
    for t, k, who, a, b, c, d in ev:
        if k == "W":
            open_w[a] = (t, b)
        elif k == "w" and a in open_w:
            t0, q = open_w.pop(a)
            waits.append((a, q, t0, t))
    mwaits = [w for w in waits if w[0] == main_id]
    span0, span1 = flips[0], flips[-1]
    nfr = len(flips) - 1
    span = span1 - span0
    inside = lambda t0, t1: max(0.0, min(t1, span1) - max(t0, span0))  # noqa: E731
    by_q = collections.Counter()
    for _, q, t0, t1 in mwaits:
        by_q[q] += inside(t0, t1)
    sleep = sum(inside(e[0] - e[6] / 1000, e[0]) for e in ev if e[1] == "Z" and e[3] == main_id)
    flipw = sum(inside(e[0] - e[6] / 1000, e[0]) for e in ev if e[1] == "F" and e[3] == main_id)
    print(f"{path}: {nfr} frames in {span / 1e6:.2f} s ({nfr / span * 1e6:.1f} fps), {len(ev)} events")
    print("main thread per frame (ms):", " ".join(f"wait {qname(q)} {v / nfr / 1000:.2f}" for q, v in by_q.most_common()),
          f"sleep {sleep / nfr / 1000:.2f} flip {flipw / nfr / 1000:.2f}",
          f"other {(span - sum(by_q.values()) - sleep - flipw) / nfr / 1000:.2f} of {span / nfr / 1000:.2f}")
    w0w = [w for w in mwaits if w[1] == w0q]
    dur = [w[3] - w[2] for w in w0w]
    print(f"main waits on w0: {len(w0w) / nfr:.1f} per frame, us: median {quantile(dur, .5):.0f} p90 {quantile(dur, .9):.0f}"
          f" max {max(dur, default=0):.0f}; {sum(1 for x in dur if x < 5) / max(len(dur), 1) * 100:.0f}% under 5 us")

    # ---- worker runs (R / r)
    runs = collections.defaultdict(list)   # worker -> [(t0, t1, wid)]
    open_r = {}
    for t, k, who, a, *_ in ev:
        if k == "R":
            open_r[who] = (t, a)
        elif k == "r" and who in open_r:
            t0, wid = open_r.pop(who)
            runs[who].append((t0, t, wid))
    workers = sorted(runs)

    # ---- w0 queue jobs. The job manager takes job n+1 (G, its buffers start loading: B) before job n's body runs: per
    # SPU the order is S(n) E(n) G(n+1) B... body(n) ... S(n+1). A builder job's body is the native command loop run (L,
    # returned at the loop's end) after its E; the other job binary has no L. Its completion shows in the queue line (H)
    # when that SPU's halfword moves past it.
    jobs, last_e = [], {}
    for t, k, who, a, b, c, d in ev:
        if k == "G" and a == w0q:
            jobs.append({"spu": who, "idx": b, "g": t, "e": None, "body": None, "seen": None})
        elif k == "E" and a == w0q:
            for j in reversed(jobs):
                if j["spu"] == who and j["idx"] == b and j["e"] is None:
                    j["e"] = t
                    last_e[who] = j
                    break
        elif k == "L" and b == 1 and who in last_e:
            last_e.pop(who)["body"] = (t - d / 1000, t)
    hl = [(e[0], e[3], e[4], e[5]) for e in ev if e[1] == "H"]
    ht = [h[0] for h in hl]
    for j in jobs:
        start = (j["body"] or (0, j["e"] or 0))[1]
        if not start or j["spu"] >= 6:
            continue
        for h in hl[bisect.bisect_left(ht, start):bisect.bisect_left(ht, start + 50000)]:
            word = h[1 + j["spu"] // 2]
            if ((word >> 16) if j["spu"] % 2 == 0 else word) & 0xFFFF != j["idx"]:
                j["seen"] = h[0]
                break
    done = [j for j in jobs if j["e"] is not None and span0 <= j["g"] < span1]
    builders = [j for j in done if j["body"]]
    bodies = [j["body"][1] - j["body"][0] for j in builders]
    print(f"w0 queue: {len(done) / nfr:.1f} jobs per frame ({len(builders) / nfr:.1f} render-list builder jobs); builder "
          f"bodies {sum(bodies) / nfr / 1000:.2f} ms per frame, us median {quantile(bodies, .5):.0f} p90 "
          f"{quantile(bodies, .9):.0f} max {max(bodies, default=0):.0f}; body end -> seen us median "
          f"{quantile([j['seen'] - j['body'][1] for j in builders if j['seen']], .5):.0f}")
    w0run = sum(inside(t0, t1) for w in workers for t0, t1, wid in runs[w] if wid == 0)
    print(f"w0 runs: {w0run / nfr / 1000:.2f} ms of worker time per frame ({pct(sum(bodies), w0run):.0f}% builder bodies)")

    # ---- jobs waiting in the queue (pushed, not grabbed yet): every push is one job and each is grabbed once, so the
    # count is pushes - grabs, up to the backlog at the capture's start (taken as the smallest value seen). (The queue
    # line's high halfword is the highest head the job manager reached, not the PPU's push position.)
    qs, n = [], 0
    for t, k, who, a, b, c, d in ev:
        if k == "P" and b == w0q:
            n += 1
        elif k == "G" and a == w0q:
            n -= 1
        else:
            continue
        qs.append((t, n))
    low = min((q[1] for q in qs), default=0)
    qs = [(t, v - low) for t, v in qs]
    qt = [q[0] for q in qs]

    def depth_at(t):
        i = bisect.bisect_right(qt, t) - 1
        return qs[i][1] if i >= 0 else 0

    # ---- state of the workers while main waits on w0 (sampled every 5 us)
    def wid_at(w, t):
        r = runs[w]
        i = bisect.bisect_right(r, (t, float("inf"), 99)) - 1
        return r[i][2] if i >= 0 and r[i][0] <= t < r[i][1] else -1
    states, detail = collections.Counter(), collections.Counter()
    total = 0
    for _, _, t0, t1 in w0w:
        t = t0
        while t < t1:
            wids = [wid_at(w, t) for w in workers]
            idle, in_w0 = wids.count(-1), wids.count(0)
            other = len(wids) - idle - in_w0
            queued = depth_at(t) > 0   # (not taken by any SPU yet: each SPU in w0 holds the body running and the next)
            if in_w0 and queued and idle:
                key = "w0 running, more jobs queued, idle workers"
            elif in_w0 and queued:
                key = "w0 running, more jobs queued, no idle worker"
            elif in_w0:
                key = "w0 running, no more jobs queued"
            elif depth_at(t) and idle:
                key = "w0 not running, jobs queued, idle workers"
            elif depth_at(t):
                key = "w0 not running, jobs queued, workers busy elsewhere"
            else:
                key = "w0 not running, queue empty (completion not seen yet)"
            states[key] += 1
            detail[f"in-w0 {in_w0} idle {idle} other {other} depth {min(depth_at(t), 9)}"] += 1
            total += 1
            t += 5
    print(f"while main waits on w0 ({total * 5 / nfr / 1000:.2f} ms per frame, 5 us samples):")
    for k, v in states.most_common():
        print(f"  {pct(v, total):5.1f}%  {k}")
    print("  most frequent:", ", ".join(f"[{k}] {pct(v, total):.0f}%" for k, v in detail.most_common(6)))

    # ---- per worker: time per workload
    print("worker time per workload (share of the capture):")
    for w in workers:
        per = collections.Counter()
        for t0, t1, wid in runs[w]:
            per[wid] += inside(t0, t1)
        print(f"  spu{w}: idle {pct(span - sum(per.values()), span):.0f}% " +
              " ".join(f"w{k} {pct(v, span):.0f}%" for k, v in sorted(per.items())))

    # ---- grabs per queue
    print("native grabs per queue: count/frame, ns median/p99, passes avg, failed updates/frame, empty grabs/frame")
    gq = collections.defaultdict(list)
    for t, k, who, a, b, c, d in ev:
        if k in "Gg" and span0 <= t < span1:
            gq[a].append((k, c & 0xFFFF, c >> 16, d))
    for q, gs in sorted(gq.items(), key=lambda x: -len(x[1])):
        ns = [g[3] for g in gs if g[0] == "G"]
        print(f"  {qname(q)}: {len(ns) / nfr:.1f} jobs, ns {quantile(ns, .5):.0f} / {quantile(ns, .99):.0f}, passes "
              f"{sum(g[1] for g in gs) / len(gs):.2f}, failed {sum(g[2] for g in gs) / nfr:.2f}, empty "
              f"{sum(1 for g in gs if g[0] == 'g') / nfr:.1f}")

    # ---- the longest w0 waits in detail
    for a, q, t0, t1 in sorted(w0w, key=lambda w: w[2] - w[3])[:show]:
        print(f"wait {t0:.0f}..{t1:.0f} ({t1 - t0:.0f} us):")
        for j in jobs:
            if j["e"] and j["g"] < t1 and (j["seen"] or j["e"]) > t0:
                body = f"body {j['body'][0] - t0:+.0f}..{j['body'][1] - t0:+.0f}" if j["body"] else "(other binary)"
                print(f"  job {j['idx']:3x} spu{j['spu']} grab {j['g'] - t0:+.0f} E {j['e'] - t0:+.0f} {body} seen "
                      f"{(j['seen'] - t0) if j['seen'] else float('nan'):+.0f}")
        for w in workers:
            seg = [(max(r0, t0) - t0, min(r1, t1) - t0, wid) for r0, r1, wid in runs[w] if r0 < t1 and r1 > t0]
            print(f"  spu{w}: " + " ".join(f"w{wid}[{s0:.0f}..{s1:.0f}]" for s0, s1, wid in seg))


if __name__ == "__main__":
    main()
