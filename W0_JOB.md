# Workload w0's job: the render-list builder (2026-12-06, branch perf-frame-chain)

Why: at 60 fps on 4 logical CPUs (`F1CE_CPUS=4`, the Steam Deck proxy) the game uses 3.4 of 4 cores and no thread is
near a full core, so total CPU work is the limit. The biggest SPU workload by instructions is w0: ~400 M SPU
instructions per second at the race (w8 ~210 M, w6 ~170 M, w7 ~145 M; geometry jobs run natively). Its generated code
(`generated/spu_geom/w0_native.cpp`, `w0fn_04030` and friends) is ~6.6% of the SPU workers' host samples, ~0.33 cores.

## What it is

Blob guest `0x10094700`, `0xA040` bytes at LS `0x4000` (see `tools/spu_native_fn.py` W0 and GEOMETRY_JOB.md). The
`F1CE_W0_TRACE=<runs>` trace (below) shows a scene / render-list builder, not a plain list writer. Per job (one run of
the workload takes several, ~380k SPU instructions each):
- parameter GETs at the start: 0x1000 (0x4790, object list), 0x800 (0x4ba8 / 0x9eb0, draw records: type, offset,
  address, flags), 0x400 (0x4e78 / 0x7864 / 0x7e44 / 0xd104, object records), 0x60 (0x4f04, a 3x4 float matrix),
  0x30 (0x4f98, the frame list addresses: 0x10414E20 / 0x10414F80 ring / 0x10414E80 in-order line ...);
- per object: 0x40 GETs of 4x4 float matrices (0x8974) and 0xF0 (0x8c18);
- fragment programs: GET of the program's microcode (0x5d04, 0x230-0x720 bytes, words like `fe060100 c8011c9d`),
  constants patched in, PUT back (0x5c68, same size);
- 0x800 PUTs of geometry job parameter blocks (0x98fc / 0xd38c: transposed matrices, then DMA lists such as
  `00000100 10978400 00000030 10978470`);
- ~240 16-byte GETs (0x5ac8, 0x5ed0, 0x6050, 0x61d0, 0x6350): misses of a software cache.

## The software cache

4-way set-associative, 16-byte lines of main memory. Set = (ea >> 3) & 511 on the 16-byte-aligned address (so even
sets only); per set 5 words at LS 0x8000 + r80 + set * 20: four tags (ea & ~15) and a round-robin way counter at +0x10.
Data at r80 + (set * 5 + way) * 16 (`a r4,r11,r4; shli r4,r4,4`). A miss takes the next way (counter + 1 & 3), writes the
tag, GETs the 16 bytes with the tag in r80 + 0xA808 (the tag word), waits; 0xA804 counts misses. Hit rate in the race:
>99.8% (type 2: 3.4k misses in 2.4M reads).

## The command loop (0x524c - 0x6750): fragment-program constant patching

51% of w0's instructions (plus ~10% in the hit continuations at 0x7b04 / 0x9ed4 / 0xa444 / 0xa48c and 4.7% in the
type 3 / 4 / 5 handlers at 0x7088 - 0x7600). Commands are 32-byte records at r88 (fetched in chunks; r86 / r87 window,
r92 = index, count at word 1 of the quadword at 1520(r1)); the switch at 0x5298 jumps on (word at the record's +r4) - 1
through the offset table at 0x52A0. Counts in a race (6288 job runs, `F1CE_WKL_PC_HIST=0 F1CE_SPU_NOBLOCK=1
F1CE_W0_NATIVE=0`), ~1080 commands per run, ~320 SPU instructions per command:

| type | handler | count | what (so far) |
|---|---|---|---|
| 0 | 0x5940 | 564k | |
| 1 | 0x5bbc | 227k | |
| 2 | 0x5db8 | 2.51M | 4 words from ea (+12) through the cache, each `roti 16` (RSX constant halfword order), stored at offset (+8) of the 4 KB buffer at 0xA180 + (ls[0x10180] << 12); waits for tag r93 first |
| 3 | 0x7494 | 105k | |
| 4 | 0x7088 | 868k | |
| 5 | 0x72d4 | 893k | |
| 6 | 0x52c8 | 868k | GET of a 128-byte line (+8), tests a bit; if clear the command is skipped |
| 7 | 0x64d8 | 758k | |
| 8 | 0x6750 | 0 | |
| 9 | 0x6994 | 6288 | once per run (end) |

## Native commands (`runtime/w0_cmd.cpp`, `F1CE_W0_CMD=0` turns them off)

Entered through `native_at` of the W0 image (tools/spu_native_fn.py): the generated code calls the helper at the
handler's head and continues at the pc it returns. Each helper decides before any side effect; declined = the SPU code.
- type 2 (0x5DB8 -> 0x63E8): the four cached reads into 928(r1), r15 / r16 as the SPU sets them (full quadwords).
- type 0 (0x5940 -> 0x5B64): the cached word copy into 0xC1E0 + r126, loop registers as the SPU leaves them (r7 = the
  last `cwd`, r9 / r15 / r16 / r24 per slot, the loop constants); the two special sources declined (~40% of type 0,
  ~12 SPU instructions before 0xB280 anyway).
- A cache miss with an event pending is declined (the SPU code turns interrupts on after the GET and would take it).

Check `F1CE_W0_CHECK=<n>`: every n-th call, native + interpreter up to a stop pc against the interpreter alone, both
with dry DMA (pure interpreter `spu_interpret_until`: the dispatcher's native entries do not stop at a pc), registers /
LS / MFC compared; registers proven dead at the stop by `tools/spu_live.py` are left out (type 0: r2 r3 r4 r5 r8 r10
r11 r21). Pitfalls: a declined call must not run the reference (its SPU path may never reach the stop and ran on into
the job manager); a stop after a call to 0xB280 is fine now. Race: 958k checks, 0 differences (one earlier difference
was a miss whose source the game rewrote between the two runs).

Speed (carbench, 60 fps, 4 CPUs, 3 alternating pairs `F1CE_W0_CMD=0` / 1): 41.6 / 41.4 / 41.5 -> 43.0 / 42.7 / 43.2 fps
(+3.4%), SPU workers -0.05 cores.
With the renderer's direct index lists (29a0cb7, `F1CE_IDX_DIRECT`): heavy rain, Silverstone, 60 fps, 4 CPUs, both off /
both on: 32.0 / 32.1 / 32.4 -> 34.7 / 34.8 / 34.7 fps (+7.9%), frames unchanged.

## Tools

- `python -I tools/spu_live.py <pc> <regs>`: whether a path from pc reads the registers before writing them.

- `F1CE_W0_TRACE=<runs>` (`F1CE_W0_TRACE_AFTER=<s>`, default 50): every MFC command of that many w0 runs with the bytes
  moved (GET: guest source, PUT: local store; list elements too) -> w0_trace.txt (hle_spurs.cpp).
- `F1CE_WKL_PC_HIST=0 F1CE_SPU_NOBLOCK=1 F1CE_W0_NATIVE=0`: per-word instruction counts -> wkl_hist.txt.

## Plan

1. Native command loop (types 0-7, 9) entered at 0x524c, cache kept exact in LS (later code reads it), checked like
   op0: native and SPU code from the same LS with dry DMA, LS + MFC commands compared.
2. Then the rest of the builder if the first step pays.
