# Performance handoff, phase 3 (2026-12-23): steady 60 fps and low power on the Steam Deck

For the next Claude Code session, which writes and tests the code on branch `optimization_phase3` (made from main
2e72c0b). **State 2026-12-23: P0, P1, P2 and step 1 of P3 are written and measured on the PC (see "Done" in each item),
committed; Deck test 1 is done (section 7): GPU cycles -40%, heavy rain +8% fps, now CPU-bound. P4 is written, measured and
checked on the PC, and so are P5 and P6. Deck test 2 (P4 + P5) is done (section 7): SPU work -40%, dry 50.6 -> 55.2 fps, heavy rain
42.2 -> 44.9. Deck test 4 (P6 + P7, replaces test 3) is done (section 7): P6 +5% fps,
P7 +1 to +2%. Dry 59 fps, heavy rain 49.5.** Part 1 is the open work, P0-P14. Part 2 is the record of phases 1 and 2 (W1-W15,
2026-12-20/21): read it only where part 1 points to it.

The plan itself was made without changing game code. The steps P1-P6 were written as scratch builds outside the source tree and
measured; where this file says "measured", it means those builds. "Estimate" means exactly that.

**Goal (user):** a stable 60 fps and low power use on the Steam Deck, and a real gain on other weak CPUs. The 99th
percentile counts, not only the average.

# Part 1: the plan

## 1. The result in short

The Deck today (60 fps mode, 1280x800, 4x MSAA, Silverstone dry): 49-50 fps, 99th percentile 32 ms = 31 fps, at its 15 W
limit. CPU and GPU both hold it back and share those 15 W, so whatever one side saves lets the other clock higher.

| PC test with the Deck's settings (Ryzen 5 5600G, RX 6600) | main | with P1-P6 |
|---|---|---|
| **4 logical CPUs, dry**: fps | 50 | **59.9** |
| p50 / p90 / p99 ms | 19.8 / 25.1 / 32.9 | 16.7 / 17.5 / **21.1** |
| 99th-percentile fps | 31 | **47** |
| **4 logical CPUs, heavy rain**: fps | 38 | **52** |
| p50 / p90 / p99 ms | 25.9 / 32.9 / 42.3 | 18.9 / 22.5 / **26.8** |
| 99th-percentile fps | 24 | **37** |
| **8 logical CPUs, dry, at 60 fps**: CPU ms per frame, all threads | 64.5 | **45.0** (-30%) |
| of it SPU workers / render thread | 37.7 / 10.9 | 22.1 / 8.5 |
| **GPU ms per frame**, dry / heavy rain | 8.2 / 10.0 | **6.1-6.2 / 7.3** (-25 / -27%) |
| **original 30 fps mode**, 8 logical CPUs: CPU / GPU ms per frame | 83.6 / 8.6 | 64.1 / 6.4 |

The 4-CPU test matches the Deck closely today (Deck: 49-50 fps, p50 / p90 / p99 20 / 27 / 32 ms, 99th-percentile fps
31.5), so its right-hand column is the best forecast there is for the CPU side. The PC's GPU never limits it; on the
Deck it takes P1 and P2 to fit the GPU work into 16.7 ms. Estimates for the Deck with P1-P6: 60 fps in the dry, CPU 101
-> ~70 ms per frame, render thread 17 -> ~13 ms, GPU 17.7 -> ~12.5-13 ms at today's clock, ~13-14 W. Heavy rain needs
P8-P11 as well (estimate: another 5-6 ms of CPU per PC frame, 8-9 on the Deck) and the native droplets of P3.

| item | what | gain (measured on the PC unless marked) | effort / risk |
|---|---|---|---|
| P0 | thread report off the render thread; measuring scripts into `tools/` | clean p99 numbers | tiny / none |
| P1 | fragment shaders specialised by draw state (Vulkan) | GPU -21%, main pass -31% | medium / low |
| P2 | MSAA resolves only for what changed | 4 -> 2 resolves per frame, GPU -0.34 ms (Deck estimate -1.2 ms) | small / low |
| P3 | rain droplets at their original 30 steps per second | heavy rain +8% fps, p99 34 -> 29 ms | small / low |
| P4 | SPU scheduler without the thundering herd, job grabs in batches | CPU -7.4 ms per frame | medium / medium |
| P5 | covered geometry pieces straight from guest memory | CPU -9.5 ms per frame on top of P4 | large / medium |
| P6 | write tracking instead of hashing vertex, index and texture data | render thread -1.5 ms, CPU -2.6 ms | medium / medium |
| P7 | thread placement on Linux and 4-core Windows | render thread -15% on main's code, **none after P4-P6** | small / needs the Deck |
| P8 | w0 and audio jobs without the job manager | est. -2.5 to -3 ms | large / medium |
| P9 | skinned pieces straight from guest memory | est. -1.5 ms | large / medium |
| P10 | cheaper SPURS task start (**done 2026-12-24**) | 36-43 -> 11 us per start, race-start frame -7%, **on the Deck -17%** | medium / medium |
| P11 | cache-friendly lookups in `draw()` (**done 2026-12-24**) | -0.7 to -0.9 ms on the render thread at 8 CPUs, +6% fps in heavy rain at 4 CPUs | medium / low |
| P12 | the remaining slow frames (**log thread, rarer cache saves done 2026-12-24**) | p99 | see there |
| P13 | leaner Vulkan frame (**done 2026-12-24**; huge pages not done) | -0.6 to -0.7 ms on the render thread at 8 CPUs, +4% fps in heavy rain at 4 CPUs; Deck with P11: heavy rain +13% fps | medium / low |
| P14 | later or optional | see there | optional |

(PC milliseconds; times ~1.56 for the Deck's CPU.)

## 2. Rules (from the user)

- Correctness and gameplay checks in the original 30 fps mode (`F1CE_60FPS` unset). Benchmarks may use 60 fps mode.
  Every performance change also gets a heavy-rain run (`F1CE_QR_WEATHER=heavyrain`).
- Never change the shadow update rate, only the cost per shadow pass ([[f1ce-shadow-frequency]]).
- The default renderer is Vulkan everywhere since 2026-12-24 (user's decision; `F1CE_RENDERER=opengl` for the other one, and the
  game falls back to it by itself on a GPU that cannot run Vulkan 1.3: `vk::usable`). No Deck MSAA preset for now. Hardware sRGB (W11) was declined (tone change).
- Test runs hidden and muted (`F1CE_HIDDEN=1`, `SDL_AUDIO_DRIVER=dummy`; the scripts do it). Window captures only, never
  full-screen screenshots, never global keystrokes. Do not ask the user to drive test sessions: script the scenes. Stop
  only programs you started yourself; the user may be playing.
- Compare in alternating pairs (A B A B). Build in `build-win` only (`cmake --build build-win --target f1ce`).
  Recompiler changes: `python tools/recomp.py`, and `python tools/recomp.py online` for f1ce_online; then, as after
  changes to `ppu_runtime.h`, the compat and Linux builds need a rebuild too.
- Commit or push only when the user asks. Send a Telegram status (skill telegram-saved-messages) before ending a long
  turn. Delete your own `dbg/` run folders once their numbers are noted; never delete `dbg/menu/ps3_data`.
- Navigation: Graphify, run in `recomp/` (its `graphify-out/` is newer than the one at the repo root;
  `graphify callers <name>`, `graphify outline <file>`, `graphify query "<question>"`; not for `generated/`).
- Every new path gets an environment switch that turns it off (names below). It is the fallback for players and gives a
  clean A/B with one AppImage on the Deck.

## 3. Where the time goes

**Deck, code of main, 2026-12-21** (`out/deck_bench_w12w11`, mean of two runs): 49.4 fps; CPU 101 ms per frame = 5 of 8
logical processors; render thread 17.1 ms busy + 1.7 idle, main 10.0, SPU workers 58.9 (geometry jobs 1.6 cores + 0.25
cores of grabs at 106,000 jobs/s); GPU 17.7 ms at ~910 MHz, 88% busy (main pass 8.5-10.9 ms, "between passes" 3.2); 15.0
W, 305 mJ per frame, CPU ~2.85 GHz.

- **Both sides matter.** Dropping the sRGB decode (a test with wrong colours) cut GPU cycles by 42% but gave only +3%
  fps: the render thread and total CPU were the next limit. CPU clocks rose from 2.85 to 3.05 GHz from the freed power.
- **SPU work is the largest block.** Per frame ~2570 covered geometry pieces and 3300 skip entries. Moving 16.5 MB
  through local stores and thread wake-ups cost more than the transform and cull themselves; only 23% of the triangles
  survive the cull and 711 pieces keep none.
- **Fragment shaders test RSX state per pixel.** One shader per program handles every texture remap, depth format, sRGB
  flag, alpha function and fog mode through uniforms.
- **Percentiles.** The game logic keeps 60 ticks per second, so at 45-50 fps about 20% of the frames run two ticks: that
  is the p90. It goes away once 60 fps is held. The cube map is drawn every other frame (~500 draws, ~490 pieces), so
  heavy and light frames alternate. With P1-P6 the slowest frame of a 5 s driving window is 21-28 ms at 4 CPUs.
- **Heavy rain** adds one SPU task that no phase had looked at: `SpuRainDroplet` (P3), ~6-7 ms per Deck frame
  (estimate).
- **Power.** 15 W at 49.4 fps is 305 mJ per frame. 60 fps inside 15 W needs <= 250 mJ, 60 fps at 10 W needs 167 mJ.
  P1-P6 give roughly 220-230 mJ (estimate), i.e. 13-14 W at 60 fps. The 30 fps mode gains the same share.

## 4. How to measure

**Commands.** Both tests are `tools/perf_bench.sh` with the Deck's settings:

    EXE=<exe> TRACK=silverstone QUIT=45 sh tools/perf_bench.sh <name> F1CE_CPUS=<4|8> F1CE_SCALE=1280x800 \
        F1CE_CUBE_RES=1 F1CE_SHADOW_RES=1 F1CE_GEOM_HLE_STATS=1 [F1CE_QR_WEATHER=heavyrain] [<switch>=...]

- `F1CE_CPUS=4` (2 cores / 4 threads): CPU-bound like the Deck. Shows **fps and the percentiles**. Two rounds repeat
  within ~1 fps and ~1.5 ms of p99.
- `F1CE_CPUS=8` (4 cores / 8 threads, held at 60 fps): shows **CPU ms per frame per thread** (cores x 1000 / fps). Times
  1.56 this is the Deck's value for every thread. Repeats within ~0.5 ms; use it to judge single steps.
- `python -I out/phase3_prototypes/pc_runs.py <name> ...` prints both; `deck_cycles.py <folder>` does the same for a
  Deck result folder, with GPU cycles and mJ per frame (P0 moves them into `tools/`).

**Traps.**
- The log's "1% low" is 1000 / p99 of a 5 s window, i.e. the 99th-percentile fps, not the mean of the slowest frames.
- `F1CE_THREAD_CPU=1` (set by both scripts) adds one 45-70 ms frame every 5 s on Windows until P0 is done: 1-3 ms of p99
  in an otherwise even run. All Windows percentiles in part 2 contain it; the Deck's do not.
- A new exe name or path empties the AMD Windows driver's shader cache. Run once to warm up, measure the second run
  (cold: 15-23 fps for ~10 s at the grid).
- A build with other shader text needs its own `F1CE_CACHE_DIR` holding a copy of `dbg/perf_cache/programs.bin`.
- Never compare runs with different `F1CE_CPUS`, and run nothing else heavy during a test.

**Shader changes without a Deck.** Mesa can compile for the Deck's GPU on any machine: `RADV_FORCE_FAMILY=vangogh` and
`VK_KHR_pipeline_executable_properties` give instruction counts, code size and throughput per shader. The tool is in
`out/phase3_prototypes/radv/` and runs in the WSL distribution `pspdev` (Mesa 25.2.8). From Git Bash, 8 threads:

    MSYS_NO_PATHCONV=1 wsl.exe -d pspdev -- bash \
        /mnt/c/Users/user/Desktop/Repos/F1_CE_PS3/recomp/out/phase3_prototypes/radv/run.sh fragment 8
    python -I out/phase3_prototypes/radv/sum_fragment.py

**Correctness.** 30 fps scenario runs, `F1CE_HEAP_CHECK=1` and `F1CE_STALE_CHECK=1` for renderer changes, frame dumps
(`F1CE_DUMP_FRAMES`) for the picture, the existing checkers for SPU changes (`F1CE_W0_CHECK`, `F1CE_GEOM_SK_CHECK`,
`F1CE_PM_CHECK`) and the poison build for the recompiler (`F1CE_RECOMP_ABI_CHECK=1`), and the verify mode named in each
item. Report numbers with the hardware and what was not tested.

**Done means** (Deck, 60 fps mode, Silverstone): dry >= 59.5 fps, p99 <= 21 ms (>= 47 fps), <= 14 W; heavy rain >= 55
fps.

## 5. The prototypes

`out/phase3_prototypes/` (git-ignored, on this PC only, ~145 MB; its README explains everything): one patch per step
against 2e72c0b, `all_steps.patch`, the two measured executables, the scripts above, the kernel test with 2566 captured
jobs, the RADV tool, an SPU disassembly of the droplet task and the logs. The patches are proofs, not finished code:
they hold statistics, debug switches and shortcuts. Each item below lists what the real version must do differently.
`git apply` works on 2e72c0b for patches 1, 2, 4, 5, 11 and `all_steps.patch`; the others need the steps before them.
Delete the folder when phase 3 is done.

| item | patch |
|---|---|
| P0 | `11_thread_report` |
| P1 | `5_E_specialised_pipelines` (vertex part, P14: `8_E_vertex_formats`) |
| P2 | `7_F_split_resolves` |
| P3 | `10_R_rain_half_rate` |
| P4 | `1_A_scheduler`, `2_B_batched_grabs` |
| P5 | `3_C2_direct_pieces` |
| P6 | `4_D_write_tracking` |

What each step gave when added to the ones above it, in the order they were measured (8 logical CPUs, dry, ms per
frame). Compare the real versions with this:

| build | CPU, all threads | render thread | parse | main | SPU workers | us per draw | GPU (main pass) |
|---|---|---|---|---|---|---|---|
| main 2e72c0b, two runs | 64.5 | 10.9 | 3.4 | 6.4 | 37.7 | 4.2 | 8.2 (5.1) |
| + P4, scheduler only | 62.9 | 10.7 | 3.2 | 6.0 | 36.3 | 4.1 | 8.3 |
| + P4, all | 57.1 | 10.4 | 3.1 | 5.9 | 31.2 | 4.1 | 8.2 |
| + P5 | 47.6 | 9.8 | 2.8 | 5.7 | 22.6 | 3.8 | 8.2 (5.1) |
| + P6 | 45.0 | 8.3 | 3.0 | 5.7 | 21.8 | 3.2 | 8.2 (5.2) |
| + P1 | 45.7 | 8.6 | 2.8 | 5.5 | 22.3 | 3.3 | 6.5 (3.5) |
| + P2 | 45.0 | 8.5 | 2.7 | 5.6 | 22.1 | 3.3 | 6.1 (3.6) |

Checks they passed: P5 verify mode 1,562,278 pieces the same, 0 different; P6 check mode 1,794,612 "unchanged" answers,
0 wrong; P1 and P2 frame comparison at noise level (mean difference 0.01-0.03 of 255); all steps together in heavy rain
look right. **Not tested with them:** the Deck, a Linux build, OpenGL, the compat (no AVX2) build, validation layers,
replay, Time Trial, pit stop, career, LAN, the menus beyond the way into a race.

## 6. The items

Line numbers are those of 2e72c0b; files without a folder are in `runtime/`.

### P0. Measuring tools first

`log_thread_cpu()` (`runtime/core.cpp:377`, called from `log_cpu_use()`, `hle_gcm.cpp:285`, on the render thread) lists
every thread of the system on Windows, 30-60 ms each time. Run it on a thread of its own:

```cpp
static void log_thread_cpu_now();              // today's body
void log_thread_cpu() {
    static std::atomic<bool> busy{false};
    if (busy.exchange(true)) return;
    std::thread([] { log_thread_cpu_now(); busy = false; }).detach();
}
```

Copy `pc_runs.py` and `deck_cycles.py` from the prototype folder to `tools/` (the first finds `dbg/` relative to its own
place: adjust), and the `radv/` tool without its modules.

**Done (2026-12-23).** `log_thread_cpu()` checks its switch, then lists the threads on a detached thread named "thread
report". `tools/pc_runs.py`, `tools/deck_cycles.py` and `tools/radv/` are in the repo; the scripts' geometry columns were
empty on main's logs (a second `geom hle:` line overwrote them) and work now. `tools/frame_ab_diff.py` (was `spec_diff.py`)
is the picture check for switches that alternate every frame; it needs a Python with numpy (`~/anaconda3/python`).
Main against main + P0, two runs each, 4 logical CPUs (5600G, RX 6600):

| | fps | p50 / p90 / p99 ms | 99th-percentile fps |
|---|---|---|---|
| dry, main | 50.6 | 19.6 / 24.7 / 32.5 | 32 |
| dry, + P0 | 50.1 | 20.0 / 24.7 / **30.6** | 33 |
| heavy rain, main | 38.2 | 25.9 / 32.2 / 46.2 | 22 |
| heavy rain, + P0 | 39.0 | 25.2 / 32.3 / **40.9** | 25 |

CPU and GPU ms per frame are the same within the noise. Not run on Linux yet. All runs called "base" below are main + P0,
so that their p99 can be compared.

### P1. Vulkan: fragment shaders specialised by draw state

**Why.** `translate_fp()` (`rsx_common.cpp:512`) writes one shader per fragment program that reads the RSX state from
uniforms for every pixel and every texture fetch: remap, sRGB flags, signed flag, anisotropy level (`u_remap`), surface
flip, depth format, texel scale, alpha test, sRGB output, fog mode, UI clamp. Compiled for the Deck's GPU (RADV, 171
program + state pairs of one race):

