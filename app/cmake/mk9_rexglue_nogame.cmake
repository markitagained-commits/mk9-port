# android-port (2026-11-28): the SDK for the code-free libmain.so (MK9_ANDROID_TARGET = main). What
# generated/rexglue.cmake (sdk/resources/templates/init/rexglue_cmake.inja) does, minus everything about generated
# code: libmain.so is built without app/generated, even when a local codegen has filled it, so the APK the public CI
# makes cannot carry game code by accident.
set(REXSDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../sdk" CACHE PATH "Path to the ReXGlue SDK source tree")
add_subdirectory("${REXSDK_DIR}" rexglue-sdk)
message(STATUS "mk9: Android libmain.so without generated code (the game is libmk9game.so, docs/android-game-module.md)")

set(REXGLUE_RECOMP_OPTIONS "")
set(REXGLUE_ENTRYPOINT_GENERATED_SOURCES "")
set(REXGLUE_ENTRYPOINT_INCLUDE_DIR "")

macro(rexglue_setup_target target_name)
    target_include_directories(${target_name} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(${target_name} PRIVATE rex::runtime)
    rexglue_configure_target(${target_name} ${ARGN})
endmacro()
set(REXGLUE_ANDROID_EXPORT_RUNTIME ON)
