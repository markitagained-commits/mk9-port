# Post-build guard: fail the build if libmain.so does not export what SDLActivity needs.
# Usage: cmake -DREADELF=<llvm-readelf> -DLIB=<libmain.so> -P rexglue_android_check_exports.cmake
execute_process(COMMAND "${READELF}" --dyn-syms -W "${LIB}" OUTPUT_VARIABLE _syms RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "check_exports: ${READELF} failed on ${LIB}")
endif()
foreach(_sym JNI_OnLoad SDL_main)
    if(NOT _syms MATCHES "[ \t]${_sym}\n")
        message(FATAL_ERROR "check_exports: ${LIB} does not export ${_sym}. SDLActivity will crash on launch "
                            "(UnsatisfiedLinkError nativeGetVersion). See sdk/cmake/rexglue_android_exports.map.")
    endif()
endforeach()
message(STATUS "check_exports: JNI_OnLoad and SDL_main exported from ${LIB}")
