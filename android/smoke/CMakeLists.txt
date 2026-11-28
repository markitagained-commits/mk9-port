# android-port (2026-11-28): CI's link check. libmain.so the way the game is linked on Android
# (sdk/cmake/rexglue_android.cmake: runtime and GPU plugin whole, SDL_main entry), with a placeholder app instead of
# the generated game code, which is not in the repository. Proves the platform layer links for bionic; it is not
# meant to run.
cmake_minimum_required(VERSION 3.25)
project(rex_android_smoke LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../sdk" rexglue)

add_library(main SHARED smoke_app.cpp)
target_link_libraries(main PRIVATE rexruntime)
rexglue_configure_target(main GPU_PLUGINS xenos)

# The app's Android-only sources that need no generated game code, compiled (not linked) so CI catches their errors
# without the MK9_XEX_URL secret: the file check (with the real game file list and settings compiled in, as the APK
# does) and the quality presets.
set(_mk9_app "${CMAKE_CURRENT_SOURCE_DIR}/../../app")
file(READ "${_mk9_app}/mk9_android_defaults.toml" MK9_BUILTIN_CONFIG)
file(READ "${_mk9_app}/mk9_android.toml" MK9_PLAYER_CONFIG)
file(READ "${_mk9_app}/mk9_game_files.txt" MK9_GAME_FILES)
configure_file("${_mk9_app}/src/mk9_builtin_config.h.in" "${CMAKE_CURRENT_BINARY_DIR}/builtin_config/mk9_builtin_config.h"
               @ONLY)
add_library(mk9_android_sources OBJECT "${_mk9_app}/src/mk9_file_check.cpp" "${_mk9_app}/src/mk9_android_presets.cpp"
            "${_mk9_app}/src/mk9_android_jni.cpp")
target_include_directories(mk9_android_sources PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/builtin_config")
target_compile_definitions(mk9_android_sources PRIVATE MK9_BUILTIN_CONFIG=1)
target_link_libraries(mk9_android_sources PRIVATE rexruntime SDL3::SDL3)