| per shader | generic | specialised |
|---|---|---|
| instructions, median (largest) | 1613 (9911) | 236 (1019) |
| branches, median | 128 | 0 |
| code size, median (largest) | 8.1 KB (50.6 KB) | 1.5 KB (6.2 KB) |
| vector ALU instructions | 784 | 186 |

Several shaders were larger than the GPU's 32 KB instruction cache. The Windows AMD driver shows the same picture
(294,795 -> 34,456 vector instructions over 160 shaders). RADV's throughput estimate weighted by GPU time: x0.73.

**What.** The state becomes specialization constants of the same SPIR-V module, so there is still one module per
program. The generic pipeline stays and draws until the specialised one is built.

1. Shader text, Vulkan only (`g_shader_vk`; OpenGL keeps its uniforms):

```glsl
layout(constant_id = 0) const int S_ON = 0;      // 0: generic, reads the uniforms as today
layout(constant_id = 1) const int S_STATE = 0;   // bit 0 alpha test, 1-3 its function, 4 sRGB output, 5-7 fog mode, 8 UI clamp
layout(constant_id = 2) const int S_U0 = 0;      // ... 17 = S_U15. Per texture unit: bits 0-22 u_remap, 23 flip,
                                                 // 24-28 u_tex_depth, 29 texel scale is not 1
int s_unit(int u) { return u == 0 ? S_U0 : /* ... */ S_U15; }
int un_remap(int u) { return S_ON != 0 ? s_unit(u) & 0x7FFFFF : int(u_remap[u]); }
bool un_flip(int u) { return S_ON != 0 ? (s_unit(u) & 0x800000) != 0 : u_tex_flip[u] > 0.5; }
int un_depth(int u) { return S_ON != 0 ? (s_unit(u) >> 24) & 31 : int(u_tex_depth[u]); }
vec2 un_scale(vec2 c, int u) { return S_ON != 0 && (s_unit(u) & 0x20000000) == 0 ? c : c * u_tex_scale[u]; }
// st_alpha(), st_func(), st_srgb(), st_fog(), st_clamp(): the same for the bits of S_STATE
```

   They replace the uniform reads in `tex_coord` (`:703`), `remap` (`:711`), `aniso_bias` (`:733`), `sample_unit_`
   (`:742`), `fog_value` (`:814`), the alpha test and the sRGB output. The alpha reference, fog parameters and scale
   values stay uniforms. In `remap()`, when `S_ON != 0`, decode only the channels whose bit is set; the generic branch
   keeps its `mix` with a mask.

2. `rsx_vk.cpp`: `make_pipeline()` (`:979`) takes a `VkSpecializationInfo*`. A variant is (program, topology class, 18
   words). In `draw()`, where the pipeline is bound (`:2219`), take the variant's pipeline when it is ready, else
   `p->pipe[cls]`.
3. The lookup must be nearly free. Building the 18 words for every draw cost 0.8 ms per frame. Same program, class,
   state floats and texture generation as the last draw -> last variant (`g_tex_gen` goes up where the texture
   parameters are worked out anew, `tr.ok = true`, `:2038`); else compare with the program's two last variants; only
   then hash and look in the map.

**The real version must also:**
- compare the whole key after the map lookup (the prototype trusts a 64-bit hash);
- keep a `variants.bin` next to `programs.bin`: one record per variant (vertex hash, fragment hash, class, state words),
  written like `db_record()` (`rsx_common.cpp:974`) and built on the loading screen in `precompile_programs()`
  (`rsx_vk.cpp:1117`) after the generic pipelines. Two fields depend on settings, so store the cause and apply the
  setting when reading. Anisotropy, bits 21-22: store what `aniso_remap_bits()` gives with `F1CE_ANISO=2`; on reading
  use 0 when anisotropy is not forced, else the larger of the stored level and the setting's. UI clamp: store "depth
  test off"; on reading use 0 at native resolution. A wrong guess costs one background build, never a wrong picture;
- ship and keep it like `programs.bin`: `launcher/options.cpp:1163` (`cleaned()`), `linux/AppRun:228`,
  `linux/make_appimage.py:237` and `:302`, and the release script `.claude/skills/f1ce-release/scripts/release.py:319`
  and `:367` (repo root). Fill it with hidden scripted runs: each track dry and in heavy rain, Time Trial, a replay, the
  menus;
- build at most two variants at a time during play (`start_workers()`, `rsx_vk.cpp:1030`, starts hardware threads - 2 of
  them: too many on a Deck in a race);
- have the switch `F1CE_VK_SPEC=0`, and `=2` to alternate generic and specialised frames for the picture check.

**Cost.** Build time per variant with RADV: 45 ms on one 5600G thread (generic 63 ms), ~70 ms on a Deck core (estimate).
The 171 of one race take 2-3 s on the Deck's loading screen, once. Windows AMD: 260-480 ms each when cold and busy, 0.2
ms from the driver's cache.

**Measured.** GPU 8.2 -> 6.5 ms per frame, main pass 5.1 -> 3.5; the motion blur pass 1.10 -> 0.74.

**Verify.** `F1CE_VK_SPEC=2` with `F1CE_DUMP_FRAMES`, `spec_diff.py` on the frames (mean difference near 0, mean
absolute difference not above that of two generic runs); 30 fps run through the menus, a race, a replay, the trophy
room; FW18 Time Trial for dark tones ([[f1ce-fw18-black-tyres]]). Watch the log for `rsx flip slow`: two early runs of
this prototype had stalls inside `flip()` (755 + 1344 ms; 231 + 378 ms; `logs/stall_spec3.log` and `stall_spec2.log` in
the prototype folder). The cause was not found and ~25 later runs were clean. The pipeline cache save was checked and is
not it.

**Done (2026-12-23).** As planned; the comment above `SpecWords` in `rsx_vk.cpp` has the layout of the words.
- `draw_pipeline()` picks the pipeline: last draw's variant, else one of the program's last two, else the map (whole key
  compared). In a race ~900 of 2,600 draws have another state than the draw before, only 4 per frame reach the map, and
  there are no more pipeline changes than before.
- Two maps: `g_variants` by the state as drawn, `g_spec_pipes` by the constants that follow from it, so states may share a
  pipeline. A resolution change in the game works the constants out again. (Anisotropy needs a restart anyway.)
- Variants have their own queue: two at a time during play, all workers on the loading screen.
- `variants.bin`: 96-byte records of causes, not settings; a damaged tail is cut off when loading. The launcher's shader
  cleaning, AppRun, `make_appimage.py` and the release script (outside git) treat it like `programs.bin`.
- Switches: `F1CE_VK_SPEC=0` off, `=2` every other frame; `F1CE_VK_SPEC_LIST=<file>` writes the input of `tools/radv`.
  Log line `perf variants:`. OpenGL's shader text is unchanged.

