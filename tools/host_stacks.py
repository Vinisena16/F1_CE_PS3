"""Inclusive and exclusive host time per function from host_profile_stacks.txt (F1CE_HOST_PROFILE=<s>
F1CE_HOST_PROFILE_STACKS=1, with F1CE_HOST_PROFILE_MAIN=1 for the main PPU thread only), resolved through the linker map
of the same exe. Samples outside the executable (waits, yields) are counted under "[outside]" for the top frame.
usage: python -I tools/host_stacks.py <host_profile_stacks.txt> <f1ce.map> [--top N] [--callees <symbol substring>]
                                     [--cpu] [--tree <symbol substring> [--min <percent>]]
  --callees: what the samples inside that function (inclusive) spend their time in, one level down
  --cpu: only samples that are not waiting (top frame inside the executable, no wait function on the stack)
  --tree: call tree below the outermost frame matching the substring, guest functions and runtime calls >= --min %
"""
import bisect
import collections
import re
import sys

WAITS = ("line_wait_block", "flag_wait", "rsx_ref_wait", "ppu_spin", "sleep_usec", "wait_jobs", "sleep_until_precise",
         "idle_wait")


def load_map(path):
    syms = []
    for line in open(path, encoding="utf-8", errors="replace"):
        m = re.match(r"([0-9a-f]{8,16})\s+([0-9a-f]+)\s+(\d+)\s+(.*)$", line)
        if not m:
            continue
        name = m[4].strip()
        if not name or name[0] in ".<" or name.startswith("C:") or ":(" in name:
            continue
        syms.append((int(m[1], 16), re.sub(r"\(.*$", "", name)))
    syms.sort()
    return [a for a, _ in syms], [n for _, n in syms]


def main():
    stacks_path, map_path = sys.argv[1], sys.argv[2]
    top = int(sys.argv[sys.argv.index("--top") + 1]) if "--top" in sys.argv else 40
    callees_of = sys.argv[sys.argv.index("--callees") + 1] if "--callees" in sys.argv else None
    cpu_only = "--cpu" in sys.argv
    tree_root = sys.argv[sys.argv.index("--tree") + 1] if "--tree" in sys.argv else None
    tree_min = float(sys.argv[sys.argv.index("--min") + 1]) if "--min" in sys.argv else 1.0
    tree = {}
    addrs, names = load_map(map_path)

    def sym(rva):
        if rva == 0:
            return "[outside]"
        i = bisect.bisect_right(addrs, rva) - 1
        return names[i] if i >= 0 else "?"

    excl, incl, below = collections.Counter(), collections.Counter(), collections.Counter()
    n = 0
    for line in open(stacks_path):
        frames = [int(x, 16) for x in line.split()]
        if not frames:
            continue
        n += 1
        fs = [sym(a) for a in frames]
        if cpu_only and (fs[0] == "[outside]" or any(w in f for f in fs for w in WAITS)):
            continue
        excl[fs[0]] += 1
        for f in set(f for f in fs if f != "[outside]"):
            incl[f] += 1
        if callees_of:   # the frame just below the outermost occurrence of the function
            for i in range(len(fs) - 1, -1, -1):
                if callees_of in fs[i]:
                    below[fs[i - 1] if i > 0 else "(self)"] += 1
                    break
        if tree_root:   # path from the root down (outermost first), repeated frames of one function merged
            for i in range(len(fs) - 1, -1, -1):
                if tree_root in fs[i]:
                    node = tree
                    last = None
                    for f in reversed(fs[:i + 1]):
                        if f == last:
                            continue
                        last = f
                        e = node.setdefault(f, [0, {}])
                        e[0] += 1
                        node = e[1]
                    break
    n = sum(excl.values())
    print(f"{n} samples" + (" (not waiting)" if cpu_only else ""))
    print("exclusive (top frame):")
    for f, c in excl.most_common(top):
        print(f"  {100 * c / n:5.1f}%  {f}")
    print("inclusive (anywhere on the stack):")
    for f, c in incl.most_common(top):
        print(f"  {100 * c / n:5.1f}%  {f}")
    if callees_of:
        tot = sum(below.values())
        print(f"inside {callees_of} ({100 * tot / n:.1f}% of samples), by the function one level down:")
        for f, c in below.most_common(top):
            print(f"  {100 * c / n:5.1f}%  {f}")

    if tree_root:
        print(f"call tree below {tree_root} (% of the samples above, >= {tree_min}%):")

        def walk(node, depth):
            for f, (c, kids) in sorted(node.items(), key=lambda x: -x[1][0]):
                if 100 * c / n < tree_min:
                    continue
                self_c = c - sum(k[0] for k in kids.values())
                print(f"  {'  ' * depth}{100 * c / n:5.1f}%  {f}" + (f"  (self {100 * self_c / n:.1f}%)" if self_c else ""))
                walk(kids, depth + 1)
        walk(tree, 0)


if __name__ == "__main__":
    main()
