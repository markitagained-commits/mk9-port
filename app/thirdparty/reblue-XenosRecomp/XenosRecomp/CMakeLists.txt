project(XenosRecomp)

if (WIN32)
    option(XENOS_RECOMP_DXIL "Generate DXIL shader cache" ON)
endif()

option(XENOS_RECOMP_RENUT "Recompile for reNut (Banjo-Kazooie: Nuts & Bolts)" OFF)
# android-port (2026-11-28): no native DXC on the host (aarch64 Linux): compile through a separate DXC process
# (tools/linux/dxc_pipe/dxc_server.cpp, an x86_64 build run with box64) named by XENOS_RECOMP_DXC_SERVER at run time.
option(XENOS_RECOMP_DXC_PIPE "Compile shaders through an external DXC server process" OFF)

set(SMOLV_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../thirdparty/smol-v/source")

add_executable(XenosRecomp 
    constant_table.h
    dxc_compiler.cpp
    dxc_compiler.h
    main.cpp
    pch.h
    shader.h
    shader_code.h
    shader_recompiler.cpp
    shader_recompiler.h
    "${SMOLV_SOURCE_DIR}/smolv.cpp")

if (XENOS_RECOMP_DXC_PIPE)
    target_compile_definitions(XenosRecomp PRIVATE XENOS_RECOMP_DXC_PIPE)
else()
    target_link_libraries(XenosRecomp PRIVATE Microsoft::DirectXShaderCompiler)
endif()

# libstdc++ runs std::execution::par_unseq serially without TBB: with it, one shader per worker thread.
if (NOT WIN32)
    find_package(TBB QUIET)
    if (TBB_FOUND)
        target_link_libraries(XenosRecomp PRIVATE TBB::tbb)
    endif()
endif()

target_link_libraries(XenosRecomp PRIVATE
    xxHash::xxhash
    libzstd_static
    fmt::fmt)

target_include_directories(XenosRecomp PRIVATE ${SMOLV_SOURCE_DIR})

target_precompile_headers(XenosRecomp PRIVATE pch.h)

if (CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
    target_compile_options(XenosRecomp PRIVATE -Wno-switch -Wno-unused-variable -Wno-null-arithmetic -fms-extensions)

    include(CheckCXXSymbolExists)
    check_cxx_symbol_exists(_LIBCPP_VERSION version LIBCPP)
    if(LIBCPP)
        # Allows using std::execution
        target_compile_options(XenosRecomp PRIVATE -fexperimental-library)
    endif()
endif()

if (WIN32)
    target_compile_definitions(XenosRecomp PRIVATE _CRT_SECURE_NO_WARNINGS)
    add_custom_command(TARGET XenosRecomp POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_RUNTIME_DLLS:XenosRecomp> $<TARGET_FILE_DIR:XenosRecomp>
        COMMAND_EXPAND_LISTS
    )
endif()

if (XENOS_RECOMP_DXIL)
    target_compile_definitions(XenosRecomp PRIVATE XENOS_RECOMP_DXIL)
    target_link_libraries(XenosRecomp PRIVATE Microsoft::DXIL)
endif()

if (XENOS_RECOMP_RENUT)
    target_compile_definitions(XenosRecomp PRIVATE RENUT_RECOMP)
endif()
