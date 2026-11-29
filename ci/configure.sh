#!/usr/bin/env bash
# Configures the NDK tree identically in every job (object paths and command lines must match between jobs).
set -euo pipefail
source "$GITHUB_WORKSPACE/ci/env.sh"
cd "$GITHUB_WORKSPACE"
cmake -S app -B "$B" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_static \
  -DCMAKE_BUILD_TYPE=Release -DREXGLUE_ENABLE_TRACY=OFF -DREXGLUE_USE_VULKAN=ON \
  -DCMAKE_C_FLAGS=-march=armv8-a -DCMAKE_CXX_FLAGS=-march=armv8-a \
  "-DCMAKE_C_FLAGS_RELEASE=-O2 -DNDEBUG" "-DCMAKE_CXX_FLAGS_RELEASE=-O2 -DNDEBUG" \
  -DSA2_GLSLANG_VALIDATOR=/usr/bin/glslangValidator \
  -DMK9_ANDROID_RENUT_SHADER_CACHE_CPP="$SHADER_CACHE_CPP" \
  -DMK9_ANDROID_LTO=OFF -DMK9_ANDROID_GAME_O2=ON \
  -DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache > "$GITHUB_WORKSPACE/out/configure.log" 2>&1 \
  || { tail -60 "$GITHUB_WORKSPACE/out/configure.log"; exit 1; }
tail -3 "$GITHUB_WORKSPACE/out/configure.log"
