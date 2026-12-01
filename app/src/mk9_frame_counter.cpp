// Counts the frames the game presents and logs the rate every 5 s ("[fps] ..."), so test runs measure speed.
//
// sub_82BF6D58 is the game's Direct3D swap: the only caller of the kernel's VdSwap (import thunk 0x83376194 in
// generated/default/mk9_init.cpp; found 2026-10-20), so it runs once per presented frame. Its callers: sub_82BF73E0,
// sub_826B57F8, sub_82BF1D18, sub_82C0A640.
//
// From usf4-nx's usf4_frame_counter.cpp, without its "[hitch]" breakdown (that needs USF4's GPU/job/limiter wait
// hooks, which MK9 does not have yet): a frame longer than mk9_hitch_log_ms is only reported with its length.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>

#include "sa2_capture.h"
#include "renut_engine/gpu/sa2_renut_yield.h"
#include "renut_engine/perf/mk9_hitch.h"  // ios-port (build 9)

REXCVAR_DEFINE_BOOL(mk9_fps_log, true, "MK9", "Log the game's presented frames per second every 5 s");
REXCVAR_DEFINE_INT32(mk9_hitch_log_ms, 0, "MK9",
                     "Frames longer than this (ms) get a \"[hitch]\" line in logs/perf.txt with what happened that "
                     "frame (pipelines compiled, textures decoded, bytes uploaded, memory warnings, audio underruns). "
                     "0 = off (iOS default 18)");

std::atomic<uint64_t> g_mk9_game_frames{0};

// android-port (2026-11-29): frame-time statistics of the last second, for the performance overlay
// (src/mk9_android_jni.cpp nativeFrameStats): average frame time (ms), 1 % low (fps of the slowest 1 % of frames),
// frames over 36 ms (a 30 fps frame that missed its 33.3 ms slot). Written by the game thread once a second.
std::atomic<float> g_mk9_stat_avg_ms{0.0f};
std::atomic<float> g_mk9_stat_low1_fps{0.0f};
std::atomic<int32_t> g_mk9_stat_over36{0};

extern "C" void RexSwitchPerfHitch(uint64_t start, uint64_t end);  // sdk switch_perf.cpp (PC: me_pc_stubs.cpp)