5600G, RX 6600, 1280x800, 4x MSAA. "Off" is the same exe with `F1CE_VK_SPEC=0`; base is main + P0. Means of 2 runs (4 CPUs
off / on in the dry: 3 alternating runs):

| | GPU ms | main pass ms | CPU ms per frame | fps, p99 ms |
|---|---|---|---|---|
| 8 CPUs, dry: base / off / on | 8.20 / 8.05 / **6.21** | 5.15 / - / **3.65** | 65.3 / 65.9 / 66.7 | 60 |
| 8 CPUs, heavy rain: base / off / on | 9.45 / 9.23 / **7.29** | 5.05 / - / **3.69** | 80.6 / 78.9 / 77.5 | 60 |
| 4 CPUs, dry: off / on | 8.00 / **6.20** | 5.21 / **3.65** | 67.1 / 67.3 | 50.7, 29.7 / 51.0, 30.0 |
| 4 CPUs, heavy rain: base / on | 10.08 / **7.46** | - | - | 39.0, 40.0 / 39.0, 37.7 |

GPU -23%, main pass -30%, no measurable CPU cost. (Base and heavy rain "on" differ by P2 and P3 too.) RADV for the Deck, on
the shaders as they are now, 342 variants: median 1613 -> 240 instructions, 128 -> 0 branches, 6 -> 0 shaders over 32 KB.

Loading screen, Windows AMD: with an empty driver cache 1,257 generic pipelines take 49 s (as on main when the shader text
changes). Without `variants.bin` the first race builds its variants two at a time and has them all ~25-30 s after the scene
appears. With it, that
first cold start takes 71 s instead (824 more pipelines, once per driver or shader text); every later start 0.5 s in all.

`variants.bin` now holds 843 draw states of 678 programs, all of them in the shipped `programs.bin`: 18 tracks dry and in
heavy rain with the cameras changed, Time Trial, a replay, the menus, the trophy room, a classic race. The last tracks
added ~15-30 each, so other scenes will still add a few; the game records them itself. It is in `build-win/shader_cache/`,
where the packaging scripts take it from.

Checked in the original 30 fps mode with the heap and stale-data checks on: no errors, no slow flips, 0 generic draws in a
dry race with 2x MSAA, a heavy rain race, the menus, the trophy room, a replay, and the anti-aliasing switched 4x -> 2x ->
8x from the pause menu (P2: 2.0 resolves throughout). Picture check (`=2`) at the noise level of runs without switching: dry
race, heavy rain, FW18 grid (tyres and dark tones), trophy room. The prototype's stalls inside `flip()` did not appear.
Not tested: the validation layers (no Vulkan SDK here), the no-AVX2 build, online play (it compiles), FW18 in Time Trial
itself (the classic race grid stood in; the Time Trial of a season car ran without errors), Linux beyond building, the
Deck. OpenGL ran one race: its shader text is unchanged (1972 of 1980 programs came from the existing binary cache).

**Found on the way, not changed (main has it too):** OpenGL's programs have their own entries in `programs.bin`, and there
are gaps. A heavy rain race at Silverstone with the shipped file compiled 190 programs inside one 24 s frame. OpenGL was
still the default on Windows then, so a few scripted OpenGL runs to fill the file would be worth it before a release.

### P2. Vulkan: resolve only what was drawn since the last resolve

**Why.** `resolve_ms()` (`rsx_vk.cpp:596`) resolves colour and depth of the 4x target whenever either is read. A race
frame has four such points: after the opaque scene both are needed; the two motion blur passes then read only the depth,
which nobody has written since; the last one, before the post chain, is needed. On the Deck one 4x colour + depth
resolve reads ~37 MB and "between passes" is 3.2 ms per frame. The 2026-12-10 study ([[f1ce-msaa-resolves]]) split
colour and depth but did not look at whether the depth had been written, so it found nothing. `logs/frame_trace.log` in
the prototype folder lists every pass of one frame.

**What.** Track the two halves separately.

```cpp
// Img:      u64 wseq = 0;                       depth images: g_write_seq of the last draw or clear that wrote them
// Surface:  bool ms_dc = false, ms_dd = false;  colour / depth drawn since they were resolved
//           u32 ms_depth_in = 0; u64 ms_depth_seq = 0;   the image that holds the last depth resolve, and g_write_seq then
bool resolve_ms(Surface& s, u32 want = 3) {      // 1: the colour is about to be read, 2: the depth
    if (!s.ms_color || !s.ms_dirty) return false;
    const bool rc = s.ms_dc;
    const bool rd = s.attached_depth && (s.ms_dd || s.ms_depth_in != s.attached_depth->id || s.attached_depth->wseq > s.ms_depth_seq);
    if (!(((want & 1) && rc) || ((want & 2) && rd))) return false;
    // ... as today, with: ri.colorAttachmentCount = rc ? 1 : 0; if (rd) ri.pDepthAttachment = &d;
    if (rc) s.ms_dc = false;
    if (rd) { s.ms_dd = false; s.ms_depth_in = s.attached_depth->id; s.ms_depth_seq = g_write_seq; }
    s.ms_dirty = s.ms_dc || s.ms_dd;
    return true;
}
```

- `resolve_for(tex)` (`:627`) passes `want` = 1 when `tex` is the surface's colour, 2 when it is its depth.
- `draw()` (`:2249`), when `ms_active`: `ms_dirty = true`; `ms_dc = true` if `reg(0x0324)` (colour mask); `ms_dd = true`
  if `(reg(0x0A74) & 1) && (reg(0x0A70) & 1)` (depth test and depth write). `clear()` (`:2257`): `mask & 0xF0` ->
  `ms_dc`, `mask & 3` -> `ms_dd`.
- Where `g_cur_depth->write_seq` is set (`:2251`, `:2296`) also set `g_cur_depth->tex->wseq`. This is the guard for
  another target drawing into the same depth image. It never fired in the tests; keep it.
- The places that reset `ms_active` / `ms_dirty` (`drop_rescaled_targets` `:1599`, `drop_msaa_images` `:1646`, twice
  there) reset all new fields.

**Measured.** 4 -> 2.0 resolves per frame, "between passes" 0.9-1.1 -> 0.6 ms, GPU 6.48 -> 6.14 ms. Deck estimate: -1.2
ms.
**Verify.** Frames with and without it alternating (as P1), MSAA 2x and 4x, the MSAA switch in the game, heavy rain.
Switch: `F1CE_VK_SPLIT_RESOLVE=0`.

**Done (2026-12-23).** As planned, in `resolve_ms()` (its comment has the reasons). `F1CE_VK_SPLIT_RESOLVE=0` resolves both
halves every time as main did, `=2` every other frame. New log line `perf msaa:` (resolves per frame by kind). When one half
is needed the other goes along if it is due. Base against base + P2 (5600G, RX 6600, 1280x800, 4x MSAA), means of 2 runs
at 8 logical CPUs:

| | resolves per frame | GPU ms | "between passes" ms |
|---|---|---|---|
| dry, base | 4 | 8.17 | 0.8-0.9 |
| dry, + P2 | **2.0** | 8.08 | **0.5-0.6** |
| heavy rain, base | 7 | 9.48 | 1.1-1.2 |
| heavy rain, + P2 | **5.0** | 9.45 | **0.7-0.8** |

"Between passes" gives the prototype's -0.3 to -0.4 ms. The whole frame shows less of it (the main pass measured 0.1 ms
longer, and the two heavy rain runs with P2 lie 0.4 ms apart: 9.24, 9.66). fps, CPU and percentiles did not change (4 CPUs: dry 50.7 -> 49.7, one run each; heavy rain 39.0 -> 39.1). The Deck has to show what it
is worth there.
Picture check (`=2`, 240 consecutive frames, dry and heavy rain): at noise level, mean difference +0.04 / +0.02 of 255. One
run had a single 97 ms wait inside `vkQueueSubmit` with a 104 ms gap on the GPU between two passes; it did not come back.

Checked in 30 fps mode with heap checks: MSAA 2x and 4x, heavy rain, and the switch 4x -> 2x -> 8x in the pause menu.

### P3. Rain droplets: 30 steps per second, then a native version

**Why.** In the rain the game starts the SPURS task `SpuRainDroplet` (ELF 0x100C3580) once per rendered frame: a scalar
simulation of the drops on the glass on a 512x286 grid, 6 million SPU instructions, 3.5-4.7 ms per run at 8 CPUs and
6-7.5 ms at 4. It is the only heavy SPU program without a native version. In 60 fps mode it also runs too often: the
movement step is hard-coded to 1/30 s (constant 0x3D088888 at LS 0x3F20 and 0x4020) and new drops are added per call, so
**in 60 fps mode the drops move twice as fast as in the original and twice as many are added per second.** Running it 30
times a second restores the original look and halves the cost.

**What, step 1.** Hook the function that starts it (0x64F3F0: waits for the last run, flips the buffer index, writes the
parameters, adds drops, starts the task). Skipped frames show the last droplet texture again.

```cpp
// tools/recomp.py HOOKS:   0x64F3F0: "rain_droplet_hook",   # hle_gfxopts.cpp      then: python tools/recomp.py
extern u32 g_ticks_per_frame_ea;               // loader.cpp: 0 in the original 30 fps mode
bool rain_droplet_hook(PPUContext&) {          // true = skip this frame's step
    static const bool on = !(getenv("F1CE_RAIN_30HZ") && atoi(getenv("F1CE_RAIN_30HZ")) == 0);
    if (!on || !g_ticks_per_frame_ea) return false;   // 30 fps mode: a step per frame, as the game does
    static u32 owed = 0;
    owed += ld32(g_ticks_per_frame_ea);        // 59.94 Hz game ticks this frame covers: 1 or 2 (pace_ticks)
    if (owed < 2) return true;
    owed = std::min(owed - 2, 1u);
    return false;
}
```

   The prototype simply skipped every second call; counting ticks also keeps 30 steps per second when the frame rate
   drops. The task's parameters need no change: word 0 is a speed, word 1 only the random seed, words 2 and 3 the buffer
   indices. ONLINE.BIN has its own copy of the function (its hooks: `recomp.py:1033`); find it by its code, or leave
   online as it is.

**What, step 2.** A native program for the task, first as generated code: an `Image` in `tools/spu_native_fn.py` like
`TC` (`:97`), code LS 0x3000-0x6760, entry 0x3010, main 0x5A30. Hot parts: the row loop 0x3E78-0x429C (it skips empty
cells one by one at 0x3E78-0x3EB4), the merge search 0x4040-0x4250, row conversion 0x3240, random numbers 0x63D0.
`raintask.txt` in the prototype folder is the disassembly. A hand-written loop that skips empty cells eight at a time
should get below 1 ms per run (estimate). State: 288 rows of 0xE00 bytes in main memory. Compare the state and both
textures with the SPU program for a few thousand runs.

**Measured (step 1, 4 CPUs, heavy rain, on top of the other steps).** 49.5 -> 53.4 fps, p99 34.4 -> 29.0 ms, CPU -5 ms
per frame.
**Verify.** Heavy rain in 30 fps mode (unchanged) and 60 fps mode. Ask the user for one look at the drops in 60 fps
mode, since their speed changes on purpose.

**Step 1 done (2026-12-23).** `rain_droplet_hook` in `hle_gfxopts.cpp`, `F1CE_RAIN_30HZ=0` turns it off. It counts game ticks
as above; the first call of a droplet object and calls while the game is paused go through without counting. ONLINE.BIN has
the same function at 0x6C5464 (118 of 124 instructions equal, the rest are table and field offsets), so it has the hook too
(`python tools/recomp.py online`). New log line `rain drops: 30.0 steps/s in 59.9 frames/s` (at 39 fps: 29.3 steps/s).
Heavy rain, on top of P2, means of 2 runs:

| | fps | p99 ms | CPU ms per frame |
|---|---|---|---|
| 4 CPUs, base | 39.0 | 39.0 | 90.5 |
| 4 CPUs, + P2 | 39.1 | 38.2 | 89.4 |
| 4 CPUs, + P2 + P3 | **39.6** | **36.5** | **88.5** |
| 8 CPUs, base | 59.9 | 18.5 | 81.3 |
| 8 CPUs, + P2 | 59.9 | 18.7 | 81.2 |
| 8 CPUs, + P2 + P3 | 59.7 | 20.2 (17.4 and 23.0) | **77.8** |

