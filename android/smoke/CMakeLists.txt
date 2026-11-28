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