namespace {

// Frame times (microseconds) of one window, fixed storage (no allocation on the game thread).
struct FrameWindow {
  std::array<uint32_t, 4096> us{};
  uint32_t count = 0;
  void Add(uint64_t dt) {
    if (count < us.size()) us[count++] = uint32_t(std::min<uint64_t>(dt, 0xFFFFFFFFu));
  }
  // avg ms, 1 % low fps (the average of the slowest 1 % of frames, as fps), frames over 36 ms.
  void Stats(double& avg_ms, double& low1_fps, uint32_t& over36) {
    avg_ms = low1_fps = 0;
    over36 = 0;
    if (!count) return;
    uint64_t sum = 0;
    for (uint32_t i = 0; i < count; ++i) {
      sum += us[i];
      if (us[i] > 36000) ++over36;
    }
    avg_ms = double(sum) / count / 1000.0;
    const uint32_t worst = std::max<uint32_t>(1, count / 100);
    std::nth_element(us.begin(), us.begin() + (count - worst), us.begin() + count);
    uint64_t worst_sum = 0;
    for (uint32_t i = count - worst; i < count; ++i) worst_sum += us[i];
    const double worst_ms = double(worst_sum) / worst / 1000.0;
    low1_fps = worst_ms > 0 ? 1000.0 / worst_ms : 0;
    count = 0;
  }
};

void Report() {
  using clock = std::chrono::steady_clock;
  static clock::time_point window_start = clock::now();
  static uint64_t window_frames = 0;
  static uint64_t worst_us = 0;
  static clock::time_point last = clock::now();
  const auto now = clock::now();
  const uint64_t dt = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(now - last).count());
  last = now;
  if (dt > worst_us) worst_us = dt;
  static const uint64_t hitch_us = uint64_t(REXCVAR_GET(mk9_hitch_log_ms)) * 1000;
  // usf4-nx (0.7.4): game frames over 30 ms are stack-sampling windows too (profiling builds).
  if (dt > 30000) {
#if defined(__aarch64__)
    uint64_t end = 0;
    #if defined(__ANDROID__) || defined(__APPLE__)  // ios-port (build 7): CNTVCT on Apple too (mach_absolute_time's)
    asm volatile("mrs %0, cntvct_el0" : "=r"(end));  // Android traps CNTPCT_EL0 at EL0 (SIGILL on Exynos); CNTVCT is allowed
#else
    asm volatile("mrs %0, cntpct_el0" : "=r"(end));
#endif  // libnx's armGetSystemTick, 19.2 MHz
    const uint64_t length = dt * 192 / 10;
    RexSwitchPerfHitch(end > length ? end - length : 0, end);
#endif
  }
  if (hitch_us && dt >= hitch_us) {
    REXLOG_INFO("[hitch] frame {} took {:.1f} ms", g_mk9_game_frames.load(std::memory_order_relaxed), dt / 1000.0);
  }
  // ios-port (build 9): every frame (it resets the per-frame counters); writes a perf.txt line past the threshold.
  if (hitch_us) mk9::hitch::OnGameFrame(dt, g_mk9_game_frames.load(std::memory_order_relaxed));
  ++window_frames;
  static FrameWindow log_window, overlay_window;
  static clock::time_point overlay_start = now;
  log_window.Add(dt);
  overlay_window.Add(dt);
  if (now - overlay_start >= std::chrono::seconds(1)) {
    double avg = 0, low = 0;
    uint32_t over = 0;
    overlay_window.Stats(avg, low, over);
    g_mk9_stat_avg_ms.store(float(avg), std::memory_order_relaxed);
    g_mk9_stat_low1_fps.store(float(low), std::memory_order_relaxed);
    g_mk9_stat_over36.store(int32_t(over), std::memory_order_relaxed);
    overlay_start = now;
  }
  const double elapsed = std::chrono::duration<double>(now - window_start).count();
  if (elapsed >= 5.0) {
    double avg = 0, low = 0;
    uint32_t over = 0;
    log_window.Stats(avg, low, over);
    // At warn level: the release log level (Android) is warn, and this 5 s status line is what test runs measure.
    REXLOG_WARN("[fps] {:.1f} fps over {:.1f} s ({} frames), frame avg {:.1f} ms, 1% low {:.1f} fps, {} frames > 36 ms, "
                "longest {:.1f} ms, total {}",
                window_frames / elapsed, elapsed, window_frames, avg, low, over, worst_us / 1000.0,
                g_mk9_game_frames.load(std::memory_order_relaxed));
    window_start = now;
    window_frames = 0;
    worst_us = 0;
  }
}

}  // namespace

extern "C" REX_FUNC(__imp__sub_82BF6D58);
REX_HOOK_RAW(sub_82BF6D58) {
#if SA2_RENUT_RENDERER
  // sa2_renderer = "renut": Renut's Swap (the frame goes to its render thread; its own lockstep captures). It counts
  // g_sa2_game_frames itself.
  if (::banjo::renut_gpu::Active()) {
    renut_native_sub_82BF6D58(ctx, base);
  } else
#endif
  {
    sa2::capture::BeforeFlip();  // sa2_video_lockstep: the recorder takes every frame (sa2-nx's recorder)
    __imp__sub_82BF6D58(ctx, base);
    g_sa2_game_frames.fetch_add(1, std::memory_order_relaxed);
  }
  g_mk9_game_frames.fetch_add(1, std::memory_order_relaxed);
  if (REXCVAR_GET(mk9_fps_log)) Report();
}
