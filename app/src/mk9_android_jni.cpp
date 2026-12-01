// android-port (2026-11-28): native methods of the app's Java side (android/app/src/main/java/com/markita/mk9).

#include <rex/platform.h>

#if REX_PLATFORM_ANDROID

#include <jni.h>

#include <atomic>
#include <chrono>
#include <cstdint>

#include "renut_engine/perf/mk9_perf.h"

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

// android-port (vc8): the overlay's bottleneck line, {fps, frame ms, game thread ms, render thread ms, GPU ms (-1: no
// timestamps), profiler on (1) or off (0)} of the last second (renut_engine/perf/mk9_perf.cpp).
extern "C" JNIEXPORT jfloatArray JNICALL Java_com_markita_mk9_MK9Activity_nativePerfStats(JNIEnv* env, jclass) {
  const bool on = mk9::perf::Running();
  const mk9::perf::Live l = mk9::perf::GetLive();
  // android-port (tester vc13): + {render thread CPU ms, guest draw translation ms, vkQueueSubmit ms, GPU game work ms,
  // GPU present pass ms (-1: not split)} a frame.
  const jfloat values[11] = {l.fps, l.frame_ms, l.game_ms, l.render_ms, l.gpu_ms, on ? 1.0f : 0.0f,
                             l.render_cpu_ms, l.translate_ms, l.submit_ms, l.gpu_work_ms, l.gpu_present_ms};
  jfloatArray out = env->NewFloatArray(11);
  if (out) env->SetFloatArrayRegion(out, 0, 11, values);
  return out;
}

// android-port (tester vc13): the last second's three most expensive kinds of GPU work, one per line ("ms name").
extern "C" JNIEXPORT jstring JNICALL Java_com_markita_mk9_MK9Activity_nativeGpuTop(JNIEnv* env, jclass) {
  const mk9::perf::Live l = mk9::perf::GetLive();
  return env->NewStringUTF(l.gpu_top);
}

namespace renut::gpu {
uint32_t OutputSizePacked();  // present.cpp: the swapchain's image size, width << 16 | height
}

// android-port (tester vc13): the swapchain (output) size, width << 16 | height (0 before the first swapchain).
extern "C" JNIEXPORT jint JNICALL Java_com_markita_mk9_MK9Activity_nativeOutputSize(JNIEnv*, jclass) {
  return jint(renut::gpu::OutputSizePacked());
}

// The activity is finishing: the profiler's summary and samples written now (logs/perf.txt, logs/perf_samples.txt).
extern "C" JNIEXPORT void JNICALL Java_com_markita_mk9_MK9Activity_nativePerfFlush(JNIEnv*, jclass) {
  mk9::perf::Flush("the game was closed");
}

// android-port (tester vc11): a logs export (launcher's Share / Save, the in-game LOG gesture, going to the
// background) is about to zip the files: pending events and the samples written and fsynced now. A no-op before the
// game ran (the profiler is not running).
extern "C" JNIEXPORT void JNICALL Java_com_markita_mk9_CrashReport_nativeLogsSnapshot(JNIEnv* env, jclass,
                                                                                    jstring why) {
  const char* w = why ? env->GetStringUTFChars(why, nullptr) : nullptr;
  mk9::perf::Snapshot(w ? w : "export");
  if (w) env->ReleaseStringUTFChars(why, w);
}

extern std::atomic<uint32_t> g_mk9_render_size;  // renut_engine/gpu/render/surfaces.cpp

// The overlay's resolution line: the game's render resolution (width << 16 | height), 0 before the first frame.
extern "C" JNIEXPORT jint JNICALL Java_com_markita_mk9_MK9Activity_nativeRenderSize(JNIEnv*, jclass) {
  return jint(g_mk9_render_size.load(std::memory_order_relaxed));
}

// PowerManager's thermal status and the battery temperature, every few seconds (perf.txt's cpu line).
extern "C" JNIEXPORT void JNICALL Java_com_markita_mk9_MK9Activity_nativeSetThermal(JNIEnv*, jclass, jint status,
                                                                                     jfloat battery_c) {
  mk9::perf::SetThermal(int(status), float(battery_c));
}

#endif  // REX_PLATFORM_ANDROID
