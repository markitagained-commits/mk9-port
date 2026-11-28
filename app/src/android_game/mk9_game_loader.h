// android-port (2026-11-28): libmain.so's side of the game module (docs/android-game-module.md).
#pragma once

#include <string>

#include <rex/image_info.h>

struct mk9_game_shader_cache;

namespace mk9::android_game {

// Loads libmk9game.so (path from the MK9_GAME_MODULE environment variable the launcher sets), checks it against this
// build and the player's default.xex, binds the hooks and the calls into the game, and returns the image layout for
// ReXApp. On failure returns false with a message for the player in `error`.
bool Load(rex::PPCImageInfo& out, std::string& error);

// After a successful Load: whether the generated code marks the store cards, and the module's description.
bool StoreCards();
const char* Describe();

// Renut's shader cache in the loaded module, or nullptr.
const mk9_game_shader_cache* ShaderCache();

// This build's ABI id (tools/android_game_abi.py abi-id), also shown by the launcher.
const char* AbiId();

}  // namespace mk9::android_game
