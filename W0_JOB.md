# Workload w0's job: the render-list builder (2026-12-06, branch perf-frame-chain; native loop 2026-12-07, w0-native)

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

## The command list

The job patches a command list the PPU built (RSX methods with slots): positions are word indices into it, and a
window of it sits in the local store, fetched ahead and put back behind. Context at r1 + 0x970 (one quadword each, the
SPU code reads word 0): +0 first word in the window, +16 the window's end, +32 end of the next window (being fetched),
+48 put back up to, +64 end of the list, +80 / +96 the last get / put address, +112 window size, +128 window buffer,
+144 / +160 get / put base address, +176 / +192 / +208 three buffers in turn (current, next, being put), +224 / +240 put /
get tag. A position past the window's end moves it on (0xAA18, inline at 0x9C84 / 0xA09C / 0x9288 / 0x9404 and in 0xB280
at 0xB3C8; all the same): old window put back once all of its words are, the next one fetched. 0xB280(ctx, src, pos, n)
copies n words from the local store into the list (its frame stores the back chain at r1 - 48).

## The record streams (types 4 / 5 and 0xCA08)

- in (r1 + 0x710; cursor = word 0 of r1 + 0x700): byte positions in a stream of object records, two buffers in turn,
  fetched ahead. +0 first position in the buffer, +16 its end, +32 end of what is fetched, +48 end of the stream, +64
  window size, +80 buffer, +96 base (address of position 0), +128 toggle, +144 tag, +160 the two buffers. Advance
  0xD020 (copies 0xD178, 0x7788, 0x7D60, 0x8698). Type 4 starts the stream over at its record's position when that is
  outside what the stream holds or fetches (0x7110).
- out2 (r1 + 0x8A0; cursor = word 0 of r1 + 0x890): object data out (matrices, bone matrices, patched object data):
  +0 first, +16 end, +32 put back up to, +48 end, +64 last put address, +80 window size, +96 buffer, +112 mode (only 0 is
  ever seen; the native code leaves any other mode to the SPU code), +128 base address, +160 toggle, +176 tag, +192 the
  two buffers. Advance 0xD2D0 (0x9848, 0x8E48).
- the geometry jobs' list (r1 + 0x7C0): 8-byte elements by index, laid out like out2 with sizes in elements; +112 is the
  address of 8 bytes each new buffer is filled with (0: not filled). Advance 0xDB80.

## The command loop (0x524C)

Commands are 32-byte records at r88 (64 at a time; [r87, r86) in the buffer, r84 the next to get, r85 the count, r89
their address, tag r90, buffers at r1 + 1776 + 4 * r91; refill at 0x9E04), r92 = index, count at word 1 of r1 + 1520;
the switch at 0x5298 jumps on (word 0 of the record) - 1 through the table at 0x52A0; larger values are skipped. Counts in
a race (6288 job runs), ~1080 commands per run:

