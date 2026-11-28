// android-port (2026-11-28): native methods of the app's Java side (android/app/src/main/java/com/markita/mk9).

#include <rex/platform.h>

#if REX_PLATFORM_ANDROID

#include <jni.h>

#include <atomic>
#include <chrono>
#include <cstdint>

extern std::atomic<uint64_t> g_mk9_game_frames;  // src/mk9_frame_counter.cpp

// MK9Activity's performance overlay: frames the game presented per second since the previous call (the UI thread
// calls it once a second).
extern "C" JNIEXPORT jfloat JNICALL Java_com_markita_mk9_MK9Activity_nativeGameFps(JNIEnv*, jclass) {
  using clock = std::chrono::steady_clock;
  static clock::time_point last_time = clock::now();
  static uint64_t last_frames = g_mk9_game_frames.load(std::memory_order_relaxed);
  const clock::time_point now = clock::now();
  const uint64_t frames = g_mk9_game_frames.load(std::memory_order_relaxed);
  const double seconds = std::chrono::duration<double>(now - last_time).count();
  const double fps = seconds > 0.05 ? double(frames - last_frames) / seconds : 0.0;
  last_time = now;
  last_frames = frames;
  return jfloat(fps);
}

#endif  // REX_PLATFORM_ANDROID
