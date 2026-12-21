# Performance handoff (2026-12-20): frame pacing, 60 fps on weaker machines

For the next Claude Code session (Opus 5.5 medium), which writes and tests the code. A review session (Opus 5.5, same day)
read the runtime, the renderers and the recompiler with Graphify, ran 20 hidden benchmark runs on the user's PC, and
wrote this plan. Nothing in the game code was changed. Read this file first, then the memory notes it links.

**The user's complaint:** the game does not hold 60 fps on the Steam Deck or older PCs the way PS3-era games on Steam
do, and frame pacing is poor, worst at the race start: the 99th-percentile frame rate drops below 50 fps even on the
user's PC (Ryzen 5 5600G 6c/12t, RX 6600) at normal settings.

**What the review found, in one paragraph:** on the user's PC the p99 dips are not a throughput problem. Adding CPUs
changes nothing (12 vs 8 CPUs: identical). The PPU main thread blocks at `cellGcmSetFlip` waiting for occlusion
reports (`wait_reports`), for up to 8.6 s per 10 s at the race start and 0.4-4 s per 10 s later. Those waits are long
because the Vulkan renderer submits a frame's GPU work once, at the flip, after `vkAcquireNextImageKHR`, and that
single submission waits on the swapchain image at `VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT`. Every draw of the frame
waits for the presentation engine, the queries finish late, and the PPU, the render thread and the GPU serialize.
Turning vsync off (acquire never blocks) or the report waits off each brings p99 from ~21 ms to ~18 ms and the 1% low
from ~48 to ~55 fps. The rest of the plan reduces the CPU and GPU cost per frame for weaker machines: the PPU
recompiler still writes back and reloads ~46 guest registers around every guest call, the Vulkan renderer keeps every
image in `VK_IMAGE_LAYOUT_GENERAL` (which costs compression on AMD: on this PC the main pass is slower with MSAA off
than with 4x MSAA), and a few threads poll.

## Standing rules (from the user, see MEMORY.md)

- Correctness and gameplay checks in the original 30 fps mode (`F1CE_60FPS` unset). Performance benchmarks may run in
  60 fps mode. Every perf change also gets a heavy-rain run (`F1CE_QR_WEATHER=heavyrain`).
- Never change the shadow update rate; only the cost per shadow pass ([[f1ce-shadow-frequency]]).
- Test runs are hidden and muted (`F1CE_HIDDEN=1`, `SDL_AUDIO_DRIVER=dummy`; the scripts do it). Window captures only,
  never full-screen screenshots. Do not ask the user to drive test sessions: make scenes reachable by script.
- Compare in alternating pairs (A B A B A B); single runs vary a lot (four identical baselines below: p99 19.3-21.7 ms).
- Build in `build-win` only (`cmake --build build-win --target f1ce`). Recompiler changes: `python tools/recomp.py`
  (and `python tools/recomp.py online` for f1ce_online). The compat (`build-compat`) and Linux builds must be rebuilt
  after recompiler or `ppu_runtime.h` changes; PGO profiles go stale.
- Commit or push only when the user asks. Send a Telegram status (skill telegram-saved-messages) before ending a long
  turn. Clean up your own `dbg/` run folders once their numbers are recorded; never delete `dbg/menu/ps3_data`.
- Navigation: the Graphify graph of the repo is in `graphify-out/` (repo root; CLI in
  `C:\Users\user\AppData\Roaming\uv\tools\graphifyy\Scripts\graphify.exe`). `graphify outline <file>`,
  `graphify callers <name>` or `<file>:<name>`, `graphify query "<question>"`. Example: `graphify callers
  recomp/runtime/rsx_vk.cpp:submit` shows that only `flip()`, `progress_bar()`, the debug readback and `wait_serial()`
  ever submit.

## Tools added for this work (test harness only)

- `tools/perf_bench.sh <name> [VAR=value ...]`: the user's everyday settings (Vulkan 1920x1080, default 4x MSAA, 60 fps
  mode, 2007 season pack, San Marino Quick Race started from boot, AI driving), hidden and muted, 70 s after the race
  scene. Run folder `dbg/perf_<name>/`, shader cache copy `dbg/perf_cache`. Extra variables go to the game:
  `F1CE_CPUS=4` (older-PC proxy), `F1CE_QR_WEATHER=heavyrain`, `QUIT=<s>`, `EXE=<exe>` (for A/B keep the base exe as a
  copy, e.g. `build-base/f1ce.exe`).
- `python -I tools/perf_summary.py <name> ...`: race windows only. fps, p99 / 1% low (average and worst window),
  frames over 40 ms, GPU busy / longest submission / main pass / "between passes", cores per thread, renderer
  semaphore waits and draw-call time, then the report waits (`zpass:` lines) and the frames over 45 ms.
- `python -I tools/callsync_stats.py`: static count of the context syncs around guest calls in `generated/` (baseline
  in the file header). Use it before and after recompiler changes.

## Baseline (2026-12-20, main eaafcdd, 5600G + RX 6600, Vulkan 1080p 4x MSAA, 60 fps mode, San Marino)