| type | handler | count | what |
|---|---|---|---|
| 0 | 0x5940 | 564k | rec[+12] quadwords from main memory (rec[+8]) through the cache via 0xC1E0 + r126 into the list at word rec[+4] / 4 (0xB280); sources equal to words 2 / 3 of r1 + 1568 are local copies (r1 + 0x5A0, 16 words / r1 + 0x5E0, 4 words) |
| 1 | 0x5bbc | 227k | a fragment program: the one fetched last (patched by type 2 since) put back to its place in the output (r97 aligned to 64, tables at 0xA160 / 0xA170 + r126), the toggle at 0x10180 flips, the next program (rec[+8], rec[+12] bytes) fetched to 0xA180 + r126 + 4 KB * toggle, its RSX offset (r1 + 1536 words 1, 2: offset and address of the output) OR 1 into the list at word r82 = rec[+4] / 4 + 1 |
| 2 | 0x5db8 | 2.51M | a fragment-program constant: 4 words from rec[+12] through the cache (or the copy at r1 + 1504), each `roti 16`, at byte rec[+8] of the program fetched last (after its get, tag r93); 0x101A0 notes a patch |
| 3 | 0x7494 | 105k | texture unit rec[+8] gets texture rec[+12]: 15 words (SET_TEXTURE_OFFSET.. with 8 words of the descriptor, CONTROL3, TEX_COORD_CONTROL, 0x1D00 of the unit) via r1 + 0x440 into the list. Descriptors cached in 32 entries at r95 (80% misses: the key's line names the texture record; an entry for that record takes the key, else the least used entry gets a new descriptor through two or three more lines and 256 bytes to r101) |
| 4 | 0x7088 | 868k | (r83 set) an object's transform: 80 + 32 bytes of records from the in stream, the matrix (word 3 of r1 + 1376) and rec[+12] bone matrices transposed into out2 |
| 5 | 0x72d4 | 893k | (r83 set) an object: 0x44 bytes of record to r1 + 0x500, then 0xCA08: its data and command words from the in stream, data patched (0xC838, 0xC598, 0xC790, 0xC8F0), an element of the geometry jobs' list, data to out2, command words into the list |
| 6 | 0x52c8 | 868k | the 128-byte line of rec[+8] to r102; its word at rec[+8] AND rec[+12]: when set the draw at rec[+4] is disabled (list words +2, +3 = 0x00041E98, 0) and r83 = 0, else r83 = 1 |
| 7 | 0x64d8 | 758k | (r83 set) the box record (32 bytes) against the six planes at 0xE100: outside, the draw is disabled as by type 6 |
| 8 | 0x6750 | 0 | |
| 9 | 0x6994 | 6288 | once per run (end) |

## Native code

- `runtime/w0_cmd.cpp` (`F1CE_W0_CMD=0` off): types 0 / 2 at their handlers' heads (the first step; they now run only for
  commands the loop leaves to the SPU code), and the checker.
- `runtime/w0_loop.cpp` (`F1CE_W0_LOOP=0` off): the whole command loop from its head 0x524C (native_at of the W0 image):
  refill and types 0 - 7 natively, type 9 (and anything with an event pending) left to the SPU code at the loop head;
  type 5's builder 0xCA08 is native except its four leaf functions, which run as generated code through
  `spu_native_call_w0` (tools/spu_native_fn.py now exports it for w0). Also the job's two clearing loops in bulk (the
  .bss at 0x4120, 24 KB per job; the cache's tags at 0x5158), the last iteration left to the SPU code.
  Debug switches: `F1CE_W0_TEX=0` (type 3), `F1CE_W0_OBJ=0` (types 4 / 5), `F1CE_W0_BUILD=0` (0xCA08 as generated code).
- Exactness: at the loop head only r80, r82 - r102, r104 - r106, r126 and the callee-saved registers are live (r0 is
  not: `tools/spu_live.py` treated the unused rb field of one-source instructions such as `frest` as a read, fixed).
  Those, the local store (every word of each quadword stored, the frames of the functions the SPU code would call:
  saved registers, back chains) and the MFC commands with their channel values are kept as the SPU code leaves them.
  Quadwords are handled in the register file's layout with lane-wise helpers (`V`), the SPU's float arithmetic for the
  culling as spu_ops.h does it.
- Check `F1CE_W0_CHECK=<n>`: every n-th loop step (refill or one command) runs natively and in the pure interpreter
  from the same state, both with dry DMA, back to the loop head (`spu_interpret_after`: at least one instruction) or to
  its end; registers (but the dead ones), local store, MFC commands, tag mask and interrupt state compared. Results
  (all 0 differences): race 1,311,530 steps; heavy rain 1,858,787; Monaco in 30 fps mode 1,618,241.

Speed (carbench: Silverstone, AI drive, 60 fps mode, `F1CE_CPUS=4`, 3 alternating pairs against `F1CE_W0_LOOP=0`):

| step | native | SPU code | |
|---|---|---|---|
| loop, types 0 1 2 6 7 | 44.2 / 44.5 / 45.0 | 43.4 / 43.6 / 43.3 | +2.6%, SPU workers -0.08 cores |
| + types 3 4 5 (builder as generated code), clearing loops | 44.9 / 44.1 / 45.2 | 42.8 / 44.2 / 42.9 | +3.3% |
| + native builder | 45.6 / 46.9 / 46.4 | 42.6 / 44.1 / 43.3 | +6.8%, -0.19 cores |

