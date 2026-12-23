#!/bin/bash
# RADV's own shader statistics for the Steam Deck's GPU (Van Gogh), without that GPU: Mesa's null winsys.
# usage (Git Bash, in recomp/):
#   MSYS_NO_PATHCONV=1 wsl.exe -d pspdev -- bash tools/radv/run.sh fragment|vertex <list> <spv folder> [parts]
#   then: python -I tools/radv/sum_fragment.py   or   python -I tools/radv/sum_vertex.py   (they read out/radv/)
# <list>: program, vertex module, fragment module, topology class and constants of each variant, as the game writes it with
# F1CE_VK_SPEC_LIST=<file> (new variants only: a cache folder without variants.bin). <spv folder>: vk/ in its shader cache.
# "vertex" needs the lists of the vertex format prototype (OPTIMIZATION_HANDOFF.md, P14).
# Needs in the distro: gcc, libvulkan1, mesa-vulkan-drivers (Mesa 25.2.8 used). Nothing is installed by this script.
kind=${1:-fragment}; list=$(realpath "$2"); spv=$(realpath "$3"); N=${4:-8}
cd "$(dirname "$0")" || exit 1
out=../../out/radv; mkdir -p $out
src=radv_stats.c; [ "$kind" = vertex ] && src=radv_vs2.c
T=$(mktemp -d)
gcc -O1 -w -I../../third_party/SDL3-3.4.18/src/video/khronos $src -o $T/radv_stats -l:libvulkan.so.1 || exit 1
export VK_DRIVER_FILES=/usr/share/vulkan/icd.d/radeon_icd.json RADV_FORCE_FAMILY=vangogh MESA_SHADER_CACHE_DISABLE=true
for i in $(seq 0 $((N-1))); do $T/radv_stats "$list" "$spv" $i $N > $T/out_$i.txt 2> $T/err_$i.txt & done; wait
cat $T/out_*.txt > $out/${kind}_stats.txt; wc -l $out/${kind}_stats.txt; sort -u $T/err_*.txt | head -5
rm -rf "$T"
