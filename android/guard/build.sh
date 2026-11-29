#!/bin/sh
# Builds android/guard/libmk9guard.so for arm64-v8a. Usage: ANDROID_NDK=<ndk> android/guard/build.sh <out.so>
# With the NDK's clang:  $CC = $ANDROID_NDK/toolchains/llvm/prebuilt/<host>/bin/aarch64-linux-android29-clang
# -z global: the guard's liblog wrappers are found before liblog by libraries loaded after it (libmain.so).
set -e
here=$(dirname "$0"); out=${1:-libmk9guard.so}
NDK=${ANDROID_NDK:?set ANDROID_NDK}
host=$(ls "$NDK/toolchains/llvm/prebuilt" | head -1)
CC=${CC:-$NDK/toolchains/llvm/prebuilt/$host/bin/aarch64-linux-android29-clang}
$CC -O2 -fPIC -shared -fno-omit-frame-pointer -Wall -Wl,-soname,libmk9guard.so -Wl,-z,global \
    -Wl,-z,max-page-size=16384 -Wl,--build-id=sha1 -o "$out" "$here/mk9guard.c" -llog -ldl
