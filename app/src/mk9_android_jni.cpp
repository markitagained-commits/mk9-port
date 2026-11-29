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

extern std::atomic<float> g_mk9_stat_avg_ms;
extern std::atomic<float> g_mk9_stat_low1_fps;
extern std::atomic<int32_t> g_mk9_stat_over36;

// The performance overlay's frame-time line: {average frame ms, 1 % low fps, frames over 36 ms} of the last second
// (mk9_frame_counter.cpp).
extern "C" JNIEXPORT jfloatArray JNICALL Java_com_markita_mk9_MK9Activity_nativeFrameStats(JNIEnv* env, jclass) {
  const jfloat values[3] = {g_mk9_stat_avg_ms.load(std::memory_order_relaxed),
                            g_mk9_stat_low1_fps.load(std::memory_order_relaxed),
                            jfloat(g_mk9_stat_over36.load(std::memory_order_relaxed))};
  jfloatArray out = env->NewFloatArray(3);
  if (out) env->SetFloatArrayRegion(out, 0, 3, values);
  return out;
}

#endif  // REX_PLATFORM_ANDROID