Less than the prototype's +8% fps, and it has to be: at 39 fps the game needs a step in three frames of four to keep 30
steps per second, while the prototype skipped every second one whatever the frame rate. The gain grows as the frame rate
nears 60 (-3.5 ms of CPU at 60 fps). In 30 fps mode the hook does nothing (heavy rain
race run, no errors). The user looked at the drops in 60 fps mode on
2026-12-23: good.

### P4. SPU workers: scheduler wake-ups and job grabs

Two parts, both in the way SPU workers find work.

**Why, wake-ups.** The game stores ready counts 14,750 times a second, but workers have only ~2,400 workload runs to
start. Every store wakes all idle workers (`line_written` on the ready-count line), and each of them takes the scheduler
lock `g_sp.m` in `spu_worker()` (`hle_spurs.cpp:367`), finds nothing and spins again.
**Why, grabs.** `geom_hle_run()` (`hle_geom.cpp:1185`) takes one queue entry per atomic update, skip entries included:
~130,000 jobs per second, 5-6 GETLLARs per job, all workers fighting for one cache line.

**What, scheduler.** An event count of its own instead of waiting on the guest line:

```cpp
std::atomic<u32> g_work_seq; std::atomic<int> g_sleepers, g_spinners;
// futex_wake(address, n): new in core.cpp next to futex_wake_all; Linux FUTEX_WAKE n, Windows n x WakeByAddressSingle
void wake_workers(u32 n) {                     // after the new ready count is visible (seq_cst fence before)
    if (!n) return;
    g_work_seq.fetch_add(1);
    n -= std::min<u32>(n, std::max(0, g_spinners.load()));
    futex_wake(&g_work_seq, std::min<u32>(n, std::max(0, g_sleepers.load())));
}
// a worker that finds nothing: at most one spins (30 us, looking with work_visible()), then
g_sleepers.fetch_add(1);
const u32 seq = g_work_seq.load();
if (!work_visible()) futex_wait(&g_work_seq, seq, timeout_ms);
g_sleepers.fetch_sub(1);
```

- `work_visible()` looks at the 16 ready bytes and the workloads' `running` counts without the lock, with the same three
  rules as the scheduler (a workload that never ran: a bit mask set in `cellSpursAddWorkload`). Only when it says yes
  does a worker take `g_sp.m` and choose as today. The choice itself does not change; rule 2 still needs ready > 0
  ([[f1ce-joblist-race-freeze]]).
- `cellSpursReadyCountStore` (`hle_spurs.cpp:716`) wakes min(ready, max_contention) - running workers, and only when the
  count rose. PUTLLC and PUTLLUC on that line (`spu.cpp:741`, `:762`) compare the 16 bytes before and after and do the
  same.
- The 200 us pause after 16 short runs does not apply to the geometry queues.
- **New, not in the prototype (power).** Sleeping workers still wake every 1 ms, 3,000-4,500 times a second. Only rule 2
  (join after 1 ms) needs a clock. Let one sleeper be the watcher with a 1 ms time-out while a workload runs with ready
  > 0 and running < max_contention; the others sleep 100 ms. Then a worker that picks a workload must pass the wake-up
  on: wake one more sleeper when work is still visible, or when a rule 2 case has no watcher. Without this two producers
  can count on the same spinner and the second workload waits for a time-out.

**What, grabs.** `grab_batch()` takes up to 4 jobs in one atomic update: walk the entries from the head; kind 1 = job,
take it; 3 = skip entry, pass; 0 = stop; anything else = wait entry, pass only when its counter halfword is 0. Store the
new head and top. The worker's halfword names its oldest unfinished job, as the job manager keeps it. Retry the whole
walk when the PUTLLC fails. For a job with counters, move the halfword to the next job held (or release it) before the
counters are decremented. Prefetch the descriptors of the batch and the next job's data, read the clock twice per batch,
ask `yield` only at the end of a batch. At most 5 x 4 = 20 jobs are open, the in-order window is 95.

- **New, not in the prototype (safety).** After the queue looked empty, today's code and the prototype set ready to 0
  and grab again. That second look may only peek: if there is an entry, restore ready and loop. Taking entries there can
  run into the next frame's list while main still builds it, the freeze of 2026-11-07.

**Measured.** CPU 64.5 -> 57.1 ms per frame, SPU workers 37.7 -> 31.2. Wake-ups ~1,050 per second. Grabs 0.26 -> 0.01
cores, 4 jobs and 8-9 entries per update, PUTLLCs 710,000 -> 238,000 per second.
**Verify.** 150 s races at 30 and 60 fps, `F1CE_CPUS=4` and 8, heavy rain, Time Trial load, the pause toggle at
Interlagos every 3 s (recipe in [[f1ce-joblist-race-freeze]]), pit stop, menus <-> race ten times. No `long run` /
watchdog lines, no frame over 300 ms after the start. Switches: `F1CE_SPURS_WAKE=0`, `F1CE_GEOM_BATCH=1`.

**Done (2026-12-23).** As planned, with these points:
- `pick_workload()` in `hle_spurs.cpp` is the scheduler's choice (rules 1-3 unchanged) and also the lock-free look
  (`work_visible()`): one function, so a worker cannot see work that the choice then refuses.
- The comment above `g_work_seq` says why no wake-up can get lost. Sleepers other than the watcher look every 20 ms, not
  100, as a safety net. Work found only that way is counted: `SPURS scheduler: ... 0 late` in the report (rule 2 cases are not
  counted: they come with time alone, and a sleeper may find one just before the watcher). If it ever is not 0, something writes the ready counts without a wake-up (PPU `stwcx.` on that line has no hook; the
  game does not seem to do it).
- `pass_on()` comes after `g_worker_wid` is set: main's wait for a frame list counts the workers inside it by that value.
- `grab_batch()` walks the queue in guest memory. The second look (`anything_left()`) takes nothing and does not count skip
  entries alone. New report line `geom grabs:`. `F1CE_GEOM_MERGE_LEAVE` is gone.
- Left out: the prefetch of the next job's vertex data (P5 replaces that path).

Step 1's build against + P4 (5600G, RX 6600), means of 2 alternating runs:

| | fps | p50 / p90 / p99 ms | CPU ms per frame | SPU workers |
|---|---|---|---|---|
| 8 CPUs, dry: before | 59.9 | 16.7 / 16.9 / 17.5 | 65.3 | 38.3 |
| scheduler only (`F1CE_GEOM_BATCH=1`) | 59.9 | 16.7 / 16.9 / 17.4 | 62.0 | 35.7 |
| all | 59.9 | 16.7 / 16.9 / 17.4 | **58.5** | **32.4** |
| 4 CPUs, dry: before | 50.4 | 20.0 / 24.3 / 29.2 | 66.7 | 39.0 |
| all | **54.5** | 18.3 / 22.1 / **27.2** | 62.0 | 35.3 |
| 4 CPUs, heavy rain: before | 38.6 | 26.1 / 31.1 / 37.0 | 88.9 | 51.6 |
| all | **43.0** | 23.2 / 28.5 / **34.9** | 80.5 | 44.5 |

Wake-ups ~1,440 per second in the dry; 4.0 jobs and ~9 entries per update; grabs 0.21 -> 0.01 cores; PUTLLCs 711,000 ->
240,000 per second, failed ones 227,000 -> 4,900.

Freeze checks (PC, Vulkan). No freeze, no `long run` / `still busy` line in any of them:
- Interlagos with the pause toggle every 3 s, 155-180 s each: 30 fps mode with 4 and 8 CPUs, 60 fps mode with 4.
- 150 s races: heavy rain at 30 fps with 4 CPUs, dry at 60 fps with 4, heavy rain at 60 fps with 8. No frame over 300 ms.
- Time Trial load at Monaco, Spain and Brazil; ten times race -> menus -> race; a full 10% race at Silverstone with pit
  stops to the finish (13 minutes, 60 fps mode).
- Audio underruns in the pause test at 4 CPUs, 60 fps mode: 338 / 304 before, 78 / 18 with P4.

The 13-minute race had frames of 320-630 ms at 94, 128 and 172 s. **They come from the PC, not from P4:** the race was
repeated four times (205 s, new and old way in turn) next to a small program that only sleeps 10 ms and logs when it wakes
late. Both P4 races were clean. An old-way race had frames of 354 and 614 ms, and the other program stood still for 387 and
584 ms at the same moments. Photoshop was open and busy (~1.5 cores) at both. Repeat such a run with
`out/phase3_exe/stallprobe.py` before blaming the code; `geom hle: jobs ... took N ms` lines appear in a stall of the PC too.

Not tested: a Linux run (the Linux build compiles, its `FUTEX_WAKE` path has not run yet: Deck test 2), the build without
AVX2 (not built), online play (`f1ce_online` compiles).

### P5. Covered geometry pieces straight from guest memory

**Why.** 98.4% of the geometry jobs have one fixed shape (`GEOMETRY_JOB.md`, "Native job"). Today their data goes from
guest memory through a gather list into a local store, is transformed and culled natively (`geom_nj_kept`,
`geom_native_job.cpp:55`), and the rest of the job's program then runs in the local store to write the result. All a
piece leaves in main memory is index data, one command block and its completion record. Those can be computed from guest
memory directly.

**What.** In `Pool::run_job()` (`hle_geom.cpp:780`), before anything else: recognise the job, run the kernel, write the
result. Anything unexpected goes down today's path. Reference: `3_C2_direct_pieces.patch` (the new file
`runtime/geom_direct.cpp` is added to `CMakeLists.txt`).

*Recognise.* Queue entry word 0 = 0x00300001, and a descriptor of these 12 words:

    00000200 103C0100 00000220 58200100 3B00A400 100A1280 [w6] [list] 00000600 00000003 00000A00 00000000

