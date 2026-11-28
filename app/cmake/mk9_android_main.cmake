# android-port (2026-11-28): the code-free libmain.so (MK9_ANDROID_TARGET = main; docs/android-game-module.md).
# Included from app/CMakeLists.txt after the mk9 target exists.
find_package(Python3 COMPONENTS Interpreter REQUIRED)
set(_mk9_root "${CMAKE_CURRENT_SOURCE_DIR}/..")

# The ABI id both libraries compile in (tools/android_game_abi.py abi-id).
execute_process(COMMAND "${Python3_EXECUTABLE}" "${_mk9_root}/tools/android_game_abi.py" abi-id
                OUTPUT_VARIABLE MK9_GAME_ABI_ID OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
message(STATUS "mk9: game module ABI id ${MK9_GAME_ABI_ID}")
target_compile_definitions(mk9 PRIVATE MK9_ANDROID_GAME_MODULE=1 MK9_RENUT_SHADER_CACHE_EXTERNAL=1
                                       MK9_GAME_ABI_ID="${MK9_GAME_ABI_ID}")

# The hooks and the calls into the game, found in libmain.so's own objects right before its link, become a table and
# trampolines (tools/android_game_abi.py scan-main). The object is compiled here and added to the link line.
set(_gen "${CMAKE_CURRENT_BINARY_DIR}/android_game")
set(_imports_c "${_gen}/mk9_main_imports.c")
set(_imports_o "${_gen}/mk9_main_imports.o")
if(CMAKE_C_COMPILER_TARGET)
    set(_triple "${CMAKE_C_COMPILER_TARGET}")
else()
    set(_triple "aarch64-none-linux-android${ANDROID_PLATFORM_LEVEL}")
endif()
set(_nm "${CMAKE_NM}")
if(NOT _nm)
    set(_nm "${ANDROID_TOOLCHAIN_ROOT}/bin/llvm-nm")
endif()
add_custom_command(TARGET mk9 PRE_LINK
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_gen}"
    COMMAND "${Python3_EXECUTABLE}" "${_mk9_root}/tools/android_game_abi.py" scan-main --nm "${_nm}"
            --out-c "${_imports_c}" --out-hooks "${_gen}/game_abi_hooks.txt"
            --check "${CMAKE_CURRENT_SOURCE_DIR}/android/game_abi_hooks.txt"
            "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/mk9.dir" "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/mk9_renut_gpu.dir"
    COMMAND "${CMAKE_C_COMPILER}" "--target=${_triple}" -fPIC -O2 -ffunction-sections
            "-I${CMAKE_CURRENT_SOURCE_DIR}/src/android_game" -c "${_imports_c}" -o "${_imports_o}"
    COMMENT "libmain.so: hook table and trampolines into the game module"
    VERBATIM)
target_link_options(mk9 PRIVATE "${_imports_o}"
    # sub_X / __imp__sub_X stay inside libmain.so: the game module binds its own and reaches ours through slots.
    "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/android/libmain.map")
set_property(TARGET mk9 APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/android/libmain.map")
