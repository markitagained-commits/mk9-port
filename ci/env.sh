# Sourced by every job of build.yml.
export NDK_VERSION=27.2.12479018
export ANDROID_NDK_HOME="$ANDROID_HOME/ndk/$NDK_VERSION"
export B="$GITHUB_WORKSPACE/out/android"
export SHADER_CACHE_CPP="$GITHUB_WORKSPACE/out/pc/renut_gpu/shader_cache.cpp"
export CCACHE_DIR="$HOME/.cache/ccache" CCACHE_BASEDIR="$GITHUB_WORKSPACE" CCACHE_NOHASHDIR=true CCACHE_COMPRESS=true \
       CCACHE_MAXSIZE=3G CCACHE_SLOPPINESS=include_file_mtime,include_file_ctime,time_macros,pch_defines
