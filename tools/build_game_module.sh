#!/usr/bin/env bash
# Builds libmk9game.so, the Android game module, from YOUR OWN default.xex on a Linux x86_64 machine
# (docs/android-game-module.md). Nothing is uploaded anywhere: the xex, the generated code and the module stay in this
# tree (assets/, app/generated/, out/ are git-ignored). Copy the .so to the phone and use the launcher's
# "Import game module".
#
#   tools/build_game_module.sh --xex /path/to/default.xex [--shader-cache out/pc/renut_gpu/shader_cache.cpp]
#                              [--jobs N] [--o2] [--lto] [--max-file-bytes N]
#
# Needs: Android NDK r27c (27.2.12479018; ANDROID_NDK_HOME), clang >= 18 (host, for the code generator), CMake >= 3.25,
# Ninja, Python 3, git. ccache is used when installed.
#
# Resumable: every step skips what is already done (the generator binary, the generated code for this exact xex,
# Ninja's own up-to-date checks), so after an interruption just run the same command again.
# Parallelism: one compiler job per ~1.5 GB of available memory (MemAvailable), at most the CPU count, unless --jobs.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
xex="" shader_cache="" jobs="" o2=OFF lto=OFF max_file_bytes="${MK9_CODEGEN_MAX_FILE_BYTES:-524288}"
while [ $# -gt 0 ]; do
  case "$1" in
    --xex) xex="$2"; shift 2 ;;
    --shader-cache) shader_cache="$2"; shift 2 ;;
    --jobs) jobs="$2"; shift 2 ;;
    --o2) o2=ON; shift ;;
    --lto) lto=ON; shift ;;
    --max-file-bytes) max_file_bytes="$2"; shift 2 ;;
    -h|--help) sed -n 2,17p "$0"; exit 0 ;;
    *) echo "unknown option $1" >&2; exit 1 ;;
  esac
done

say() { printf '\n== %s\n' "$*"; }
need() { command -v "$1" > /dev/null || { echo "missing: $1" >&2; exit 1; }; }
need cmake; need ninja; need python3; need git
: "${ANDROID_NDK_HOME:?set ANDROID_NDK_HOME to the Android NDK r27c (27.2.12479018)}"
[ -f "$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" ] || { echo "not an NDK: $ANDROID_NDK_HOME" >&2; exit 1; }
host_cc="${HOST_CC:-$(command -v clang-18 || command -v clang)}"
host_cxx="${HOST_CXX:-$(command -v clang++-18 || command -v clang++)}"
[ -n "$host_cc" ] && [ -n "$host_cxx" ] || { echo "missing: clang (>= 18) for the host code generator" >&2; exit 1; }

if [ -z "$jobs" ]; then
  avail_kb=$(awk '/MemAvailable/ {print $2}' /proc/meminfo 2>/dev/null || echo 2000000)
  jobs=$(( avail_kb / 1572864 ))
  cpus=$(nproc 2>/dev/null || echo 2)
  [ "$jobs" -lt 1 ] && jobs=1
  [ "$jobs" -gt "$cpus" ] && jobs=$cpus
fi
launcher=()
if command -v ccache > /dev/null; then
  launcher=(-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache)
fi
echo "jobs: $jobs, ccache: $([ ${#launcher[@]} -gt 0 ] && echo yes || echo no), -O2: $o2, LTO: $lto"

say "1/5 your default.xex"
mkdir -p "$root/assets/game_root" "$root/out"
dest="$root/assets/game_root/default.xex"
if [ -n "$xex" ]; then
  [ -f "$xex" ] || { echo "no such file: $xex" >&2; exit 1; }
  if [ "$(realpath "$xex")" != "$(realpath -m "$dest")" ]; then cp -f "$xex" "$dest"; fi
fi
[ -f "$dest" ] || { echo "give --xex /path/to/default.xex (from your own disc)" >&2; exit 1; }
python3 "$root/tools/extract_iso.py" "$dest" --info | grep -E "Title ID|Version|>>" || true
xex_sha=$(sha256sum "$dest" | cut -d' ' -f1)
echo "sha256 $xex_sha"

say "2/5 third-party sources"
if [ ! -d "$root/sdk/thirdparty/sdl3" ]; then
  for i in 1 2 3; do python3 "$root/tools/fetch_thirdparty.py" && break; sleep $((i * 10)); done
fi

say "3/5 the code generator (host)"
if [ ! -x "$root/sdk/out/linux-amd64/rexglue" ]; then
  cmake -S "$root/sdk" -B "$root/out/host" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER="$host_cc" \
    -DCMAKE_CXX_COMPILER="$host_cxx" -DCMAKE_C_FLAGS=-march=x86-64-v2 -DCMAKE_CXX_FLAGS=-march=x86-64-v2 \
    -DREXGLUE_ENABLE_TRACY=OFF ${launcher[@]+"${launcher[@]}"}
  cmake --build "$root/out/host" --target rexglue -j "$jobs"
fi

say "4/5 codegen (default.xex -> app/generated)"
stamp="$root/out/codegen.xex.sha256"
want="$xex_sha max_file_bytes=$max_file_bytes abi=$(python3 "$root/tools/android_game_abi.py" abi-id)"
if [ -f "$stamp" ] && [ "$(cat "$stamp")" = "$want" ] && [ -f "$root/app/generated/rexglue.cmake" ]; then
  echo "up to date (same xex, same tree)"
else
  rm -f "$stamp"
  MK9_CODEGEN_MAX_FILE_BYTES="$max_file_bytes" bash "$root/tools/codegen.sh"
  echo "$want" > "$stamp"
fi

say "5/5 libmk9game.so (arm64-v8a)"
cache_arg=()
if [ -n "$shader_cache" ]; then cache_arg=(-DMK9_GAME_SHADER_CACHE_CPP="$(realpath "$shader_cache")"); fi
cmake -S "$root/app" -B "$root/out/android-game" -G Ninja -DMK9_ANDROID_TARGET=game \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" -DANDROID_ABI=arm64-v8a \
  -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_static -DCMAKE_BUILD_TYPE=Release -DREXGLUE_ENABLE_TRACY=OFF \
  -DREXGLUE_USE_VULKAN=ON -DMK9_ANDROID_GAME_O2="$o2" -DMK9_ANDROID_LTO="$lto" \
  -DMK9_GAME_XEX="$dest" ${cache_arg[@]+"${cache_arg[@]}"} ${launcher[@]+"${launcher[@]}"}
# -k 0: keep compiling the other files after an error, so a re-run has less left to do.
cmake --build "$root/out/android-game" --target mk9game -j "$jobs" -- -k 0

so="$root/out/android-game/libmk9game.so"
readelf="$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-readelf"
strip="$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip"
"$strip" --strip-unneeded -o "$root/out/libmk9game.so" "$so"
"$readelf" -d "$root/out/libmk9game.so" | grep -E "NEEDED|SONAME" || true
echo
echo "Done: $root/out/libmk9game.so ($(du -h "$root/out/libmk9game.so" | cut -f1)), built from xex sha256 $xex_sha."
echo "It holds code generated from your disc: keep it to yourself. Copy it to the phone and use Import game module."
