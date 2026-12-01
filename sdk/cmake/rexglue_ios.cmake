#==========================================================
# rexglue_ios.cmake - ios-port (2026-11-30)
#
# The iOS host app: one MACOSX_BUNDLE executable with the runtime and the GPU plugin linked whole (iOS loads no
# plugins at run time), SDL3 static (its UIApplicationMain calls the title's SDL_main), and MoltenVK linked
# statically from prebuilt iPhoneOS archives (REXGLUE_MOLTENVK_IOS_LIB_DIR: libMoltenVK.a, libMoltenVK_Common.a,
# libMoltenVK_ShaderConverter.a, libspirv-cross.a, libSPIRV-Tools.a; built by ci/moltenvk-ios in the iOS workflow).
#==========================================================
include_guard(GLOBAL)

set(REXGLUE_MOLTENVK_IOS_LIB_DIR "$ENV{MK9_MOLTENVK_IOS_LIB_DIR}" CACHE PATH
    "Directory with the static iPhoneOS MoltenVK / SPIRV-Cross / SPIRV-Tools archives")

function(rexglue_ios_configure_target target_name)
    cmake_parse_arguments(ARG "" "" "GPU_PLUGINS" ${ARGN})

    get_target_property(_type ${target_name} TYPE)
    if(NOT _type STREQUAL "EXECUTABLE")
        message(FATAL_ERROR "rexglue_ios_configure_target: ${target_name} must be add_executable(... MACOSX_BUNDLE)")
    endif()

    target_sources(${target_name} PRIVATE
        ${REXGLUE_SHARE_DIR}/windowed_app_main_sdl.cpp
        ${REXGLUE_SHARE_DIR}/rex_app.cpp)
    target_compile_definitions(${target_name} PRIVATE REXGLUE_BUILD_CONFIG="$<CONFIG>")
    target_compile_features(${target_name} PRIVATE cxx_std_23)

    set(_libs rexruntime)
    set(_force_load "LINKER:-force_load,$<TARGET_FILE:rexruntime>")
    foreach(_plugin IN LISTS ARG_GPU_PLUGINS)
        if(NOT TARGET rexgpu-${_plugin})
            message(FATAL_ERROR "rexglue_ios_configure_target: unknown GPU plugin '${_plugin}'")
        endif()
        list(APPEND _libs rexgpu-${_plugin})
        list(APPEND _force_load "LINKER:-force_load,$<TARGET_FILE:rexgpu-${_plugin}>")
    endforeach()
    target_link_options(${target_name} PRIVATE ${_force_load} "LINKER:-dead_strip")
    target_link_libraries(${target_name} PRIVATE ${_libs} SDL3::SDL3)

    if(NOT REXGLUE_MOLTENVK_IOS_LIB_DIR OR NOT EXISTS "${REXGLUE_MOLTENVK_IOS_LIB_DIR}/libMoltenVK.a")
        message(FATAL_ERROR "rexglue_ios: set REXGLUE_MOLTENVK_IOS_LIB_DIR (or MK9_MOLTENVK_IOS_LIB_DIR) to the "
                            "prebuilt iPhoneOS MoltenVK archives (got '${REXGLUE_MOLTENVK_IOS_LIB_DIR}')")
    endif()
    # libMoltenVK.a is linked whole (-force_load) and only that way (not also as a plain archive: no duplicate
    # symbols). Its Objective-C categories (CAMetalLayer+MoltenVK naturalDrawableSizeMVK / setDrawableSizeMVK...,
    # MTLSamplerDescriptor+, MTLRenderPipelineDescriptor+, NSMutableString+) define no symbol anything references, so
    # a plain static link dropped them and the IPA died with "-[CAMetalLayer naturalDrawableSizeMVK]: unrecognized
    # selector" (run 46443335884: the binary had no __objc_catlist at all). -ObjC also loads every archive member that
    # defines an Objective-C class or category (SDL3's UIKit classes; no other archive here has categories).
    target_link_options(${target_name} PRIVATE
        "LINKER:-force_load,${REXGLUE_MOLTENVK_IOS_LIB_DIR}/libMoltenVK.a" "LINKER:-ObjC")
    foreach(_a MoltenVK_ShaderConverter MoltenVK_Common spirv-cross SPIRV-Tools)
        target_link_libraries(${target_name} PRIVATE "${REXGLUE_MOLTENVK_IOS_LIB_DIR}/lib${_a}.a")
    endforeach()
    set_property(TARGET ${target_name} APPEND PROPERTY LINK_DEPENDS "${REXGLUE_MOLTENVK_IOS_LIB_DIR}/libMoltenVK.a")
    target_link_libraries(${target_name} PRIVATE c++
        "-framework Foundation" "-framework UIKit" "-framework Metal" "-framework QuartzCore"
        "-framework IOSurface" "-framework CoreGraphics" "-framework GameController" "-framework AVFoundation"
        "-framework AudioToolbox" "-framework CoreAudio" "-framework CoreMotion" "-framework CoreHaptics"
        "-framework CoreFoundation" "-framework CoreVideo" "-framework Security"
        "-framework UniformTypeIdentifiers"
        # build 8: MPSImageBilinearScale for the output-resolution / supersampling passes (metalfx_ios.mm).
        "-framework MetalPerformanceShaders"
        # build 9: MetricKit crash / exit reports (app/src/ios/mk9_ios_watch.mm).
        "-framework MetricKit"
        # MetalFX exists from iOS 16; weak so the app still starts on iOS 15 (the scaler is then never created).
        "-weak_framework MetalFX")

    if(TARGET imgui)
        target_include_directories(${target_name} PRIVATE
            $<TARGET_PROPERTY:imgui,INTERFACE_INCLUDE_DIRECTORIES>)
    endif()
endfunction()
