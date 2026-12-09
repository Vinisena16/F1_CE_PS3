#!/bin/sh
# Linux build from Windows (Git Bash): zig cross build of f1ce with SDL3 (X11, PulseAudio/ALSA) and both renderers,
# then out/F1CE-x86_64.AppImage (+ .tar.gz with its executable bit). Runs on glibc 2.28+ (2018 distributions on).
#
#   sh linux/build_from_windows.sh            sysroot (first time), configure, build, package
#   sh linux/build_from_windows.sh --clean    the same from a fresh build-linux/
# The package also holds the build for processors without AVX2 (build-linux-compat, CMake F1CE_ARCH=v2); COMPAT=0 leaves
# it out (quicker test builds).
set -eu
cd "$(dirname "$0")/.."
WINGET="$LOCALAPPDATA/Microsoft/WinGet/Packages"
command -v cmake >/dev/null || PATH="$PATH:$(ls -d "$WINGET"/Kitware.CMake_*/cmake-*/bin 2>/dev/null | tail -n 1)"
command -v ninja >/dev/null || PATH="$PATH:$(ls -d "$WINGET"/Ninja-build.Ninja_* 2>/dev/null | tail -n 1)"

[ "${1:-}" = "--clean" ] && rm -rf build-linux build-linux-compat
[ -f third_party/linux-sysroot/usr/include/xcb/xcb.h ] || python tools/linux_sysroot.py
[ -f build-linux/build.ninja ] ||
    cmake -S . -B build-linux -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/linux-zig.cmake -DF1CE_VULKAN=ON
cmake --build build-linux -j "${JOBS:-8}"
if [ "${COMPAT:-1}" != 0 ]; then
    [ -f build-linux-compat/build.ninja ] ||
        cmake -S . -B build-linux-compat -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/linux-zig.cmake -DF1CE_VULKAN=ON -DF1CE_ARCH=v2
    cmake --build build-linux-compat -j "${JOBS:-8}" --target f1ce f1ce_online
    python linux/make_appimage.py --exe build-linux/f1ce
else
    python linux/make_appimage.py --exe build-linux/f1ce --compat none   # (not an older build-linux-compat)
fi
