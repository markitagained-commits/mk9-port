/**
 * @file        rex/main_android.h
 * @brief       Android process-level helpers (API level, data folder, initialization order)
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * android-port (2026-11-28): the Xenia-heritage Android branches in threading_posix.cpp and
 * memory_posix.cpp call rex::GetAndroidApiLevel(); this header and core/system_android.cpp provide it.
 */

#pragma once

#include <rex/platform.h>

#if REX_PLATFORM_ANDROID

#include <filesystem>

namespace rex {

/// The device's API level (android_get_device_api_level), cached after the first call.
int GetAndroidApiLevel();

/// The folder that plays the role of "next to the executable" on Android: config (mk9.toml), logs,
/// game_root, saves and caches. Set once at startup from SDL_GetAndroidExternalStoragePath()
/// (/storage/emulated/0/Android/data/<package>/files), or from the REX_ANDROID_DATA_DIR environment
/// variable. Empty until set.
void SetAndroidDataFolder(const std::filesystem::path& folder);
const std::filesystem::path& GetAndroidDataFolder();

/// Total physical memory in bytes (sysinfo), for preset selection on first start.
uint64_t GetAndroidTotalMemory();

}  // namespace rex

#endif  // REX_PLATFORM_ANDROID
