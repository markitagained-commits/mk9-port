// Mortal Kombat Komplete Edition (Xbox 360): application entry point.

#if !MK9_ANDROID_GAME_MODULE
// android-port: the Android libmain.so holds no generated code; the image layout comes from the game module
// (src/android_game, Mk9App::Create).
#include "generated/default/mk9_init.h"
#endif

#include "mk9_app.h"

REX_DEFINE_APP(mk9, Mk9App::Create)
