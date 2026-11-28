# android-port (2026-11-28): libmk9game.so, the game module (MK9_ANDROID_TARGET = game; docs/android-game-module.md).
#
# Built ONLY on the player's own machine, from their own disc: the code generated from default.xex (tools/codegen.sh)
# and, optionally, Renut's shader cache translated from the disc by a PC (Linux) build of this tree. Nothing of it is
# ever uploaded or distributed; the player copies the .so to the phone and imports it in the launcher.
#
#   cmake -S app -B out/android-game -G Ninja -DMK9_ANDROID_TARGET=game \
#         -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake -DANDROID_ABI=arm64-v8a \
#         -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_static -DCMAKE_BUILD_TYPE=Release \
#         -DMK9_GAME_SHADER_CACHE_CPP=out/pc/renut_gpu/shader_cache.cpp
#   cmake --build out/android-game --target mk9game        # -> out/android-game/libmk9game.so
#
# It is linked against a stub libmain.so (same soname, no code): the runtime symbols the generated code calls stay
# undefined and the dynamic linker binds them to the APK's libmain.so when the launcher's game loads the module.
if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/generated/rexglue.cmake")
    message(FATAL_ERROR "app/generated is missing: run tools/codegen.sh on your own default.xex first")
endif()
include(generated/rexglue.cmake)
find_package(Python3 COMPONENTS Interpreter REQUIRED)
set(_mk9_root "${CMAKE_CURRENT_SOURCE_DIR}/..")

set(MK9_GAME_XEX "${_mk9_root}/assets/game_root/default.xex" CACHE FILEPATH
    "The default.xex the code was generated from (its SHA-256 goes into the module)")
if(NOT EXISTS "${MK9_GAME_XEX}")
    message(FATAL_ERROR "No ${MK9_GAME_XEX}: the module records which default.xex it was generated from")
endif()
file(SHA256 "${MK9_GAME_XEX}" MK9_GAME_XEX_SHA256)
execute_process(COMMAND "${Python3_EXECUTABLE}" "${_mk9_root}/tools/android_game_abi.py" abi-id
                OUTPUT_VARIABLE MK9_GAME_ABI_ID OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND git -C "${_mk9_root}" rev-parse HEAD OUTPUT_VARIABLE MK9_PORT_COMMIT
                OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
set(MK9_GAME_SHADER_CACHE_CPP "" CACHE FILEPATH
    "Renut's shader cache from a PC (Linux) build of this tree on the same disc (out/pc/renut_gpu/shader_cache.cpp)")
message(STATUS "mk9: game module, xex ${MK9_GAME_XEX_SHA256}, ABI id ${MK9_GAME_ABI_ID}")

# The generated code, compiled as the one-binary Android build compiles it.
add_library(mk9_recomp OBJECT ${REXGLUE_ENTRYPOINT_GENERATED_SOURCES})
target_include_directories(mk9_recomp PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src"
                                              "${REXGLUE_ENTRYPOINT_INCLUDE_DIR}")
target_link_libraries(mk9_recomp PRIVATE rex::runtime)
rexglue_apply_target_settings(mk9_recomp)
rexglue_apply_recomp_settings(mk9_recomp "${REXGLUE_ENTRYPOINT_INCLUDE_DIR}/mk9_pch.h")
set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/generated/default/mk9_register.cpp" APPEND PROPERTY
             COMPILE_OPTIONS -O0)
option(MK9_ANDROID_GAME_O2 "Generated game code at -O2 instead of -Os (Android)" OFF)
option(MK9_ANDROID_LTO "ThinLTO of the game code (Android)" ON)
target_compile_options(mk9_recomp PRIVATE -ffp-contract=off -fno-strict-aliasing -ffunction-sections -fdata-sections)
if(NOT MK9_ANDROID_GAME_O2)
    target_compile_options(mk9_recomp PRIVATE -Os)
endif()

