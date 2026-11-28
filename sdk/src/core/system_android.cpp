/**
 * @file        core/system_android.cpp
 * @brief       Android pieces of the core layer bionic or the Xenia-heritage branches need
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/platform.h>

#if REX_PLATFORM_ANDROID

#include <android/api-level.h>
#include <sys/sysinfo.h>

#include <atomic>
#include <cstdlib>
#include <string>
#include <string_view>

#include <rex/filesystem.h>
#include <rex/main_android.h>
#include <rex/memory/utils.h>
#include <rex/system.h>
#include <rex/thread.h>

namespace rex {

int GetAndroidApiLevel() {
  static std::atomic<int> level{0};
  int value = level.load(std::memory_order_relaxed);
  if (!value) {
    value = android_get_device_api_level();
    level.store(value, std::memory_order_relaxed);
  }
  return value;
}

namespace {
std::filesystem::path& DataFolder() {
  static std::filesystem::path folder;
  return folder;
}
}  // namespace

void SetAndroidDataFolder(const std::filesystem::path& folder) { DataFolder() = folder; }

const std::filesystem::path& GetAndroidDataFolder() {
  auto& folder = DataFolder();
  if (folder.empty()) {
    if (const char* env = std::getenv("REX_ANDROID_DATA_DIR"); env && *env) {
      folder = env;
    }
  }
  return folder;
}

uint64_t GetAndroidTotalMemory() {
  struct sysinfo info {};
  if (sysinfo(&info) != 0) {
    return 0;
  }
  return uint64_t(info.totalram) * uint64_t(info.mem_unit);
}

bool InitializeAndroidSystemForApplicationContext() {
  rex::memory::AndroidInitialize();
  rex::thread::AndroidInitialize();
  return true;
}

void ShutdownAndroidSystem() {
  rex::thread::AndroidShutdown();
  rex::memory::AndroidShutdown();
}

namespace filesystem {

// Game files are plain paths in the app's external files folder; content:// URIs (Storage Access
// Framework) are not used by the port, so they are reported as unsupported.
bool IsAndroidContentUri(const std::string_view source) {
  return source.starts_with("content://");
}

int OpenAndroidContentFileDescriptor(const std::string_view /*uri*/, const char* /*mode*/) {
  return -1;
}

}  // namespace filesystem

}  // namespace rex

#endif  // REX_PLATFORM_ANDROID