| run | fps | p99 ms (worst window) | 1% low (min window) | report waits per 10 s | notes |
|---|---|---|---|---|---|
| base x4 | 59.8-59.9 | 19.3-21.7 (24.7-28.7) | 47-52.5 (35-40) | 0.4-8.6 s, single waits up to 35 ms | GPU 11.8 ms, longest submission ~18.5 ms |
| 8 CPUs | 59.8 | 20.5 (27.7) | 49.7 (36.1) | 0.4-2.4 s | same as 12 CPUs: not CPU-bound |
| **vsync off** | 59.8 | **18.1 (20.3)** | **55.3 (49.2)** | **0.2-0.5 s** | acquire never blocks |
| **report waits off** (`F1CE_ZPASS_PRECISE=0`) | 59.9 | **17.8 (18.8)** | **56.2 (53.3)** | none | late report values: not a fix, an upper bound |
| 4 CPUs (x2) | 42.4-48.3 | 39.2-45.5 (43.9-61) | 22.8-25.6 | 0.2-8.1 s | CPU-bound, 3.2 of 4 cores, 19-47 frames > 40 ms per run |
| 4 CPUs, 4 SPU workers | 48.0 | 38.5 | 26.0 | 0.3-1.7 s | no change |
| cube faces split (`F1CE_CUBE_HZ=half`) | 59.9 | 21.8 (29.8) | 47.7 | 0.4-4.1 s | no pacing gain |
| MSAA off | 59.9 | 19.9 | 51.2 | 0.1-2.4 s | GPU 11.3 ms: resolves -1.4 ms, but the main pass +0.5-0.9 ms |
| MSAA 2x | 59.8 | 19.6 | 51.7 | 0.2-2.1 s | GPU 11.7 ms |
| heavy rain | 59.2 (min 57.3) | 23.8 (28.8) | 43.1 (34.7) | 0.6-1.6 s | renderer 0.77 cores, process 5.0 cores |
| heavy rain, vsync off | 59.8 | 18.5 (21.4) | 54.3 (46.6) | 0.1-0.4 s | |