Host profile (SPU workers, 4 CPUs): w0's own code ~6% of the samples before, ~2% after (w0_step 0.8%, the cache 0.6%,
streams 0.3%, the leaf functions 0.3%, generated code 0.2%). Most of what is left is local-store memory latency
(cache tags and data, cold after other jobs ran on the worker) and the runtime's DMA (`SPUThread::dma` / `write_ls`:
the loop issues ~700k GETs per second, ~325 bytes each; the audio jobs ~30k 8 KB GETs). The main thread still waits
on w0 alone in ~30% of its job waits: a third of w0's worker time is now the job manager (job grab / end atomics).

## What is left

- Job start (0x4030 - 0x524C without the clearing loops), type 9 and the job's end (0x5468 - 0x5940): generated code,
  ~0.2% of the samples.
- The four leaf functions of 0xCA08 (generated code, ~0.3%).
- Smaller: the cache's tag probe as one vector compare, its hit counter once per command.

## Tools

- `python -I tools/spu_live.py <pc> <regs>`: whether a path from pc reads the registers before writing them (all of
  r2 - r127 from the loop head take ~7 minutes; a few registers are instant).

- `F1CE_W0_TRACE=<runs>` (`F1CE_W0_TRACE_AFTER=<s>`, default 50): every MFC command of that many w0 runs with the bytes
  moved (GET: guest source, PUT: local store; list elements too) -> w0_trace.txt (hle_spurs.cpp).
- `F1CE_WKL_PC_HIST=0 F1CE_SPU_NOBLOCK=1 F1CE_W0_NATIVE=0`: per-word instruction counts -> wkl_hist.txt.
- `F1CE_W0_TIMELINE=<s>` (`F1CE_W0_TIMELINE_LEN=<s>`, default 4): from <s> seconds after the first 3D frame, a TSC
  timeline of the PPU's job manager waits, sleeps and flips, pushes, grabs, buffer walks, job ends, command loop runs
  (wall and CPU time), the queue line and every worker's workload runs -> w0_timeline.txt (hle_joblist.cpp);
  `python -I tools/w0_timeline.py w0_timeline.txt [--waits N]` reports main's frame split, the w0 jobs, the workers
  while main waits and the grabs. ~400k-1.2M events in 4 s, ~1% fps while it records.

## Is w0 the frame's limit? (2026-12-09, timeline at 4 CPUs, 60 fps mode, San Marino AI race)

- Per job the job manager takes the next job (G, its buffers start loading) before this one's body runs: per SPU
  S(n) E(n) G(n+1) B... body(n) ... S(n+1). Builder bodies (the native loop) 4.1-4.4 ms per frame, ~32 jobs, one of
  ~10300 commands (~1.1 ms); ~30 us of job manager between bodies (nine buffer walks that wait ~10 us for the previous
  slot's release, the grab). The other job binary's ~55 jobs per frame take ~5 us each.
- The game keeps w0's ready count at 1, so scheduler rule 1 lets one SPU in; others join only by rule 2 (busy > 1 ms).
  Main waits on w0 2.4-2.7 ms per frame; in ~90% of that, jobs no SPU has taken sit in the queue behind the one SPU.
  (The queue line's high halfword is the highest head reached, not the end of the queue: count job entries from the
  head, or pushes - grabs.)
- 8% of body time is the worker preempted (1.5-4.3 ms bodies with 0.1-1.1 ms of CPU): 5 workers, main and the renderer
  threads on 4 CPUs.
- Tried, 4 alternating rounds each (carbench 48.55 fps): one more SPU per two waiting jobs (scheduler demand + others
  yielding to it) 48.05; + w0 worker raised to above normal while in w0 (preemption 8% -> 1%) 47.30; rule 2 after 0 /
  200 us instead of 1 ms: no change. Main's w0 wait fell to ~1.9 ms per frame, but its wait for the renderer (libgcm's
  reference wait, 0x4EF074) grew by as much (1.6 -> 2.7 ms per frame), and the extra SPUs polled the empty queue
  (w0's ready count stays 1, so they stay in): 3.1 s of GETLLAR yields in 4 s. Removed again.
- So at 4 CPUs main's waits move between w0 and the renderer: shortening one only pays if the CPUs it frees are not
  taken from the renderer. Main itself: ~half of its time in its own code, ~20-24% job manager waits, 14-22% the
  renderer wait, 5-8% SPURS task flags (F1CE_PROFILE=1).