# The C ABI: entry, hook slots (from app/android/game_abi_hooks.txt), the shader cache.
set(_gen "${CMAKE_CURRENT_BINARY_DIR}/android_game")
add_custom_command(OUTPUT "${_gen}/mk9_game_hooks.c"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_gen}"
    COMMAND "${Python3_EXECUTABLE}" "${_mk9_root}/tools/android_game_abi.py" game-hooks
            --hooks "${CMAKE_CURRENT_SOURCE_DIR}/android/game_abi_hooks.txt" --out-c "${_gen}/mk9_game_hooks.c"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/android/game_abi_hooks.txt" "${_mk9_root}/tools/android_game_abi.py"
    VERBATIM)
enable_language(C)
add_library(mk9game_glue OBJECT "${CMAKE_CURRENT_SOURCE_DIR}/src/android_game/mk9_game_module.cpp"
                                "${_gen}/mk9_game_hooks.c")
target_include_directories(mk9game_glue PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/android_game" "${CMAKE_CURRENT_SOURCE_DIR}/src/renut_engine/gpu/shaders"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/renut_engine" "${REXGLUE_ENTRYPOINT_INCLUDE_DIR}")
target_link_libraries(mk9game_glue PRIVATE rex::runtime)
target_compile_definitions(mk9game_glue PRIVATE MK9_GAME_ABI_ID="${MK9_GAME_ABI_ID}"
    MK9_GAME_XEX_SHA256="${MK9_GAME_XEX_SHA256}" MK9_PORT_COMMIT="${MK9_PORT_COMMIT}"
    MK9_GAME_BUILD_INFO="NDK clang ${CMAKE_CXX_COMPILER_VERSION}")
if(MK9_GAME_SHADER_CACHE_CPP)
    if(NOT EXISTS "${MK9_GAME_SHADER_CACHE_CPP}")
        message(FATAL_ERROR "No ${MK9_GAME_SHADER_CACHE_CPP}")
    endif()
    target_sources(mk9game_glue PRIVATE "${MK9_GAME_SHADER_CACHE_CPP}")
    set_source_files_properties("${MK9_GAME_SHADER_CACHE_CPP}" PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
    target_compile_definitions(mk9game_glue PRIVATE MK9_GAME_SHADER_CACHE=1)
else()
    message(WARNING "mk9: no MK9_GAME_SHADER_CACHE_CPP: the module has no Renut shader cache (docs/android-game-module.md)")
    target_compile_definitions(mk9game_glue PRIVATE MK9_GAME_SHADER_CACHE=0)
endif()

# Stub with libmain.so's soname: the module's DT_NEEDED, satisfied on the phone by the APK's real libmain.so.
add_library(mk9_main_stub SHARED "${CMAKE_CURRENT_SOURCE_DIR}/src/android_game/mk9_main_stub.c")
set_target_properties(mk9_main_stub PROPERTIES OUTPUT_NAME main LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/stub")

add_library(mk9game SHARED $<TARGET_OBJECTS:mk9_recomp> $<TARGET_OBJECTS:mk9game_glue>)
add_dependencies(mk9game mk9_recomp mk9game_glue)
set_target_properties(mk9game PROPERTIES OUTPUT_NAME mk9game LINKER_LANGUAGE CXX)
target_link_libraries(mk9game PRIVATE mk9_main_stub log)
target_link_options(mk9game PRIVATE
    # The runtime's symbols come from libmain.so at load time.
    "LINKER:-z,undefs"
    # The game's own functions bind inside the module (no PLT for ~40,000 direct calls); data stays interposable.
    "LINKER:-Bsymbolic-functions"
    "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/android/libmk9game.map"
    "LINKER:--gc-sections" "LINKER:-z,max-page-size=16384")
if(MK9_ANDROID_LTO)
    target_compile_options(mk9_recomp PRIVATE -flto=thin)
    target_compile_options(mk9game_glue PRIVATE -flto=thin)
    target_link_options(mk9game PRIVATE -flto=thin "LINKER:--thinlto-jobs=4")
endif()
