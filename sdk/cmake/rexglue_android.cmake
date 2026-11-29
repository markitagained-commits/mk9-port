# ReXGlue on Android (arm64-v8a, NDK clang, bionic). android-port (2026-11-28).
#
# A title is one shared library, libmain.so, that SDL's SDLActivity loads and enters through SDL_main
# (windowed_app_main_sdl.cpp includes SDL_main.h on Android). As on the Switch, rexruntime and the GPU
# plugin are static archives linked whole into it: no plugin is dlopen'ed at run time
# (gpu_plugin_loader.cpp calls rex_gpu_create directly), and objects that only register themselves from
# static constructors (cvars, kernel exports) must not be dropped by the archive search.
#
# Configure with the NDK toolchain (app/CMakePresets.json "android-arm64", or android/app/build.gradle.kts):
#   -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK/build/cmake/android.toolchain.cmake -DANDROID_ABI=arm64-v8a
#   -DANDROID_PLATFORM=android-29

include_guard(GLOBAL)

function(rexglue_android_configure_target target_name)
    cmake_parse_arguments(ARG "" "" "GPU_PLUGINS" ${ARGN})

    get_target_property(_type ${target_name} TYPE)
    if(NOT _type STREQUAL "SHARED_LIBRARY")
        message(FATAL_ERROR "rexglue_android_configure_target: ${target_name} must be add_library(... SHARED) on "
                            "Android (SDLActivity loads libmain.so)")
    endif()
    set_target_properties(${target_name} PROPERTIES OUTPUT_NAME main)

    target_sources(${target_name} PRIVATE
        ${REXGLUE_SHARE_DIR}/windowed_app_main_sdl.cpp
        ${REXGLUE_SHARE_DIR}/rex_app.cpp)
    target_compile_definitions(${target_name} PRIVATE REXGLUE_BUILD_CONFIG="$<CONFIG>")
    target_compile_features(${target_name} PRIVATE cxx_std_23)

    set(_whole "$<TARGET_FILE:rexruntime>")
    set(_libs rexruntime)
    foreach(_plugin IN LISTS ARG_GPU_PLUGINS)
        if(NOT TARGET rexgpu-${_plugin})
            message(FATAL_ERROR "rexglue_android_configure_target: unknown GPU plugin '${_plugin}'")
        endif()
        list(APPEND _whole "$<TARGET_FILE:rexgpu-${_plugin}>")
        list(APPEND _libs rexgpu-${_plugin})
    endforeach()
    string(JOIN "," _whole_csv ${_whole})
    target_link_options(${target_name} PRIVATE
        "LINKER:--whole-archive,${_whole_csv},--no-whole-archive"
        # Export only JNI_OnLoad, SDL_main and Java_* (rexglue_android_exports.map); everything else is local.
        # Do NOT use --exclude-libs,ALL here: SDL3 is a static archive, so it also hid SDL's JNI_OnLoad, SDL never
        # registered SDLActivity's natives, and the app crashed at launch (UnsatisfiedLinkError nativeGetVersion).
        "LINKER:--version-script=${CMAKE_CURRENT_FUNCTION_LIST_DIR}/rexglue_android_exports.map"
        "LINKER:--gc-sections"
        # 16 KB pages (Android 15+ devices may use them; Play requires it for new apps from 2025-11).
        "LINKER:-z,max-page-size=16384")
    set_property(TARGET ${target_name} APPEND PROPERTY LINK_DEPENDS
        ${_whole} "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/rexglue_android_exports.map")

    # Fail the build (instead of the phone) if the exports above go missing again.
    find_program(REXGLUE_ANDROID_READELF NAMES llvm-readelf
                 HINTS "${ANDROID_TOOLCHAIN_ROOT}/bin" "${ANDROID_NDK}/toolchains/llvm/prebuilt/linux-x86_64/bin")
    if(REXGLUE_ANDROID_READELF)
        add_custom_command(TARGET ${target_name} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -DREADELF=${REXGLUE_ANDROID_READELF} -DLIB=$<TARGET_FILE:${target_name}>
                    -P "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/rexglue_android_check_exports.cmake"
            VERBATIM)
    endif()
    target_link_libraries(${target_name} PRIVATE ${_libs} SDL3::SDL3 android log)

    if(TARGET imgui)
        target_include_directories(${target_name} PRIVATE
            $<TARGET_PROPERTY:imgui,INTERFACE_INCLUDE_DIRECTORIES>)
    endif()
endfunction()
