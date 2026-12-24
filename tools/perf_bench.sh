#!/bin/sh
# Performance benchmark with the user's everyday settings: hidden, muted Quick Race started straight from boot
# (F1CE_QR_START), San Marino, 2007 season pack, Vulkan at 1920x1080 (scale 1.5), default MSAA, 60 fps mode, the AI
# driving from the start. Writes dbg/perf_<name>/ (log in f1ce_recomp.log); summarise with tools/perf_summary.py.
# usage: tools/perf_bench.sh <run name> [VAR=value ...]
#   QUIT=<s>     seconds after the race scene appears (default 70: grid, start, ~45 s of racing)
#   EXE=<exe>    executable (default build-win/f1ce.exe)
#   TRACK=<qr>   Quick Race track (default sanmarino)
#   MODS_DIR=<dir>  season packs (default build-win/MODS; a copy keeps runs apart from a pack being built)
# Extra VAR=value pairs go to the game (F1CE_CPUS=4 = older-PC proxy, F1CE_QR_WEATHER=heavyrain = the heavy case).
# The shader cache is a copy (dbg/perf_cache) so runs never touch the user's own cache. Run benchmarks one at a time.
cd "$(dirname "$0")/.." || exit 1
RW=$(pwd -W 2>/dev/null || pwd)   # Windows form of the repo path, for the variables the game reads
name="$1"; shift
[ -n "$name" ] || { echo "usage: $0 <run name> [VAR=value ...]"; exit 1; }
d="dbg/perf_$name"; rm -rf "$d"; mkdir -p "$d"; cp -r dbg/menu/ps3_data "$d/"
[ -d dbg/perf_cache ] || cp -r build-win/shader_cache dbg/perf_cache
GAME="${GAME:-C:/Users/user/Desktop/Repos/F1_CE_PS3/F1_CE_PS3_og/PS3_GAME}"
EXE="${EXE:-$RW/build-win/f1ce.exe}"
cd "$d" || exit 1
env SDL_AUDIO_DRIVER=dummy F1CE_HIDDEN=1 F1CE_SKIP_INTRO=1 F1CE_LANGUAGE=english \
  F1CE_QR_START=1 F1CE_QR_TRACK="${TRACK:-sanmarino}" F1CE_QR_DRIVER=nheidfeld F1CE_INPUT="20:cross" F1CE_AI_DRIVE=3 \
  F1CE_CACHE_DIR="$RW/dbg/perf_cache" F1CE_RENDERER=vulkan F1CE_SCALE=1.5 F1CE_60FPS=1 \
  F1CE_MOD_PACK=2007 F1CE_MODS_DIR="${MODS_DIR:-$RW/build-win/MODS}" F1CE_THREAD_CPU=1 F1CE_SAVE_UI=0 \
  F1CE_QUIT_AFTER_3D="${QUIT:-70}" "$@" timeout "${TIMEOUT:-300}" "$EXE" "$GAME" > console.txt 2>&1
echo "exit $? ($name)"