Per frame at the user's settings (dry): renderer thread ~9 ms (draw calls 6.6-7.4 ms), parse thread ~3 ms, PPU main
~6 ms (about half of its time it waits in the game's own limiter at 60 fps), SPU workers 1.9-2.0 cores in total,
`usbd` 0.13-0.19 cores (!). GPU: MSAA main pass 6.7-7.1 ms in ~10 render passes, "between passes" 1.7 ms over ~41 pass
breaks, post targets 02190000 / 02550000 ~1.7 ms. Race-start physics hitch: one frame of 78-87 ms (the 93-117 ms frames
~10 s earlier are the scene load). The parse thread's 0.18 cores include its idle spin.

## Work plan, in order

Each item: why (evidence), where, what to do, how to verify, expected gain, risks. Do W1 first and measure: it is the
user's actual complaint and the evidence is strongest. W5-W7 are the largest CPU items for older PCs and the Deck;
W8-W9 the largest GPU items for the Deck.

### W1. Vulkan: the frame's GPU work must not wait for the swapchain image (highest priority)

**Why.** `flip()` (`runtime/rsx_vk.cpp:3312`) calls `acquire()` (`:2545`, `vkAcquireNextImageKHR`, FIFO present mode)
before the frame's only submission, and `submit(sem, g_swap_done[index])` (`:2391`) waits on the acquire semaphore with
`stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT` (`:2407-2409`). So the shadow maps, the scene and the post chain of
frame F all wait until the presentation engine releases an image (with FIFO, at a vblank), then take 12-19 ms; the
render thread may also block inside `vkAcquireNextImageKHR` before the frame is submitted at all. The PPU at
the end of frame F waits for frame F-2's occlusion reports (`wait_reports`, `runtime/hle_gcm.cpp:1450`); meanwhile
`draw()` calls `zpass_service()` (`rsx_vk.cpp:1910`, `:2293`), which blocks the render thread in `wait_serial()` too.
Vsync off removes the blocking acquire and cuts the report waits 5-10x (table above).

**What.**
1. In `flip()`: resolve, end the pass, write back main-memory surfaces as now, then submit the frame's `ucb` + `cb`
   with **no wait semaphore** (timeline signal only).
2. Then `acquire()`. Record `present_pass` / `present_blit` / `overlay_pass` (`:2630`, `:2710`, `:2734`; they record
   into `g_cb` today, including the overlay's staging copy) into a separate small command buffer (e.g. a third buffer
   `pcb` per `Slot`, allocated from the slot's pool). Submit it waiting on the acquire semaphore at
   `COLOR_ATTACHMENT_OUTPUT | BLIT | CLEAR` (`present_blit` clears and blits, `present_pass` renders) and signalling
   `g_swap_done[index]`, then `present()`. Give it its own timeline value (two serials per frame) so `later()` /
   `flip_serial` keep working; check every user of `g_serial` / `s.serial` (`flip_serial`, `heaps_end_frame`,
   `ring_take`, `begin_slot`, zpass `Pending.serial`).
3. Start each slot's draw command buffer with one barrier against the previous submission's present pass (submission
   order alone is not a memory dependency: the next frame's writes to the shown surface must not race the previous
   frame's present read).
4. Keep `progress_bar()` (loading screen, `:2589`), swapchain recreation (resize, F11, the in-game vsync change
   `CHANGED_VSYNC`) and the present-wait thread (`start_present_waiter`, phase lock of the emulated vblank) working.

**Verify.** `perf_bench` base vs new, 3 alternating pairs, dry and heavy rain: report waits should fall to the vsync-off
level (0.2-0.5 s per 10 s), p99 to ~18 ms, 1% low to ~55. Visual: presentation at 1.5x (present_pass path) and at 1x
(blit path), FXAA, save-data overlay dialog, resize and full-screen toggle, the vsync switch in Display Settings.
30 fps mode scenario run. On the Deck (user, `tools/deck_bench.sh`) the `pacing display:` line must stay as flat.

**Expected.** Most of the vsync-off gain with vsync on: p99 21 -> ~18 ms and 1% low 48 -> ~55 at the user's settings;
larger on slower GPUs and on the 4-CPU proxy (8.1 s of report waits per 10 s in its race-start window).

**Risks.** Low-medium: semaphore and serial bookkeeping, swapchain recreation, the overlay upload.

**Done 2026-12-20 (uncommitted, `flip()` only).** The scene is submitted with `submit()` (no wait); the present work is
recorded into the next slot (which `submit()` opens anyway) and submitted with the acquire wait, so two serials per frame
come for free and every serial user stays as it was; a `memory_barrier` ends the present recording (step 3). `SLOTS`
unchanged (present slots hold no queries). A/B against `build-base/f1ce_eaafcdd.exe`, 3 dry + 2 rain pairs:
dry p99 19.1/19.9/21.2 -> 17.6/21.0/17.8 ms, 1% low 52.8/51.5/49.1 -> 56.7/50.8/56.3, worst windows 23-34 -> 18.3 (2 of
3); rain p99 21.7/19.6 -> 18.3/17.9, 1% low 47.7/52.3 -> 54.9/56.0. Report waits after the start window mostly 0.15-0.4 s
per 10 s, but single windows still reach 1.3-3.3 s (W2's target). The first window (~7.9 s of waits) is unchanged in all
runs. 30 fps + scale 1 (blit path) + save UI + `F1CE_HEAP_CHECK=1`: 30.0 fps, 0 hazards. Not checked: visuals in a
visible window, resize / F11, the in-game vsync switch, the Deck.

### W2. Vulkan: submit during the frame, at pass boundaries (after W1, measure first)

**Why.** Even without the acquire wait the GPU receives a frame only at the flip: the occlusion queries recorded early
in the frame finish after the whole frame, the GPU idles while the frame is recorded, and on weak CPUs (renderer draw
calls 9.5-12 ms at 4 CPUs) the GPU starts late. The only mid-frame submission today is the forced one in
`wait_serial()` when the PPU already waits.

**What.** In `end_pass()` (`:516`, never inside a pass, so no extra pass breaks): submit and `begin_slot()` when either
a report (GET_REPORT, `hle_gcm.cpp:453` -> `vk::report`) was issued since the last submission and >= ~64 draws were
recorded, or >= ~500 draws were recorded since the last submission; at most ~4 per frame. Raise `SLOTS` (`:127`) from
8 to ~24 (`begin_slot` waits for the slot's previous serial). Queries are per slot (`q_begin`/`q_end` already close at
pass ends). `heaps_end_frame()` (`:1232`) keys freed blocks by frame and the frame's last serial: still correct. The
bindless set has UPDATE_AFTER_BIND / UNUSED_WHILE_PENDING (`:3047`): descriptor writes between submissions are legal.
Make the `perf gpu` "longest submission" statistic per frame (sum of the frame's submissions) so numbers stay
comparable.

**Verify.** As W1, plus `F1CE_HEAP_CHECK=1` and `F1CE_STALE_CHECK=1` on a 150 s race (0 hazards, 0 stale), pass breaks
per frame unchanged, the 4-CPU proxy (alternating rounds).

**Expected.** Report waits near zero (the `F1CE_ZPASS_PRECISE=0` run is the bound: p99 17.8 ms, 1% low 56) with exact
reports; lower latency; better 4-CPU pacing.

**Done 2026-12-20 (uncommitted, rsx_vk.cpp).** Not in `end_pass()`: some of its callers run inside a draw's setup
(`sampled()`), and `draw()` marks ring segments and heap reads with `g_serial` before `begin_pass`. Instead
`submit_at_pass_break(target)` runs right after `bind_target()` in `draw()` / `clear()` and submits only when the pass would
end anyway (`pass_is()` false). Rules as planned (report + 64 draws, or 500 draws, at most 4); `F1CE_VK_MIDFRAME=n` caps
per frame (0 = W1 behaviour), `F1CE_VK_MIDFRAME_DRAWS` the no-report threshold. `SLOTS` 24. `perf gpu:` "longest
submission" is now per frame (`Slot::frame` = `g_rec_frame`) and the line counts "submissions at pass breaks" (4.0 every
frame in a race). A/B on one exe (`F1CE_VK_MIDFRAME=0` vs default):
- dry x3: p99 17.7-17.8 both (already at the bound after W1), GPU busy 11.7 -> 11.1 ms (main pass 6.9 -> 6.4), longest
  single report wait after the start 25-30 -> 3-8 ms; renderer draw-call time +0.25 ms (the submits, ~70 us each).
- rain x2: p99 18.9/18.2 vs 18.7/18.6 (same); windows of 1.3-1.6 s of report waits gone (all <= 0.5 s).
- 4 CPUs x4 rounds: p99 39.5 -> 38.8, 1% low 25.5 -> 25.9, frames > 40 ms 23.8 -> 21.8 per run (noise level; a 2-round
  set had shown the opposite). Lighter variant (2 a frame, reports only): 39.7 / 25.4 / 22.5, not better.
- 30 fps 150 s race with `F1CE_HEAP_CHECK=1 F1CE_STALE_CHECK=1`: 0 hazards, 0 stale, 30.0 fps.
Remaining report waits ~0.2-0.5 s per 10 s at 60 fps (dry/rain), ~1 s at 4 CPUs; the first race window (~8 s) unchanged
by W1/W2 in every run: it is the scene load + start, worth its own look before W3.

**First race window explained (2026-12-20, `F1CE_ZPASS_TRACE=1` + `tools/zpass_timeline.py <log> [s before] [s after]`).**
The ~8 s of report waits in perf_summary's first window were the boot loading screen (4-12 draws a frame, the 9 s before
"3D scene detected"): every flip waits ~15 ms while the renderer sits in the swapchain at vsync. Load time is the same with
`F1CE_ZPASS_PRECISE=0` (9.1 s vs 9.1-9.3 s), so it costs nothing; perf_summary now skips that zpass line. In the race at 6
CPUs: 0-0.3 s per 10 s; a vsync-locked stretch (renderer blocked in acquire/present, PPU ~8 ms per flip behind it) left p99
at 17.7 ms. At 4 CPUs: 30-100 ms per second, the renderer blocked in `wait_serial` for most of it (what W3 removes, ~5-10% of
the time); the race-start burst shows as one 110-135 ms frame, not as report waits.

### W3. Reports without blocking the render thread (only if waits remain after W1 + W2)

`zpass_service()` waits for the GPU on the render thread. Alternative: a small thread waits on the timeline semaphore and
writes finished reports (the report deque in `runtime/rsx.cpp:29-53` is render-thread-only today: needs a lock or a
hand-off), so the renderer keeps recording while the PPU waits.

### W4. OpenGL (still the default renderer of both Windows launchers)

`f1ce_launcher.cpp:66` and `launcher/options.cpp:338` default to OpenGL; the AppImage defaults to Vulkan on the Deck.
OpenGL has the same chain: `zpass_service` -> `zpass_resolve(true, want)` blocks in `glGetQueryObjectuiv(GL_QUERY_RESULT)`
(`rsx_gl.cpp:2923`), and `host::gl_swap()` (`:3364`) blocks in SwapBuffers with vsync. Try `glFlush()` after a
GET_REPORT when enough draws were issued since the last flush. OpenGL pacing cannot be measured hidden (a hidden GL
window blocks SwapBuffers ~29 ms, [[f1ce-gl-renderer-costs]]): ask the user before running a visible window.
**Ask the user** whether Vulkan should become the default renderer on Windows (cheaper per draw: 3.9 vs 5.0 ms per 1000
draws on the render thread; explicit submission; race start 55 vs 44 fps on 2026-11-17), with OpenGL as fallback.

### W5. PPU recompiler: ABI-aware call boundaries (largest CPU item)

**Why.** `tools/recomp.py` `localize()` (`:146-179`) keeps guest registers in C++ locals but writes every used GPR, CR
bit and vector register back to the context before every call and reads all of them again after it; function entries
load every used register, returns store every used register. `tools/callsync_stats.py`: 84,191 guest call sites,
**45.9 context loads/stores per call site** (17.1 GPR stores + 17.1 GPR loads, of which 7.0 + 7.0 are r14-r31; 5.0 + 5.0
CR bytes; 0.8 + 0.8 vectors). Example: the RSX command emission in fn 0x48B058 (shadow passes, the main thread's hottest
path, [[f1ce-ppu-locals]]) calls 0x504194 with 27 GPRs, 24 CR bytes and 7 vectors written back and reloaded around the
call (`generated/ppu_031.cpp`, the line containing `sub_00504194(c)`).

**ABI (PPC64 ELF as used by CellOS):** callee-saved r14-r31, f14-f31, v20-v31, CR fields 2-4 (`cr8`..`cr19`); r1
restored; r2 = TOC; r13 reserved. Volatile: r0, r3-r12, f0-f13, v0-v19, CR0/1/5/6/7, CTR, XER, LR. Arguments r3-r10,
f1-f13, v2-v13; results r3 (r4), f1-f4, v2.

**What** (generation flag `F1CE_RECOMP_ABI=0` = today's output):
1. After a guest call (`sub_X(c)`, `call_indirect`): reload only r3, r4, r1 (and the FP/vector result registers once
   W6 exists). Keep the locals of callee-saved registers. Do not reload other volatile registers or any CR bit: compiled
   code never reads them after a call without writing them first.
2. Before a guest call: write back r1, r2, the argument registers the function uses (r3-r10; f1-f13 / v2-v13 when
   localized), r11/r12 if used (stubs / indirect calls), LR as now. Not the callee-saved registers, not the CR.
3. At returns: store the result registers and r1 (and r2) only. Function entries may keep loading what they use.
4. Keep the full sync for everything that is not an ABI call: HOOKS and PROBES (they read arbitrary registers, e.g.
   `exposure_probe` reads r31), HLE and syscall calls (reload at least r3/r4/r1 after them; full flush before),
   `PPU_SPIN`, traps, the whole-CR helpers. Also full flush before tail jumps and fall-throughs into the next function
   (`FuncGen.jump()` emits `name(c); return;`, `generate()` the fall-through tail) and `bctr` tail calls: their target
   may be shared code that continues with the caller's registers. GCC-style out-of-line save/restore helpers
   (`_savegpr*` / `_restgpr*` / `_savefpr*` / `_restfpr*` / vector variants: runs of std/ld or stfd/lfd of r14-r31 /
   f14-f31 ending in blr) read or write callee-saved registers by design: detect them and give them full sync both ways
   (the inline prologues seen in the physics code do not use them, but check). Check setjmp/longjmp-like code: Lua's
   throw / protected call are hooked (`lua_throw_hook` 0x58DDA4, `lua_rawrunprotected_hook` 0x58DE18): confirm the hooks
   do not depend on context values of callee-saved registers; look for other `setjmp` / register-restore routines.
5. **Verifier** (generation flag, e.g. `F1CE_RECOMP_ABI_CHECK=1`): before each guest call write a poison pattern into
   the context slots of the callee-saved registers that were not written back; after the call check they still hold the
   poison (the callee saved and restored them) and log call site + callee once on a mismatch. A callee that reads such a
   register as input gets poison and fails visibly. Run boot -> menus -> Quick Race (dry and heavy rain, two tracks),
   a pit stop, Time Trial, a replay with `F1CE_REPLAY_DIRECTOR=1`, career menus, the multiplayer menu (f1ce_online
   regenerated). Calls to non-conforming callees go to a `NON_ABI` set in recomp.py (full sync).

**Verify.** `callsync_stats.py` (expect <= ~8 accesses per call site), same draws/images in the scenario runs, main
thread ms/frame at the 60 fps cap (`ppu main` cores x 16.7), 4-CPU fps in alternating rounds, the race-start burst frame.
**Expected.** Main thread -10..-20% CPU, +3..8% fps on the 4-CPU proxy, a shorter race-start hitch (about 40% of it is
the main thread's own physics, fns 0x115A24 / 0x11D66C / 0x11C150). **Risk:** medium-high, contained by the verifier
and the generation flag.

**Done 2026-12-20 (uncommitted, tools/recomp.py; `F1CE_RECOMP_ABI=0` = the old output, verified byte-identical).**
Differs from the plan in one point: returns still store the preserved registers the function uses (plus r1-r4, v2),
because callers with the full sync (indirect calls, calls of hooks/stubs/probe functions, the runtime) reload everything
after the call, and a callee's mid-function full sync (a probe, an HLE call) would otherwise leak its own values back.
Direct calls of translated functions without hook/probe (`call_target`, marked `/*abi*/`): store r1, r2, r3-r12, v2-v13
used; reload r3, r4, v2. Everything else keeps the full sync (indirect calls too: a hooked function such as
`surface_alloc` 0x4EEADC/0x4EEC20 reads the caller's r31 and writes its r30). `NON_ABI` is empty.
Checks: `F1CE_RECOMP_ABI_CHECK=1` poisons the caller's preserved GPR slots before / volatile GPR locals and CTR after each
ABI call, and statically lists volatile GPR/CR reads after a call before a write (0 after fixing the scan's own false
positives: mtcrf, unconditional traps). The 14 probes that read r14-r31/v31 sit in functions that use those registers.
Poison build and normal build: San Marino 150 s, Monaco heavy rain, Silverstone replay + director, menus through Single
Player / profile, all 30 fps: no faults, 30.0 fps. f1ce_online regenerated, boots to its menus. Compat build rebuilt,
smoke-tested. Not tested: Time Trial (not scriptable), pit stop, career race, LAN race, Linux build, the Deck.
Results: `callsync_stats.py` 45.9 -> 14.2 context accesses per call site (GPR 9.7 stores + 3.1 loads); exe 63.8 -> 53.3 MB.
PPU main at the 60 fps cap 0.365 -> 0.33 cores (-10%), 4 CPUs 0.383 -> 0.343 cores, but **4-CPU fps unchanged**
(48.6 vs 48.5 over 4 rounds; p99 / 1% low / frames > 40 ms the same): at 4 CPUs the main thread is not the limit (renderer
draw calls ~9.7 ms, SPU workers 1.9 cores). Race-start burst frame ~equal (85/84 vs 90/83 ms at 60 fps). Further cut
possible: store only argument registers live at the call (most of the 9.7 stores).

### W6. PPU recompiler: floating-point registers as locals

`localize()` handles GPRs, CR, VRs and CTR, not FPRs: 147,147 `c.f[n]` references stay context accesses (physics:
`sub_00116D38`, `sub_0011C150` in `generated/ppu_006.cpp`). Extend it to `c.f[n]` with the W5 rules (f14-f31
callee-saved, f1-f13 arguments, f1-f4 results). Check the helpers that receive `c` and touch FPRs or FPSCR (FP compare /
`ppu_fp_rc`, `mcrfs`, `mtfsf`...): sync FPRs around those. Mostly helps the race-start burst and every physics tick.

### W7. PPU: no `g_base` reload after every guest store

`runtime/ppu_runtime.h:27-46`: `gmem()` reads the global `u8* g_base`; guest stores are `memcpy` into `u8*`, which may
alias `g_base` itself, so clang reloads `g_base` after each guest store before the next access. Emit
`u8* const gb = g_base;` at function entry in recomp.py and pass it to load/store helpers (`ld32b(gb, ea)` etc.), or
reserve guest memory at a fixed host address so the base is a constant (cleaner code, but needs Windows and Linux
reservation and a fallback). Check with `-S` on one hot generated file before and after (the reload shows as a
`mov rax, [rip+g_base]` after each store).

### W8. GPU (Deck): MSAA images in attachment layouts, no stencil resolve

**Why.** `ensure_ms()` (`rsx_vk.cpp:572`) creates `ms_color` / `ms_depth` with attachment usage only, and like every
image they stay in `VK_IMAGE_LAYOUT_GENERAL` (`make_image` `:395`, `begin_pass` `:802`, `resolve_ms` `:582`). On RADV
(Steam Deck) an image keeps FMASK/HTILE compression in GENERAL only with TC-compatible metadata, which RADV enables only
for images with SAMPLED / INPUT_ATTACHMENT / TRANSFER_SRC usage (Mesa `radv_image.c` heuristics; confirm against the
Deck's Mesa version), so these two images most likely render and resolve uncompressed.
That matches the Deck measurements of 2026-12-10 ([[f1ce-msaa-resolves]], [[f1ce-ppu-flip-wait-sleep]]): one 720p 4x
resolve reads ~37 MB, MSAA costs ~3-4.5 ms per frame at 60 fps and the Deck is GPU-bound there (82-89%).

**What.** Transition `ms_color` to `COLOR_ATTACHMENT_OPTIMAL` and `ms_depth` to `DEPTH_STENCIL_ATTACHMENT_OPTIMAL` once
at creation (they are never sampled or copied) and use those layouts wherever they are an attachment (`begin_pass` when
`s->ms_active`, the multisampled side of `resolve_ms`; resolve targets stay GENERAL). Drop the stencil resolve
(`ri.pStencilAttachment = &d` in `resolve_ms`): nothing reads the resolved stencil (depth is read as colour through the
0xAA93 remap). Check the dynamic-rendering rules for a depth-only resolve of a combined depth/stencil image (validation
layers need the Vulkan SDK, not installed on this PC: `F1CE_VK_VALIDATION=1` if the user installs it). Optional: resolve
depth only when the resolved depth is read before the next resolve (the shelved split-resolve idea in
[[f1ce-msaa-resolves]]; no PC gain, untested on the Deck).

**Verify.** Race visuals (windscreen alpha-to-coverage, motion blur / DoF / shadow-mask passes that read depth), MSAA 2x
and 4x, the in-game MSAA switch (`drop_msaa_images`). PC: main pass and "between passes" in perf_summary. The real test
is the Deck: ask the user for `tools/deck_bench.sh` runs (60 fps, MSAA 4x, before / after).

**Done 2026-12-21.** `Img::layout`: images with attachment usage only (`ms_color`,
`ms_depth`, the null depth) are moved once to COLOR / DEPTH_STENCIL_ATTACHMENT_OPTIMAL in `make_image` and `begin_pass` /
`resolve_ms` use the image's layout; the stencil resolve is gone (no Vulkan pipeline enables the stencil test, stencil is
only ever cleared, sampled depth views are depth-aspect only). Exe `build-base/f1ce_w8.exe` (includes W13). PC A/B against
`f1ce_w13.exe`, 3 dry pairs, 60 fps: GPU 11.1-11.2 ms both, between passes 1.6 -> 1.3 ms, MSAA main pass 6.4-6.5 ->
6.6-6.8 ms (the Windows AMD driver moves the cost, net zero), p99 / 1% low unchanged (17.7-18.5 ms, 54-57). Visuals
(30 fps frame dumps, MSAA 4x and 2x: edges, motion blur, mirrors, depth effects) as before, `F1CE_HEAP_CHECK=1` 0
hazards. Not tested: the in-game MSAA switch, validation layers.
**Deck 2026-12-21 (user, `tools/deck_bench.sh`, Silverstone, 60 fps mode, MSAA 4x, 3 alternating pairs, AppImages
base = 12a59ae vs main + W13 + W8):** driving fps 45.4/45.9/45.4 -> 48.0/48.1/48.4 (+5.7%), min 41.1-41.5 -> 43.4-44.5,
grid/start 42.6 -> 45.1; GPU busy ~17.8 -> ~17.0 ms per frame, MSAA main pass ~9.5 -> ~8.9 ms, between passes 3.8-3.9 ->
3.2 ms; same APU power (14.5-14.7 W). Unlike the PC driver, RADV gains in both parts. Results in
`out/deck_bench_w8/dbg/`.

### W9. GPU: layouts (compression) for the single-sample render targets

**Why.** On this PC the main pass costs **7.4-7.6 ms with MSAA off but 6.7-7.1 ms with 4x MSAA** (same scene). The 4x
images are attachment-only; single-sample surfaces have `SURF_USAGE` = COLOR_ATTACHMENT | SAMPLED | TRANSFER_SRC |
TRANSFER_DST and depth `ZETA_USAGE` likewise (`rsx_vk.cpp:526-527`), all in GENERAL. That points to every
single-sample target (shadow maps, the post chain, cube faces, and the main target with MSAA off, the setting
recommended for the Deck) rendering in a less efficient compression state on AMD; the experiment below confirms or
refutes it before any refactor.

**What (measure first, then refactor).** Cheap experiment: remove TRANSFER_DST from colour surfaces where possible
(`clear_new()` `:529` clears with `vkCmdClearColorImage`; a render-pass clear needs no transfer usage) and compare the
MSAA-off main pass. Full change: track a layout per `Img`; `begin_pass` transitions attachments to
COLOR / DEPTH_STENCIL_ATTACHMENT_OPTIMAL, surface reads (`sampled()`, the surface branch of `upload_texture`) to
SHADER_READ_ONLY_OPTIMAL (depth: DEPTH_STENCIL_READ_ONLY_OPTIMAL), copies / blits / clears to TRANSFER_*; fold the
transitions into the barrier `end_pass` already emits. The bindless descriptors are written with
`VK_IMAGE_LAYOUT_GENERAL` (`write_slot`): surfaces then need slots written with the read-only layout and must be in it
whenever a draw samples them. Uploaded textures can stay SHADER_READ_ONLY_OPTIMAL for good.
**Expected.** The MSAA-off main pass at or below the 4x time, possibly 10-20% off other passes; on the Deck the gain
depends on W8's result. High effort: do it after W1, W5 and W8.

**Tried 2026-12-21, no gain, reverted** (patch: `out/w9_w10_layouts_barriers.patch`, local only, with W10). `Img::tracked` = single-sample images with attachment + sampled
usage (surfaces, depth buffers): created in TRANSFER_DST (clear_new / a blit), then the read-only layout at rest
(descriptors written with it, `sampled_layout`), the attachment layout while their pass is open (`begin_pass` /
`resolve_ms` move them, `end_pass` moves them back inside its barrier: `layout_to` / `layout_rest`), TRANSFER_SRC/DST
around copies and blits (read_image, write-back, rescale, cube copies, present, `method_2d`; a copy within one image in
GENERAL). A draw that samples the depth buffer it tests against without writing depth gets a read-only depth pass
(DEPTH_STENCIL_READ_ONLY attachment, STORE_OP_NONE; `begin_pass(s, DEPTH_READ)`; such a pass is not ended by that
sampling); any other feedback loop demotes the image to GENERAL for good with new descriptors (`demote_layout`, logged).
With MSAA off the main depth was demoted before the read-only depth pass existed; now nothing is. `F1CE_VK_LAYOUTS=0`:
everything GENERAL as before. PC (exe `build-base/f1ce_w9b.exe`, same-exe A/B): neutral, MSAA 4x GPU 11.1 vs 11.2 ms,
MSAA off main pass 7.4-7.6 -> 7.3 ms but between passes +0.2 ms, GPU 11.0-11.1 both. Visuals (30 fps dumps, MSAA 4x
and off), `F1CE_HEAP_CHECK=1` 0 hazards, no "sampled in layout" warnings. **Deck** (user, 2026-12-21, 60 fps, MSAA 4x,
2 rounds of base / W9 / W9+W10 from one AppImage via the switches): driving fps 49.2/48.3 vs 48.3/48.4 vs 48.8/48.5, GPU
16.2-16.6 ms, the single-sample post passes 1.2 ms each in all: no change, no glitches. RADV (like the Windows driver)
already keeps sampled images compressed in GENERAL; W8 paid only because the MSAA images had no sampled usage. Not
measured: the Deck with MSAA off.

### W10. GPU: narrower barriers at pass ends

`end_pass()` (`:516`) always emits `memory_barrier()` (`:379`): ALL_COMMANDS -> ALL_COMMANDS, MEMORY_WRITE ->
MEMORY_READ | MEMORY_WRITE (a full drain plus cache flush / invalidate, host scopes included), ~41 times per frame
(48-55 in heavy rain). "between passes" is 1.7 ms per frame with MSAA, 0.3 ms without, so most of it is the resolves
(W8). Use precise masks (attachment output / fragment tests -> fragment / vertex shader, attachments, transfer) and skip
the barrier at a "target change" when nothing written since the last barrier is read next (a per-image "written since
the last barrier" flag). Also narrow `memory_barrier(s.ucb)` in `submit()` to transfer / compute -> graphics. Expected
0.2-0.5 ms on the PC; low priority.

**Tried 2026-12-21, no gain, reverted** (same patch as W9). `memory_barrier`, `layout_to` and so every pass end use
`GFX_STAGES` (vertex / fragment shader, fragment tests, colour output, transfer) with attachment / transfer writes ->
sampled / attachment / transfer reads (`gfx_scope`); the upload command buffer keeps the full barrier at submit
(`full_barrier`); copies the host reads (write-back, read_image) get `host_read_barrier`. The "nothing read next" skip
was not done. `F1CE_VK_BARRIERS=full`: as before. PC (exe `build-base/f1ce_w10.exe`, 3 dry pairs + 1 rain pair): GPU
11.1 vs 11.1-11.2 ms, rain 11.8 both, between passes 1.4 both (rain 1.9 -> 1.8): neutral on the Windows AMD driver.
Visuals, heap check, the lighting-table write-back as before. Deck (see W9): between passes 3.2 ms with full or narrow
barriers: the pass-break cost is the resolves themselves, not the cache flushes.

### W11. GPU experiment (Deck): hardware sRGB decode instead of the shader polynomial

`remap()` (`rsx_common.cpp:695-714`) decodes sRGB per fetch after filtering with a degree-6 polynomial (+ toe) on four
channels. On the Deck the tap-heavy post passes were 2-4x slower with `pow()` and remain ALU-bound
([[f1ce-deck-gpu-srgb]]). Mutable-format images (`VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT` + `VkImageFormatListCreateInfo`
UNORM/SRGB, also BC1-3) and the SRGB view for units whose gamma bits are exactly R, G and B remove that ALU. This
decodes before filtering (today: after), so compare the FW18 tyres, the Bahrain sunset and the asphalt with the
reference images before keeping it: the user is sensitive to tone changes ([[f1ce-fw18-black-tyres]]). Behind a switch,
measured on the Deck.

**Measured 2026-12-21.** Upper bound with a temporary switch that drops the decode (wrong colours): PC GPU 11.0 ->
~10.55 ms per frame (main pass 6.7 -> 5.9). Deck (user, 2026-12-21, same kit as W12): without the decode driving fps
50.6-50.9 vs 49.2-49.6 with it (+3-4%), GPU 13.6-14.4 vs 16.1-16.4 ms even at a lower GPU clock (600-640 vs ~890 MHz):
the decode is costly there, but without it the Deck becomes CPU-limited (CPU clock up to 3.0 GHz). **Not done**
(user, 2026-12-21): at most ~4% on the Deck for a large change and a tone change (hardware decodes before filtering,
the shader after; the GeForce 7-era RSX probably also converted after filtering). The Deck at 60 fps is near its CPU
limit too: CPU items (W14, W15) come first.

### W12. GPU, investigate: vertex pulling cost

`va_fetch()` (`rsx_common.cpp:243-267`) decodes each attribute per vertex through a runtime type switch, one buffer
select (ring / heap) and a 32-bit load per component (16-bit formats load the same word twice). Measure first
(`F1CE_GPU_DRAW_PROF=1`, or Radeon GPU Profiler if the user installs it) whether the vertex shaders matter in the 7 ms
main pass before changing anything (e.g. one load per 4 bytes of record, or variants per attribute-format set).

**Measured + done 2026-12-21.** Temporary switches (removed again), same exe: a 1x1 scissor on every draw
(vertex work only) and `va_fetch` returning a made-up value (no attribute loads). RX 6600, 1920x1080 MSAA 4x main pass:
6.3-6.7 ms in full, 1.7-2.1 ms vertex-only, 0.7-0.8 ms vertex-only without fetching: the attribute fetch was ~1.2 ms.
New `va_fetch` (rsx_common.cpp, GL and Vulkan): the buffer chosen once per attribute (the per-load ring / heap `?:` may
load both), one load per word the attribute spans (at most five), a funnel shift for unaligned records, every component
from those registers; same values. Vertex-only 1.94 -> 1.56 ms (-0.38), but the full frame is unchanged on the PC (GPU
11.1 vs 11.1-11.2 ms, 3 pairs): the vertex work overlaps the pixel work there. Visuals (30 fps dumps: cars, crowd,
start lights, HUD; OpenGL too), heap check 0. Every vertex shader changes: a one-time compile on the first start
(Vulkan ~140 modules; OpenGL rebuilt all 1257 programs, 241 s in a hidden window). **Deck** (user, 2026-12-21, 60 fps,
MSAA 4x, 2 rounds): driving fps 48.4/48.9 -> 49.2/49.6 (+1.6%), minimum 43.9-44.0 -> 44.7-45.0.

### W13. CPU: the `usbd` thread polls every 2 ms forever

`runtime/hle_usbd.cpp:218` waits on a condition variable with a 2 ms timeout in a loop, wheel or no wheel: 0.13-0.19
cores in every run (as much as the three SPURS task threads together). Block without a timeout while no transfer
is queued and no wheel is connected (wake on transfer submission and on wheel hot-plug from `wheel_sdl.cpp`); keep the
2 ms cadence only while a wheel is attached. ~300 us of CPU per 2 ms wake-up also suggests the MinGW
`std::condition_variable::wait_for` itself is expensive: micro-benchmark it, because `runtime/lv2.cpp` (`:16`, `:92`,
`:229`, `:278`, `:331`) implements the game's timed waits with it; if it spins, use `futex_wait` with a timeout there.

**Done 2026-12-21.** Micro-benchmark (llvm-mingw libc++, `timeBeginPeriod(1)` as in the game): the
predicate overload of `wait_for` costs ~175 us of CPU per 2 ms wait and ~620 us per 1 ms wait (0.57 cores at 1 ms).
libc++'s Win32 backend truncates the remaining time to whole ms, so the predicate loop re-waits 0 ms over the sub-ms
tail = a busy spin to the deadline; a single `wait_for` without a predicate costs ~0. Fixes: `kernel.h` `cv_slice()` /
`cv_wait_us()` (round each slice up to whole ms; a timeout ends up to ~1 ms late, never early; plain wait_for on Linux),
used by lv2 mutex / cond / semaphore / event queue / timer thread, `sys_lwmutex_lock` (hle_sys.cpp) and the net waits
(hle_net.cpp); `usbd` waits without the predicate, every 2 ms with a wheel, 100 ms without (wheel_sdl.cpp scans once a
second anyway; transfers notify). Also found: with a wheel the game's G25 driver re-arms a one-shot lv2 timer 8 ms ahead
~125 times a second; its `timer` thread used 0.05-0.07 cores through the same spin, now not measurable. A/B against
`build-base/f1ce_12a59ae.exe` (exe `build-base/f1ce_w13.exe`): 4 CPUs x4 pairs fps 49.1 -> 49.4 (noise), process
3.20 -> 3.15 cores, usbd 0.05-0.06 -> not listed; heavy rain (1 pair) 4.32 -> 4.03 cores (usbd 0.16 gone), p99 18.1 vs
19.4 (one 26 ms window in the new run; single runs vary that much). Scripted wheel (`F1CE_WHEEL_INPUT`, 30 fps): attach,
reports (throttle / steer reach the game) and ffb as before. Not tested: a real wheel, online play, Linux.

### W14. CPU: SPURS task start at the race start

`run_task()` (`runtime/hle_spurs.cpp:938-941`) compares all 2048 local-store lines with the ELF image and rewrites the
different ones before every task run (18-21 us; the race start runs ~900 TerrainCollider tasks in two frames,
[[f1ce-race-start-freeze]]). Restore only what a task can have changed (the PT_LOAD segments, .bss to p_memsz, the
stack), after checking what the TerrainCollider task touches (`F1CE_TASK_DMA_LOG`), and verify identical task results
(serialized `F1CE_NATIVE_CHECK=2/3` as on 2026-12-10). Expected -10-15% of each task's wall time at the start.

### W15. Renderer CPU for weak machines (design item, later)

The render thread needs ~9 ms per frame dry and ~13 ms in heavy rain on the 5600G (0.77 cores at 60 fps); the Deck's
cores are ~1.7x slower per instruction ([[f1ce-deck-pacing]]), so 60 fps in rain cannot fit on the Deck's render thread.
The per-draw path is already memoized ([[f1ce-renderer-costs-2026-12-08]]); what remains is change detection (hashing
vertex regions under 64 KB every frame, sparse checks above) and recording. The parse thread has headroom (0.18-0.23
cores) and sees each draw's registers (`g_rq_shadow`, `hle_gcm.cpp:644`) before the renderer: hashing the draw's
vertex/texture ranges there (data is final once the draw is in the FIFO) would take the hashing off the render thread.
Design-heavy; consider only after W1-W9 and with a Deck profile.

**Measured 2026-12-21 (not started).** From the renderer's own `perf vtx` / `perf tex` lines (5600G, user settings, dry
race): vertex hashing 0.7-1.0 ms + texture hashing ~0.65 ms per frame = ~1.6 ms of the ~6.3 ms draw-call time (~18%);
index conversion 0.4-0.6 ms for ~400-460k geometry-job indices per frame, already AVX2 and memory-bound (~1 ns per
index), so nothing cheap there. Moving the hashing to the parse thread saves at most ~1.6 ms (PC) / ~2.7 ms (Deck, 1.7x)
of render-thread time; it needs the region bookkeeping (RawRegion first/count, sentinels) split between two threads.

## Product questions for the user (answered 2026-12-21)

- Vulkan as the default renderer on Windows (W4): **no**, the renderer stays the player's choice; do not change defaults.
- Steam Deck MSAA preset at 60 fps: **no Deck preset for now.**

## Tried, no gain (do not retry)

This session: `F1CE_CUBE_HZ=half` (no pacing gain), 4 instead of 5 SPU workers on 4 CPUs (no change), more CPUs (8 =
12: not CPU-bound on this PC). Earlier (memory): any shadow-rate change (forbidden), w0 scheduling / priority / rule-2
joins (main's wait moves to the renderer), parser blocking without a spin (-5% at 4 CPUs), AVX2 gather or branch-free
culls (slower on Zen 3), the native job command loop (0 gain), SPU AOT indirect self-loops / leaf inlining,
`F1CE_LLAR_BLOCK`, split MSAA resolves on the PC, FP hash memo alone, attribute group dedup. 2026-12-21: W9 (layouts
for single-sample targets) and W10 (narrow barriers): no gain on the PC or the Deck, reverted.

## Measurement protocol

1. Base exe copy (`build-base/f1ce.exe`), new exe in `build-win`. `EXE=... tools/perf_bench.sh a1`, new `b1`, base `a2`,
   new `b2`, `a3`, `b3`; dry and heavy rain; then `tools/perf_summary.py a1 a2 a3 b1 b2 b3`.
2. W1-W4: p99, 1% low, frames > 40 ms, report waits. W5-W7: `ppu main` cores, `callsync_stats.py`, 4-CPU fps
   (`F1CE_CPUS=4`, noisy: 42-48 fps for two identical runs, use 4 rounds), race-start burst frame. W8-W12: GPU ms, main
   pass, between passes; the Deck through the user (`tools/deck_bench.sh`).
3. Correctness: 30 fps scenario runs, `F1CE_HEAP_CHECK=1` / `F1CE_STALE_CHECK=1` for renderer changes, window captures
   for visuals, the poison verifier for W5/W6, the existing SPU checkers (`F1CE_W0_CHECK`, `F1CE_GEOM_SK_CHECK`, ...)
   for SPU-side changes.
4. Report measured numbers with the hardware and what was not tested.
