/* android-port: an empty libmain.so with the real one's soname, so libmk9game.so names libmain.so as DT_NEEDED
   (app/cmake/mk9_android_game_module.cmake). Never shipped; the APK's libmain.so takes its place on the phone. */
int mk9_main_stub_unused;