where `w6 & 0x1FFFF` = 0x0C420 (bit 17 is free) and `(w6 >> 18) * 2` = number of list entries (6-16). The list (at
`list & ~15`) holds `size, address` pairs that lie back to back in the job's set-1 buffer; sizes and addresses are
multiples of 16, entries of size 0 are skipped, the first three are 0x100 (commands), 0x30 (parameters), 0x70
(constants). Walk the command stream (big-endian halfwords from the second one on, op in the high byte, lengths as in
`hle_geom.cpp`'s `shape_count`) and accept only ops 4 6 8 9 12 14 [15] 30 35 37 0: op 6 = vertex count, op 9 = position
offset (mask must be 1), op 12 = triangle offset and count (<= 5000), op 14 = constants, op 15 = matrix (missing in
~36%). Operands are offsets into set 1: map them to guest addresses; a range that crosses list entries must be
contiguous in guest memory.

*Kernel.* Same operations in the same order as `geom_nj_kept`, so the result is the same bit for bit. Faster because:
positions are read 8 at a time straight from the big-endian float3 data; the SPU's saturation steps are left out in a
first pass (valid when every |x|, |y| stays below 1e15, else the exact pass runs); the near-plane test is skipped when
no vertex is near; the cull is 8 wide and kept triangles are written branch-free. Flush-to-zero must be on, as it is in
the worker. 1.94 -> 1.28 us per job.

*Result.* Parameter block (big-endian words): +16 ring line, +20 offset base, +24 in-order line `B`, +28 kick value, +32
address and +36 size of the command block (0x30-0x80), +40 / +44 zero.
1. Ring space: `6 * round_up(kept, 8)` bytes rounded up to 128, taken under `atomic_lock(line)` with `line_written`. No
   room: return to today's path before anything was written.
2. Copy the kept indices, then write the command block: SET_INDEX_ARRAY (0x0008181C), begin (0x00041808, 5),
   DRAW_INDEX_ARRAY chunks of up to 256 with the first one aligned, end, zeros to the block's end. A piece with nothing
   kept gets zeros only.
3. Completion, the same protocol as `complete()` in `geom_op0.cpp`. Six records at B + 128 + 16 * SPU say which jobs are
   done: word 0 = base index, bytes 4-15 = a mask of the 96 jobs from there, first job in the top bit. Merge all six
   (highest base, masks shifted to it, whole done bytes move the base on), add this job, and write the result only to
   this SPU's record. Then:
   - next in order and the line is free (+0 = 0): under `atomic_lock(B)` take the line (+0 = -1) and read kick address
     (+32), list end (+48) and final value (+52); write the record; store the kick value, or the final value for the
     list's last job (`st32`, then `guest_written`); under the lock set +16 = index, then +0 = 0;
   - otherwise, less than 64 past the last kick (+16) and not the list's last job: write only the record, a later job
     kicks;
   - otherwise it has to wait: see 4. Nothing has been written yet.
4. Park a waiting completion in a small queue of this worker, oldest first, and try again after each job. Flush the
   queue completely before a job that takes today's path, before `leave()`, before yielding, and when no job is left.
   While something is parked the worker's halfword names the oldest parked job.

**Measured.** With P4: CPU 57.1 -> 47.6 ms per frame, SPU workers 31.2 -> 22.6. Geometry 1.26 -> 0.46 cores at
126,000-129,000 jobs/s. Per 5 s ~600,000 direct, 8,000-13,000 not covered, 17,000-99,000 parked. Parking alone saves ~2
ms of waiting per frame.
**The real version must also:** keep today's path for the compat build (no AVX2 / FMA); keep a verify mode
(`F1CE_GEOM_DIRECT=2`: today's path runs for real, its puts are compared with the direct result) next to `=0`; move the
layout above into `GEOMETRY_JOB.md`.
**Verify.** Verify mode on three tracks, dry and rain, 30 and 60 fps: 0 different. The offline kernel test
(`kernel/build.sh`). Then the P4 runs.

**Done (2026-12-23).** `runtime/geom_direct.cpp` / `.h`, called from `Pool::run_job()`; layout and protocol are in
`GEOMETRY_JOB.md`, "Straight from guest memory". `F1CE_GEOM_DIRECT`: 1 default, 0 off, 2 check mode. Different from the
prototype:
- The parser also declines a misaligned ring or in-order line and a command block that would not fit its slot. None of
  the runs met one.
- The scratch buffers belong to the worker's `Pool`, not to every thread of the process.
- `grab_batch()` writes the oldest parked job into the worker's halfword; the one-entry grab (`F1CE_GEOM_BATCH=1`)
  empties the parked queue first.
- The debug switches that look into the local store turn the direct path off (list at `g_direct` in `hle_geom.cpp`).
- No prefetch of the next job's data. Not tried.

P4 against + P5 (5600G, RX 6600), means of 2 alternating runs:

| | fps | p50 / p90 / p99 ms | CPU ms per frame | SPU workers |
|---|---|---|---|---|
| 8 CPUs, dry: P4 | 59.9 | 16.7 / 16.9 / 17.8 | 57.4 | 31.9 |
| + P5 | 59.9 | 16.7 / 16.9 / 17.5 | **47.0** | **22.1** |
| 4 CPUs, dry: P4 | 52.8 | 18.5 / 24.0 / 32.7 | 64.4 | 36.4 |
| + P5 | **58.3** | 16.9 / 18.7 / **23.5** | 51.6 | 25.4 |
| 4 CPUs, heavy rain: P4 | 42.3 | 23.6 / 28.6 / 35.2 | 81.7 | 46.2 |
| + P5 | **49.2** | 20.4 / 23.3 / **27.9** | 65.9 | 33.0 |

8.2 -> 4.0 us per job, 1.1 -> 0.53 cores at 8 CPUs. 122,000 direct jobs per second, 2,200 in the local store (none for a full
ring), ~15,000 parked.

Checks: check mode on Silverstone, Monaco and Interlagos, dry and heavy rain, 30 and 60 fps mode (12 runs): 56.9 million
pieces the same, 0 different. Offline: 0 of 2566 captured jobs different, cull 1.94 -> 1.24 us; the completion with 2, 5 and
6 threads over 3,300 lists: no early, backward or missing kick (check mode does not cover the completion, so run
`stress.cpp` again after any change to it).

Freeze checks, P4's list again plus a 60 fps race with every car at detail level 0: pause toggle (3 runs), 150 s races (3),
Time Trial load (3 tracks), ten times race -> menus -> race, a full 10% race with a pit stop to the finish. 12 runs, 45 minutes:
no frame over 300 ms in the race, no stall line, 0 late wake-ups. Pictures of the long race and the menus look complete.

Not tested: a run on Linux / the Deck (it compiles; Deck test 2), online play (compiles), the build without AVX2 (compiles,
keeps the local store path), OpenGL (the renderer does not see the difference).

**Later in the same place.** (a) A cheap reject before the kernel, from a cached bounding box per piece plus normal
cone: catches 568 of the 711 empty pieces and ~20% of the triangles. (b) Write little-endian indices with their known
vertex range into a buffer the renderer uses directly: saves the conversion in `convert_indices()` (3.5% of the render
thread).

### P6. Write tracking instead of hashing

Replaces W15. **Why.** The renderer finds changed vertex, index and texture memory by hashing it every frame: 9.8 MB of
vertex and 1.4 MB of texture data per frame, 1.5 ms of the render thread on the PC. Large regions are only sampled,
which has missed changes before ([[f1ce-ui-flash-sparse-check]]).

**What.** Let the MMU report writes. A version number per 4 KB guest page (`std::atomic<u32> ver[1 << 20]`): odd =
watched, the page is read-only; even = open.
- `arm(ea, n)`: under a spin lock, version + 1 and read-only for each page that is open; the caller hashes the region
  afterwards and keeps `watch = sum(ea, n)`. Refuse regions with a page that has faulted 4 times.
- `sum(ea, n)`: 0 when a page is not watched, else the sum of the versions. `watch != 0 && watch == sum(...)` = nothing
  was stored since that hash.
- `on_fault(ea)`, first thing in the fault handler (Windows `core.cpp:715`) for write faults inside guest memory:
  version 0 -> a real fault, go on as today; even -> another thread opened the page, retry; odd -> version + 1, then
  make the page writable, retry.
- `open(ea, n)` before a system call writes into guest memory: the kernel does not fault, it returns an error.
- Used by the vertex regions (`setup_attrs_gpu`, `rsx_draw_shared.inl:137`), index regions (`gather_indices`, `:321`)
  and `upload_texture` (`rsx_vk.cpp:1368`; the same in `rsx_gl.cpp`). Armed after 120 unchanged frames, at most 64
  regions per frame, a refused region asks again after 600 frames, `watch = 0` when a region is loaded again. Not for
  fragment programs: w0 rewrites them all the time.

**The real version must also:**
- find **every** place where the host writes guest memory through a system call. The prototype covers `fs.cpp:160` only.
  Check `hle_net.cpp` (recv), save data, `ReadFile` / `fread` / `read` into `gmem()`, and SDL or decoder calls that get
  a guest pointer. A missed one shows as a failed read;
- do the same in the Linux handler (`core.cpp:730`): address from `si_addr`, write bit = bit 1 of
  `uc_mcontext.gregs[REG_ERR]`. A protection change splits the memory mapping: count the areas against
  `vm.max_map_count` and treat ENOMEM as a refusal. If arming costs too much on the Deck, lower the 64 per frame;
- keep the check mode (`F1CE_WRITE_TRACK=2`: every "unchanged" answer is confirmed with a full hash) and the switch
  `=0`.

**Measured.** CPU 47.6 -> 45.0 ms per frame, render thread 9.8 -> 8.3. Hashed data 11.2 -> 2.4 MB per frame.
~1,200-1,350 faults in a whole run (9-28 per 5 s while racing), ~28,500 pages watched.
**Verify.** Check mode over a dry and a rain race, a track change, replay, livery change, the save dialog: 0 wrong.
Loading times unchanged.

**Done (2026-12-23).** `runtime/write_watch.cpp` / `.h`, one `ww::Watch` beside the hash of each vertex region, index region
and texture, in both renderers. `F1CE_WRITE_WATCH`: 1 default, 0 off, 2 check mode; `F1CE_WRITE_WATCH_BUDGET` = regions per
frame (64). Report line `write watch:`. Different from the prototype:
- `HostWrite` around the file read in `fs.cpp` keeps its pages open **until the read ends**. The prototype only opened them
  before it, so the renderer could close one again in the middle. It is the only place where the system writes guest
  memory: sockets and save data go through host buffers. A new one needs the same guard (without it all 353 reads of the
  stress test came back short).
- A page is refused after 4 faults, but forgiven after 20 quiet seconds. The prototype refused it for ever, and loading a few
  tracks would have worn the feature out.
- When the watch says "written", the region is hashed in full in that frame, not by the sparse words. The hash after arming is
  always a fresh one (vertex attributes remember hashes within a draw).
- Committing or handing out guest memory opens its pages first.
- Linux: the handler looks at the write bit; the borders between open and read-only pages are counted against a third of
  `vm.max_map_count`; when a protection change fails, the whole read-only run is opened, which needs no new mapping.

P5 against + P6 (5600G, RX 6600), means of 2 alternating runs:

| | fps | p50 / p90 / p99 ms | CPU ms per frame | render thread |
|---|---|---|---|---|
| 8 CPUs, dry: P5 | 59.9 | 16.7 / 17.0 / 17.5 | 47.8 | 9.9 |
| + P6 | 59.9 | 16.7 / 17.0 / 17.5 | **44.5** | **8.3** |
| 4 CPUs, dry: P5 | 59.4 | 16.7 / 18.2 / 22.2 | 50.4 | 10.8 |
| + P6 | **59.9** | 16.7 / 17.4 / **20.6** | 49.6 | 9.6 |
| 4 CPUs, heavy rain: P5 | 49.7 | 20.2 / 23.0 / 27.3 | 65.3 | 11.6 |
| + P6 | **52.9** | 19.0 / 21.7 / **26.2** | 62.6 | 10.8 |

Hashed data 10.8 -> 2.5 MB per frame, ~27,000 pages watched in ~570 runs, 80-280 faults per 5 s while racing.

Checks: check mode in seven Vulkan runs (Silverstone, Monaco, Interlagos, Barcelona; dry, heavy rain, 30 and 60 fps; Time Trial;
replay; four times race -> menu -> other driver, team and track): 21 million answers, 0 wrong. A stress test of the module
(`out/phase3_exe/watch_test/`: four writers, file reads, regions that share pages) on Windows and on Linux (WSL): 0 wrong, no
lost store, no short read.
OpenGL check mode: 1.8 million answers, 0 wrong. Loading to the first 3D scene unchanged (13.3-13.5 s).

Freeze checks: pause toggle at 60 fps with 4 CPUs, heavy rain at 30 fps with 4 CPUs, a 60 fps race with every car at detail level 0,
a full 10% race with a pit stop (13 minutes): no frame over 300 ms in the race, no stall line, no failed protection call.

Not tested: a run of the game on Linux / the Deck (the module alone did, in WSL). There `mprotect` may cost more and split
huge pages: compare `F1CE_WRITE_WATCH=0` in Deck test 3 and lower the budget if arming shows. The build without AVX2 and
online play compile, not run. The save dialog was not opened (its data goes through host buffers).
An OpenGL run with an empty program cache compiles 1,262 programs first and needs more than 100 s: warm it up before a check.

### P7. A physical core for the render thread on Linux

**Why.** `place_thread()` (`core.cpp:1076`) does nothing on Linux and needs 12 logical processors on Windows. On the
Deck the 5 SPU workers share cores with the render thread, whose SMT sibling is then busy. **Measured** on the PC with 8
logical CPUs (affinity set from outside, code of main): render thread 10.9 -> 9.3 ms per frame. p99 did not improve in
that single run (18.6 against 17.5 ms), so this needs the Deck to decide, and P4-P6 first: they cut the SPU work from ~3
cores to ~2, which then fits on three.

**What.** Linux: read `/sys/devices/system/cpu/cpu*/topology/thread_siblings_list`; with at least 4 physical cores keep
the SPU workers, the pipeline threads and the SPURS task threads off one core (`sched_setaffinity` with the thread id).
Leave the render thread itself free: when it was pinned hard on Windows it sometimes did not run for 10-30 ms (comment
above `place_thread`). Variant to compare: main on that core's second logical processor. Respect a mask that is already
set (`F1CE_CPUS`, a user's `taskset`). Same for Windows with 8 logical processors. `F1CE_PIN=0` turns it off.
**Verify.** Deck, three alternating pairs: render thread ms, p99, W.

**Written (2026-12-24): off by default outside 12+ CPU Windows, because it no longer gains on the PC.** `runtime/thread_place.cpp`
reads the real cores (Windows: `GetLogicalProcessorInformationEx`; Linux: sysfs), inside the process's own mask, and picks the last
of the fast cores. `F1CE_PIN`: 0 off; 5 one core free of SPU workers, tasks and pipeline threads, renderer free; 3 the same with
the renderer bound to both processors of that core; 4 also every other thread off it; 2 main shares the core; 1 main has its own.
Log lines `threads:` (the plan, and how often the renderer is on its core at the flip).

PC (5600G), P6 + P7 build, 60 fps held, means of 2 alternating runs, ms per frame:

| | render thread | main | all threads | p99 ms |
|---|---|---|---|---|
| 8 CPUs dry: off (4 runs) | **8.2** | 5.3 | **44.5** | 17.6 |
| renderer free (5) | 8.8 | 5.8 | 47.6 | 17.6 |
| main shares the core (2) | 8.8 | 5.9 | 46.8 | 17.4 |
| renderer bound (3) | 8.7 | 5.9 | 46.6 | 17.4 |
| bound, all others off (4) | 8.9 | 6.1 | 47.2 | 17.4 |
| 8 CPUs heavy rain: off / 3 / 4 | 10.3 / 10.3 / 10.7 | 6.2 / 6.7 / 6.6 | 55.8 / 56.2 / 57.6 | 17.7 / 17.6 / 17.8 |
| 12 CPUs dry: off / default / 3 | 7.6 / 7.9 / 7.9 | 5.0 / 5.1 / 5.3 | 42.0 / 42.1 / 41.8 | 17.5 / 17.5 / 17.5 |

- The -15% was measured on main's code. Likely reason it is gone (not proven): P4-P6 took ~40% of the SPU work away, so the
  renderer's core has little competition, and the workers squeezed onto three cores now cost more.
- With the renderer left free it was on the free core in only 20-45% of the frames, in spite of the ideal processor.
- The placement Windows has had with 12+ CPUs shows no gain here either (0.3 ms the wrong way, close to the noise). Left on as it
  was; removing it is a decision of its own. What did change there: tasks and pipeline threads keep off the core too, and on a
  processor with two kinds of core a fast one is taken (before: the last two logical processors, slow ones). Not tested on such a processor.
- These PC runs are not CPU-bound, the Deck is: that is why Deck test 4 still asks. It said +1-2% for `F1CE_PIN=5`.
- **Decision (user, 2026-12-24):** keep it, not tied to the Deck, because other machines with few cores may gain too. Defaults unchanged
  (on with 12+ CPUs on Windows, else `F1CE_PIN=5`); a wider default needs a measurement on another 4-core machine.

Checks: masks in every mode on Linux (WSL, `out/phase3_exe/place_test/`), also under `taskset` and for child threads.
Game runs with 8 CPUs, no stall lines, no frame over 300 ms: dry 30 fps mode (default), heavy rain 30 fps mode and pause toggle at
60 fps (both with `F1CE_PIN=3`). A first start of a new exe name spends over a minute building Vulkan pipelines (P6 the same).

**The OpenGL start-up crash seen once here is explained and fixed (2026-12-24), it was not P7.** The game's frame end (0x4EEE18) waits for
the RSX's reference for at most 4 s, then goes on. Our throttle held main inside that wait, so after a stall of more than ~8 s the
game gave up twice and rewrote the list the RSX was about to run: "unmapped IO offset". Now the sleep in that wait returns only
when the reference has arrived (at most 15 s; `lv2.cpp`, `F1CE_REF_WAIT_LIMIT=1` = as before; f1ce_online: 0x4AA2F4, builds, not
run). `F1CE_RSX_STALL_TEST=1` + `out/phase3_exe/stall_test.py`: old way 228 of the list's first 256 words rewritten before they ran, on
OpenGL and Vulkan; new way the game has not begun to write. The crash itself was not provoked. 7 runs each at 4 CPUs: same speed; two of
the new ones had a burst of 80-300 ms frames while SPU workers stood still together (the PC, not the wait: none in the 8 runs after).
Not run: the builds without AVX2 (not rebuilt), online play (compiles).

### P8. w0 and the audio jobs without the job manager

**Why.** After P4-P6 the SPU workers need ~23 ms per PC frame: geometry 37%, w0's jobs 18%, **the job manager 15%**,
audio jobs (0x100A0880) 9%, other SPU code 9%, the worker loop 9%. The job manager (policy module, `spu_pm.cpp` and its
generated code) only serves w0 and the audio workloads by now: 3.5 ms per frame, 4.4 in heavy rain.
**What.** Do for these queues what `hle_geom.cpp` did for w1 / w2: the worker takes the job itself (P4's grab), copies
its inputs into a private local store, runs the job's generated code and writes the outputs. What a job gets from the
job manager is listed in `GEOMETRY_JOB.md` ("Without the policy module") and `spu_pm.cpp`. New compared with geometry:
outputs written back by the manager after the job (its output modes), and the next job's inputs loaded while one runs.
Start with the audio jobs (small, one shape), then w0. Keep the "taken jobs" list that main's waits check
([[f1ce-joblist-race-freeze]]).
**Expected.** -2.5 to -3 ms per PC frame (estimate). **Verify.** As P4, plus sound: engines, commentary, music, pit
radio.

### P9. Skinned pieces straight from guest memory

~30 jobs per frame (drivers, crew, ops 9[3] / 9[7] 23 24 32 40) take 65-106 us each: 2.2 ms per PC frame, more in a pit
stop. They have native handlers that work in the local store (`geom_skin_job.cpp`, formats in `GEOMETRY_JOB.md`,
"Skinned pieces"). Use P5's reader and completion with an 8-wide skinning loop. Expected -1.5 ms (estimate). Check with
the existing run-twice harness (`F1CE_GEOM_NJ=2`).

### P10. SPURS task start (was W14)

**Written 2026-12-24** (`load_task_image()`, `hle_spurs.cpp`; `F1CE_TASK_LOAD=0` = as before). Nearly all tasks of a race are
the TerrainCollider (ELF 0x10082500; 0x100C3580 starts only now and then): code 03000-1358f, data and bss 13600-2188f, then its heap up to ~3997f, stack at the
end. A start now restores the writable segments plus every line once found changed outside them (stack, kernel area), looks
at one eighth of the rest in turn, and leaves the heap alone: no segment covers it, a console never clears it either.
- Reload 36-43 -> ~11 us per start at the race start.
- Race-start frame: P13 build against this one, 4 CPUs, heavy rain, 2 pairs: 126 / 132 -> 119 / 120 ms. Same exe with
  `F1CE_TASK_LOAD=0` against 1, 2 pairs: 4 CPUs 128 -> 110 ms, 8 CPUs 89 -> 82 ms (single frames scatter by ~10 ms).
- Average fps at 4 CPUs in heavy rain unchanged within the noise (58.3 -> 58.7).
- Checks at 30 fps: `F1CE_TASK_LOAD=2` over 25,000 starts at Monaco in heavy rain (no line outside the list after the first 100 starts);
  `=4` fills the heap with garbage before every start: Silverstone in heavy rain, all 22 cars cover the same distance as before
  (mean 1392 m, before 1388-1392 m, 30 s after the start). The time of the start lights varies by itself (27-29 s).

**What the race-start frame is made of** (4 CPUs, ~115 ms, ~800 tasks in ~265 batches): main waits ~67 ms for the tasks, their run time
is spread evenly over the generated code (no hot spot; DMA copies 12%); ~47 ms are main's own physics.
**Tried, no gain:** idle task threads and main polling instead of sleeping during such a burst (4 CPUs: 110 -> 154 ms, 8 CPUs:
no gain); floating-point registers as locals in recomp.py (W6: generated and running, main's part of the frame 46.5 -> 47.4 ms).
A clearly shorter frame needs a hand-written TerrainCollider or fewer settling ticks, which is the game's own logic.

### P11. Lookups in `draw()`

After P6 the render thread is busy 8.2 ms per PC frame: 27% own code of `draw()`, 38% driver and system. In `draw()` the
time goes to cache misses: the `g_raw_lookup` slot (7%), the `RawRegion` node behind it (7%), `g_fp_memo` (6.5%), the
comparison `last_fc != fp_consts` (4%, float by float: use `memcmp`), the chains of `g_raw_regions` (5-6%). Put the
fields a draw needs (key, hash, watch, offset, first, count, checked frame) into one 64-byte entry of a flat table
instead of map nodes, and prefetch the next draw's entries. The parse thread is idle ~80% of the time and sees each
draw's registers first, so it can work out keys and prefetch. Remove the allocations per frame (`operator new` 2.4%).
Expected -0.6 to -1 ms (estimate). Do it after P6, which changes the same structures.

**Written 2026-12-24** (`F1CE_DRAW_FAST=0` turns it off, `=2` works every remembered answer out again and compares). A
new profile and counters showed other causes than the text above. Per frame in heavy rain (~3050 draws):

- ~540 draws hashed their fragment program again, all from collisions: `g_fp_memo` had one entry for each of 4096 sets,
  a race uses 5000-12000 program addresses. Now 4 entries per set, and the bytes to compare with are kept once per
  program instead of once per address, so they stay in the cache (`fp_memo_find`, both renderers).
- ~1900 vertex program hashes, two thirds with the same result as before. Known programs are compared (`vp_hash`, both).
- `RawRegion` stayed in its map, but each draw works out its regions first (`plan_attrs`), prefetches the lookup slots and
  then the regions; what a draw reads of a checked region is in its first 64 bytes (`setup_attrs_gpu` and the lookups:
  ~10% of our samples -> ~4%). Whole attribute sets are not worth reusing: only 22% of the draws repeat the registers.
- Vulkan only: a direct program cache, vertex textures looked up once a frame, no new copy for unchanged constants.

Means of 3 alternating pairs, Silverstone, 60 fps mode, P7 build against P11:

| | render thread ms, before | after | fps before | after |
|---|---|---|---|---|
| 8 CPUs, dry | 8.7 | **7.9** | 59.9 | 59.9 |
| 8 CPUs, heavy rain | 10.4 | **9.5** | 59.9 | 59.9 |
| 4 CPUs, dry | 10.1 | **8.8** | 59.8 | 59.9 |
| 4 CPUs, heavy rain | 10.3 | 10.1 | 52.0 | **55.0** |

Check mode at 30 fps in heavy rain: 144 million answers under Vulkan, 226 million under OpenGL, none wrong, no stale data. The
speed under OpenGL was not measured, and nothing on the Deck. `F1CE_DRAW_FAST=0` was slower than the P7 build in one test (11.2 against
10.4 ms), so compare with an older build, not with the switch. Left in the profile: the comparison of the fragment
programs (~6%, waiting for guest memory; the parse thread could prefetch it), index conversion and region hashes (~5% each).

### P12. The slow frames that remain

In order of what a player notices:
1. **Race start:** one frame of ~125 ms at 4 CPUs (Deck 235-243 ms today) and one of ~50 ms. Parts: the TerrainCollider
   burst (P10) and main's own physics (~40%, fns 0x115A24, 0x11D66C, 0x11C150). W6 (floating-point registers as locals)
   and W7 (no `g_base` reload) in part 2 aim at exactly this code; W6 was tried on
   2026-12-24 and gave nothing (P10).
2. **Pipelines built during play:** P1's `variants.bin`.
3. **Work on the render thread that belongs elsewhere (written 2026-12-24):** log lines go to a queue and a thread of their
   own writes them (errors at once, warnings within ~10 ms, others within ~250 ms; `F1CE_LOG_SYNC=1` = every line at once). The
   pipeline cache file is written at most once a minute during play. No effect measured: the PC's disk never hiccuped.
4. **Loading and grid frames** of 70-90 ms: not during play, leave them.

### P13. Leaner Vulkan frame

**Written 2026-12-24.** Measured first (heavy rain, PC): the ideas listed below were not where the time went. Changes:

- **Occlusion reports** (~0.5 ms a frame, the largest part): every report kept a copy of the list of all queries since
  the last clear (~680 reports, ~1100 queries a frame, up to 298 queries in one list). Queries of a report are
  consecutive, so it keeps the first and last id and takes the difference of two running totals. The PPU is told once per
  batch. `F1CE_ZPASS_SPANS=1`: the lists; `=2`: both, compared. OpenGL still has the lists (`rsx_gl.cpp`, `Pending::spans`).
- **Query results** (AMD on Windows: slow memory, 0.25 us per count, ~19 us per timestamp read): copied by the GPU to
  cached memory where the first direct reads take over 0.1 us each. `F1CE_VK_QUERY_COPY=0/1/2`. Timestamps at every pass
  only in one frame of 13 (`F1CE_GPU_STAMPS=1`: all), so `perf gpu passes` lines are now samples.
- **Clears**: 16 of 17 a frame open their pass and cover it: now its load operation (`F1CE_VK_LOAD_CLEAR=0`: off). No
  measurable gain on the PC (GPU 5.4 ms either way).
- New log lines `perf clears:` and `perf flip:`. The host profiler's stack mode no longer crashes in driver code.

Means of 3 alternating pairs, Silverstone, 60 fps mode, P11 build against P13, faster in all 12 pairs:

| | render thread ms, before | after | fps before | after |
|---|---|---|---|---|
| 8 CPUs, dry | 7.8 | **7.1** | 59.9 | 59.9 |
| 8 CPUs, heavy rain | 9.2 | **8.5** | 59.9 | 59.9 |
| 4 CPUs, dry | 9.1 | **8.4** | 59.6 | 59.9 |
| 4 CPUs, heavy rain | 9.9 | **8.9** | 55.5 | **57.9** |

The PPU's wait for reports in heavy rain fell from ~0.35 to ~0.03 ms per flip. Checked at 30 fps in heavy rain: 680,000 reports
and 1 million counts, none wrong. On the Deck, together with P11 (**Deck test 5**, section 7): heavy rain 48.9 -> 55.4 fps, dry 58.4 -> 59.8.

Left: queue submission, acquire and present take ~0.5 ms a frame on the PC's render thread; a submission thread could take
them. OpenGL test runs in 30 fps mode held only 24 fps (main too): vsync swaps of a hidden window
wait ~30 ms in the AMD driver. With vsync off they hold 30.0, a shown window does with vsync too; hidden runs now turn it off.

The ideas as first listed, apart from the clears not done:

- Presenting at 1280x800 copies the frame to `g_present_img` and then draws it with a gamma function (`present_pass()`,
  `rsx_vk.cpp:2705`). When no mip level is needed, sample the surface directly and leave the `pow` out at gamma 1.
- Clears use `vkCmdClearAttachments` inside a pass that loads the old content. A full clear at the start of a pass could
  be `LOAD_OP_CLEAR`.
- The main target is drawn in ~11 passes per frame. ~7 of the breaks are target changes, ~3 of them pairs of small
  shadow passes (04FA4C00, 05124D00) that could be recorded before the main pass. Expect little: W10 showed that a break
  costs its resolve, not its barrier.
- Huge pages for guest memory would cut TLB misses for every thread. They conflict with P6 (4 KB protection): only for
  ranges P6 does not watch, and only if SteamOS allows them (`/sys/kernel/mm/transparent_hugepage/enabled`).

### P14. Later or optional

- **Vertex formats as specialization constants** (`8_E_vertex_formats.patch`): a third of the instructions and 1.29 x
  the throughput in RADV, but on the PC only -0.07 ms of GPU time and 384-437 variants instead of 171-177. Decide with a
  Deck run after P1.
- 16-bit floats for the RSX's half registers (`f16`), measured first with the RADV tool.
- No CPU cull, GPU culls instead: with today's switches (`F1CE_GEOM_NJ=0 F1CE_SPU_NOCULL=1` against `F1CE_GEOM_NJ=0`)
  CPU -4.6 ms, GPU +0.3 ms on the PC. P5 already saves more than that on the CPU side.
- Two render threads (translate, record): lower latency, not less CPU. PGO / LTO builds: dropped for releases by the
  user.

## 7. Order of work and Deck tests

1. P0, P2, P3 step 1, P1 (written 2026-12-23) -> **Deck test 1** (`out/deck_bench_p3t1/`, `sh run_all.sh`; old and new
   way by switches in one AppImage; `tools/deck_cycles.py` reads the results): GPU ms, Mcycles, W; heavy rain.
2. P4, P5 (written 2026-12-23) -> **Deck test 2** (`out/deck_bench_p3t2/`, `sh run_all.sh`): fps, p99, SPU ms.
3. P6 (written 2026-12-23) -> **Deck test 3** (`out/deck_bench_p3t3/`, `sh run_all.sh`, `F1CE_WRITE_WATCH=0` against 1; its
   first two runs are check mode). P7 (written 2026-12-24) -> **Deck test 4** (`out/deck_bench_p3t4/`, `sh run_all.sh`, ~75 minutes: `F1CE_PIN` 0 / 5 / 3,
   and it replaces test 3: check mode and `F1CE_WRITE_WATCH=0` runs are in it): all of it, dry and heavy rain, 60 and 30 fps mode. Compare with "Done means" in section 4
   and ask the user whether to go on.
4. P11, P13 (done 2026-12-24) -> **Deck test 5** (`out/deck_bench_p3t5/`): the goals of section 4 are met, heavy rain just so.
5. P10, P12 (done 2026-12-24) -> **Deck test 6** (`out/deck_bench_p3t6/`, ~35 minutes): the race-start frame.
6. Open: P8, P9, P3 step 2 (more headroom in heavy rain), P14.

One AppImage per test (`linux/build_from_windows.sh`, `COMPAT=0` leaves the no-AVX2 build out) with the switches for the
A/B, as in `out/deck_bench_w12w11/DECK_BENCH_COMMANDS.txt`; warm-up run first, new shader text means a new shader cache.
The user runs it on the charger without a TDP limit; give the commands as one block to paste.

**Deck test 1, results (2026-12-23).** `out/deck_bench_p3t1/`, one AppImage, 60 fps mode, 4x MSAA, Silverstone, on the
charger, means of 2 alternating runs. "Old" = `F1CE_VK_SPEC=0 F1CE_VK_SPLIT_RESOLVE=0 F1CE_RAIN_30HZ=0`:

| | dry, old | dry, new | heavy rain, old | heavy rain, new |
|---|---|---|---|---|
| fps | 48.5 | **49.6** | 38.0 | **41.1** (+8%) |
| p50 / p90 / p99 ms | 20.0 / 27.4 / 32.3 | 19.0 / 28.3 / 33.1 | 25.3 / 34.4 / 41.6 | 22.8 / 33.4 / 39.1 |
| GPU ms per frame, at MHz | 17.9 at 900 | 15.6 at 599 | 23.2 at 870 | 19.7 at 656 |
| GPU Mcycles per frame | 16.1 | **9.3** (-42%) | 20.1 | **12.9** (-36%) |
| "between passes" ms (run 2) | 3.2 | 2.5 | 4.0 | 3.1 |
| CPU ms per frame, all threads | 101.8 | 98.8 | 144.0 | **127.4** (-12%) |
| render thread ms | 17.6 | 17.0 | 22.3 | 20.5 |
| CPU MHz | 2898 | 3020 | 2830 | 2976 |
| W, mJ per frame | 15.0, 309 | 14.9, 300 | 15.0, 394 | 15.0, 364 |

- The GPU needs far fewer cycles and the Deck answers by clocking it a third lower, so the ms hardly show it. (Mcycles =
  busy ms x a clock read once a second; the part that waits for memory does not scale with the clock. Take it as
  "about 40%", not as an exact number.) The freed watts gave the CPU only ~4-5% more clock.
- **The Deck is CPU-bound now**, as the PC's 4-CPU test is. The dry percentiles did not move. The render thread alone needs
  17 ms in the dry, more than a 60 fps frame has: besides P4 and P5 it takes P6 and P7 to get there.
- Heavy rain in the original 30 fps mode: 29.4 fps, p50 / p99 34.0 / 36.5 ms at 9.8 W, CPU at 2.4 GHz. It just misses 30.
  No old run to compare with (this was not in the test plan). Measure it again in tests 2 and 3.
- First start with an empty shader cache: 63 s for 1,980 programs and 824 variants; later starts 0.3 s. No errors, no slow
  flips, no draws with the generic pipeline.
- The user looked at the rain drops in 60 fps mode: good, no glitches.

**Deck test 2, results (2026-12-23/24).** `out/deck_bench_p3t2/`, same settings and place as test 1, means of 2 alternating
runs (30 fps mode: one run each). "Old" = `F1CE_SPURS_WAKE=0 F1CE_GEOM_BATCH=1 F1CE_GEOM_DIRECT=0`, which is test 1's "new".
P6 is not in it.

| | dry, old | dry, new | heavy rain, old | heavy rain, new | rain 30 fps mode, old | same, new |
|---|---|---|---|---|---|---|
| fps | 50.6 | **55.2** (+9%) | 42.2 | **44.9** (+6%) | 29.8 | 29.8 |
| p50 / p90 / p99 ms | 18.6 / 27.6 / 33.0 | 17.2 / 24.5 / 29.4 | 22.4 / 32.6 / 38.7 | 21.0 / 30.9 / 36.8 | 33.5 / 34.7 / 36.9 | 33.4 / 34.5 / 36.1 |
| CPU ms per frame, all threads | 97.8 | **71.7** (-27%) | 124.6 | **97.9** (-21%) | 172.1 | **139.1** (-19%) |
| SPU workers ms | 57.0 | **33.9** (-41%) | 70.5 | **46.8** (-34%) | 97.6 | 65.9 |
| render thread ms (idle) | 16.6 (1.5) | 15.7 (0.8) | 19.8 (1.5) | 19.3 (0.7) | 23.8 (8.6) | 23.3 (9.5) |
| main ms | 9.7 | 9.0 | 11.0 | 10.6 | 13.6 | 13.4 |
| GPU ms per frame, at MHz | 15.5 at 597 | 14.0 at 724 | 19.4 at 663 | 18.2 at 731 | 15.6 at 610 | 15.7 at 649 |
| CPU MHz | 2996 | 3095 | 2934 | 3033 | 2418 | 2401 |
| W, mJ per frame | 14.9, 294 | 14.6, 265 (-10%) | 15.1, 358 | 14.9, 332 (-7%) | 9.4, 317 | 8.9, 300 |

- 30 fps mode, dry, new: 29.8 fps, p99 35.8 ms, 110.8 ms CPU per frame, 7.7 W. No old run of it.
- **The render thread is the limit now**: 15.7 ms of work and 0.8 ms idle per frame in the dry, 19.3 and 0.7 in heavy rain.
  P4 and P5 barely touch it, which is why -40% SPU work gives only +9% and +6% fps.
- What P6 is there to remove is, in this test, 3.4 ms per frame of the render thread in the dry and 3.8 ms in heavy rain
  (vertex hash 1.7 / 1.8, indices 0.8 / 1.0, texture hash 0.9 / 1.0). On the PC it took away about half of that kind of work
  (1.6 ms of the thread's 9.9). Estimate for the Deck: about 2 ms, so ~13.5 ms dry and ~17 ms heavy rain, if `mprotect` is cheap.
  Dry can then come near 60; heavy rain needs P7 and more render thread work (P11, P13).
- The PC with 4 CPUs was a little optimistic: 58.3 / 49.2 fps there with P5, 55.2 / 44.9 here.
- When the field has spread out (the last 5 s of the dry runs) the Deck reaches 60 fps, p99 22-25 ms. The start and the full
  pack are the hard part (~49-50 fps).
- The Linux `FUTEX_WAKE` path works: 0 late wake-ups, no timeouts, no frame over 60 ms while driving, frames over 40 ms:
  dry 4 -> 0, heavy rain 42 -> 12 (both runs together). The frame of 200-240 ms at the race start is in all 13 runs, old and new (P12).
- 30 fps mode averages 29.8, not 30.0, old and new alike: a frame now and then misses its tick although the render
  thread is idle for 9-13 ms. That is pacing, not speed; not looked into yet.

**Deck test 4, results (2026-12-24).** `out/deck_bench_p3t4/` (`results/`), same settings and place, means of 2 alternating runs; 22 runs,
no errors. P6 check mode: 6.1 million answers, 0 wrong.

| | dry: without P6 | with P6 | + P7 free (`F1CE_PIN=5`) | + P7 bound (3) | rain: without P6 | with P6 | + P7 free | + P7 bound |
|---|---|---|---|---|---|---|---|---|
| fps | 55.9 | 58.6 | **59.0** | 59.0 | 46.1 | 48.4 | **49.5** | 49.1 |
| p90 / p99 ms | 24.1 / 28.9 | 21.2 / 25.2 | 20.1 / **24.0** | 20.5 / 24.8 | 29.7 / 35.3 | 28.3 / 33.1 | 27.5 / **32.1** | 28.3 / 33.0 |
| render thread ms | 15.5 | 14.5 | 14.3 | 14.4 | 19.1 | 17.8 | 17.6 | 17.5 |
| CPU ms, all threads | 70.3 | 71.5 | 71.7 | 72.4 | 93.5 | 94.9 | 95.8 | 94.5 |
| W | 14.4 | 13.8 | 13.5 | 13.3 | 15.1 | 15.1 | 15.0 | 15.0 |

- P6 works as on the PC: the render thread saves 1.0-1.3 ms, `mprotect` is cheap enough.
- P7 is a small gain: both "free" runs beat both "off" runs in fps and p99, dry and rain, but by 1-2% and always run after them.
  The render thread's own time hardly moves (0.2 ms); the 15% of the plan are not there.
- Heavy rain in 30 fps mode: 29.7-29.8 fps in all three (no P6 / P6 / P6 + bound), p99 35.8-36.2 ms, 8.7-9.1 W.
- Against "Done means": dry 59.0 of 59.5 fps, p99 24.0 of 21 ms, 13.5 of 14 W; heavy rain 49.5 of 55 fps. Rain needs P8-P11 / P13.

**Deck test 5, results (2026-12-24).** `out/deck_bench_p3t5/` (`results/`), P7 build ("old") against P11 + P13, same settings and place,
means of 2 alternating runs; 16 runs, no errors. Check run in heavy rain: 418 million draw answers, 3.95 million occlusion counts,
2.58 million reports, none wrong.

| | dry: old | P11 + P13 | copy forced | rain: old | P11 + P13 | copy forced |
|---|---|---|---|---|---|---|
| fps | 58.4 | **59.8** | 60.0 | 48.9 | **55.4** | 55.4 |
| p90 / p99 ms | 21.3 / 26.2 | 17.3 / **20.6** | 17.2 / 21.0 | 27.8 / 32.2 | 23.1 / **28.8** | 22.6 / 28.0 |
| render thread ms (idle) | 14.5 (1.6) | 12.9 (3.3) | 13.0 (3.2) | 17.7 (0.7) | 15.2 (1.6) | 15.1 (1.7) |
| CPU ms, all threads | 71.5 | 73.8 | 73.8 | 93.0 | 92.2 | 91.4 |
| GPU ms | 13.1 | 12.3 | 12.4 | 17.1 | 15.8 | 15.8 |
| W | 14.2 | 11.7 | 12.4 | 15.1 | 15.1 | 15.1 |

- Against "Done means": dry met (59.8 fps, p99 20.6 ms, 11.7 W); heavy rain met on average but without margin (runs of 54.9 and 55.8
  against 55).
- A direct read of an occlusion count costs 0.33-0.45 us on the Deck, so the renderer switched to GPU copies by itself in every
  P13 run: "copy forced" is the same thing, and the automatic choice is right.
- Heavy rain in 30 fps mode (one run): 29.9 fps, p99 35.7 ms, 8.6 W.
- What limits heavy rain now: the APU sits at its 15 W limit, the GPU is busy 85-88% and the render thread idles 1.6 ms a frame.
  All three are close together, so less CPU work in any thread (P8, P9) should help through the power budget; not proven.

**Deck test 6, results (2026-12-24).** `out/deck_bench_p3t6/` (`results/`), P13 build ("old") against P10 + P12, alternating; 10 runs, no errors.

| | dry, 3 runs each: old | P10 + P12 | heavy rain, 1 run each: old | P10 + P12 |
|---|---|---|---|---|
| race-start frame ms | 226.7 / 223.4 / 225.9 | **185.2 / 185.6 / 190.1** | 234.6 | **188.5** |
| fps / p99 ms | 59.9 / 19.2 | 59.9 / 19.0 | 55.6 / 26.8 | 55.7 / 26.7 |
| W | 11.2 | 10.9 | 15.2 | 15.1 |

- The start frame is 17-20% shorter; the PC had shown 7%. Of the ~187 ms main still waits ~108 ms for ~858 tasks.
- Averages are unchanged, as expected.
- New: in a race a task waits **210-310 us** for its thread on the Deck (PC 15-18 us), three batches a frame on main's path. Main is not
  the limit there now (9 ms of 16.7), so this costs little today; cause (idle states, scheduler, clock) not looked into.

**Before the merge into main (2026-12-24), on the PC.** All builds rebuilt (Windows and Linux, with and without AVX2, game and multiplayer).
30 fps runs without errors: OpenGL and, without AVX2, Vulkan in heavy rain (138 M draw answers, 1.35 M counts, 880,000 reports checked,
none wrong) and OpenGL. Multiplayer: two copies on this PC host and join a LAN game and race at Bahrain, both builds. The Linux
programs were only started, not played; the Deck has run the same code up to P12.

**Missing baselines.** (Heavy rain in 60 fps mode: done, the "old" columns above.) The Deck was never measured in 30 fps
mode on main's code. The AppImage of the W12 test has main's performance code, so the user can do this any time (~10 minutes for all six; the first run only
warms up the rain shaders):

    cd ~/deck_bench_w12w11
    export EXE=$PWD/app/squashfs-root/usr/bin/f1ce
    sh tools/deck_bench.sh p3_warm   F1CE_60FPS=1 F1CE_MSAA=4 F1CE_QR_WEATHER=heavyrain
    sh tools/deck_bench.sh p3_dry    F1CE_60FPS=1 F1CE_MSAA=4
    sh tools/deck_bench.sh p3_rain   F1CE_60FPS=1 F1CE_MSAA=4 F1CE_QR_WEATHER=heavyrain
    sh tools/deck_bench.sh p3_30dry  F1CE_MSAA=4
    sh tools/deck_bench.sh p3_30rain F1CE_MSAA=4 F1CE_QR_WEATHER=heavyrain
    PERF=1 sh tools/deck_bench.sh p3_perf F1CE_60FPS=1 F1CE_MSAA=4
    tar --exclude='*/ps3_data' -czf ~/deck_p3_base.tar.gz dbg/deck_p3_*

(`PERF=1` needs the `perf` tool on the Deck; skip that line if it is missing.)

**Tools that would help, if the user wants to install them:** the Vulkan SDK (validation layers, `F1CE_VK_VALIDATION=1`)
for P1 and P2; Radeon GPU Profiler for the GPU items.

## 8. Do not retry

Measured in this phase, no gain or worse: 3 SPU workers instead of 5 (+4.7 ms CPU, p99 +1 ms; 4 were no better either,
2026-12-20); cube faces split over frames (`F1CE_CUBE_HZ=half`: p99 17.5 -> 22.7 ms, GPU +0.6 ms); a longer or shorter
idle spin; the scheduler change without the batched grabs (only -1.6 ms); skipping the checks of fragment program memory
(wrong programs); splitting the resolves without looking at depth writes; a cull with AVX2 gathers or a scalar
branch-free one; leaving only positions and indices uncopied while the rest of the job still runs in the local store. A
40 or 45 fps cap gives uneven ticks (judder).

From earlier phases: any change of the shadow rate (forbidden); w0 scheduling, priority or rule 2 tricks; a parser that
blocks without a spin (-5% at 4 CPUs); a thread pool of its own for geometry; the native job command loop alone; SPU AOT
self-loops and leaf inlining; `F1CE_LLAR_BLOCK`; the fragment program hash memo alone; attribute group dedup; W9 image
layouts; W10 narrow barriers; W11 hardware sRGB (user's decision); a native audio rewrite (only ~0.23 cores in it).

# Part 2: phases 1 and 2, the record (W1-W15, 2026-12-20/21)

Kept for its measurements and for what was tried. The rules, the "do not retry" list and the measurement protocol moved
to part 1. Line numbers are those of the commits of that time. The Windows percentiles contain the thread report's slow
frame (P0).

| item | state |
|---|---|
| W1 scene submitted without waiting for the swapchain, W2 submits at pass breaks | done, eca843c |
| W3 reports without blocking the render thread | not done; after W1 and W2 few waits are left |
| W4 OpenGL pacing | not done |
| W5 ABI-aware calls in the recompiler | done, 12a59ae |
| W6 FPRs as locals, W7 no `g_base` reload | W6 tried 2026-12-24: no gain (P10), not kept; W7 not done |
| W8 attachment layouts for the MSAA images, W13 `usbd` polling | done, 2c6b2f7; W8's optional resolve split is P2 |
| W9 image layouts, W10 narrow barriers | no gain, reverted |
| W11 hardware sRGB | measured, declined by the user |
| W12 vertex fetch | done, fc02a65 |
| W14 SPURS task start | now P10 |
| W15 hashing on the parse thread | replaced by P6 |

## The complaint and the first finding (2026-12-20)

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

## Tools added in phase 1 (test harness only)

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

## Items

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

**Done 2026-12-20 (eca843c, `flip()` only).** The scene is submitted with `submit()` (no wait); the present work is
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

**Done 2026-12-20 (eca843c, rsx_vk.cpp).** Not in `end_pass()`: some of its callers run inside a draw's setup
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
**Ask the user** (answered: no) whether Vulkan should become the default renderer on Windows (cheaper per draw: 3.9 vs
5.0 ms per 1000 draws on the render thread; explicit submission; race start 55 vs 44 fps on 2026-11-17), with OpenGL as
fallback.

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

**Done 2026-12-20 (12a59ae, tools/recomp.py; `F1CE_RECOMP_ABI=0` = the old output, verified byte-identical).**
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
[[f1ce-msaa-resolves]]; no PC gain, untested on the Deck). Now P2, in another form.

**Verify.** Race visuals (windscreen alpha-to-coverage, motion blur / DoF / shadow-mask passes that read depth), MSAA 2x
and 4x, the in-game MSAA switch (`drop_msaa_images`). PC: main pass and "between passes" in perf_summary. The real test
is the Deck: ask the user for `tools/deck_bench.sh` runs (60 fps, MSAA 4x, before / after).

**Done 2026-12-21 (2c6b2f7).** `Img::layout`: images with attachment usage only (`ms_color`,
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

**Measured + done 2026-12-21 (fc02a65).** Temporary switches (removed again), same exe: a 1x1 scissor on every draw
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

**Done 2026-12-21 (2c6b2f7).** Micro-benchmark (llvm-mingw libc++, `timeBeginPeriod(1)` as in the game): the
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

**Now P10.** `run_task()` (`runtime/hle_spurs.cpp:938-941`) compares all 2048 local-store lines with the ELF image and
rewrites the different ones before every task run (18-21 us then, 42-60 us measured on 2026-12-23; the race start runs
~900 TerrainCollider tasks in two frames, [[f1ce-race-start-freeze]]). Restore only what a task can have changed (the
PT_LOAD segments, .bss to p_memsz, the stack), after checking what the TerrainCollider task touches
(`F1CE_TASK_DMA_LOG`), and verify identical task results (serialized `F1CE_NATIVE_CHECK=2/3` as on 2026-12-10). Expected
-10-15% of each task's wall time at the start.

### W15. Renderer CPU for weak machines (design item, later)

**Replaced by P6.** The render thread needs ~9 ms per frame dry and ~13 ms in heavy rain on the 5600G (0.77 cores at 60
fps); the Deck's cores are ~1.7x slower per instruction ([[f1ce-deck-pacing]]), so 60 fps in rain cannot fit on the
Deck's render thread. The per-draw path is already memoized ([[f1ce-renderer-costs-2026-12-08]]); what remains is change
detection (hashing vertex regions under 64 KB every frame, sparse checks above) and recording. The parse thread has
headroom (0.18-0.23 cores) and sees each draw's registers (`g_rq_shadow`, `hle_gcm.cpp:644`) before the renderer:
hashing the draw's vertex/texture ranges there (data is final once the draw is in the FIFO) would take the hashing off
the render thread. Design-heavy; consider only after W1-W9 and with a Deck profile.

**Measured 2026-12-21 (not started).** From the renderer's own `perf vtx` / `perf tex` lines (5600G, user settings, dry
race): vertex hashing 0.7-1.0 ms + texture hashing ~0.65 ms per frame = ~1.6 ms of the ~6.3 ms draw-call time (~18%);
index conversion 0.4-0.6 ms for ~400-460k geometry-job indices per frame, already AVX2 and memory-bound (~1 ns per
index), so nothing cheap there. Moving the hashing to the parse thread saves at most ~1.6 ms (PC) / ~2.7 ms (Deck, 1.7x)
of render-thread time; it needs the region bookkeeping (RawRegion first/count, sentinels) split between two threads.

## Product questions (answered by the user on 2026-12-21)

- Vulkan as the default renderer on Windows (W4): **no**, the renderer stays the player's choice; do not change defaults.
- Steam Deck MSAA preset at 60 fps: **no Deck preset for now.**
