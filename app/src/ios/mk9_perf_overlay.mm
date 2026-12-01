/**
 * @file    ios/mk9_perf_overlay.mm
 * @brief   ios-port (build 7): the on-screen performance overlay (Android's FPS overlay, drawn with ImGui on iOS).
 *
 * Shown when mk9_perf_overlay is true (the launcher's "Performance overlay" switch). Top centre, below Back/Start:
 *   line 1  FPS (green at 58+, yellow at 45+, red below), frame time avg, 1 % low, frames over 36 ms
 *           (mk9_frame_counter.cpp: the game's own Swap, measured without the profiler)
 *   line 2  game thread CPU | render thread busy | GPU ms a frame and which one is the limit (renut_engine/perf
 *           mk9_perf; the launcher turns the profiler on with the overlay. GPU "n/a" when MoltenVK gives no
 *           timestamps)
 *   line 4  (build 8) the output scaler: MetalFX / bilinear, render -> output, supersampling, screen size
 *   line 3  render resolution, memory footprint (what jetsam counts), thermal state, audio underruns (SDL output)
 *   line 5  (build 9) hitches (frames over mk9_hitch_log_ms), pipelines compiled since start (render-thread stalls),
 *           draws skipped while a pipeline compiled in the background, memory warnings
 * Reads atomics once a frame, formats ~3 short lines into a fixed buffer: no allocation per frame.
 */
#include "ios/mk9_perf_overlay.h"

#include <algorithm>
#include <atomic>
#include <cstdio>

#import <Foundation/Foundation.h>
#include <mach/mach.h>

#include <imgui.h>

#include <rex/audio/sdl/sdl_audio_driver.h>
#include <rex/cvar.h>

#include "renut_engine/gpu/backend/metalfx_ios.h"
#include "renut_engine/perf/mk9_perf.h"
#include "renut_engine/perf/mk9_hitch.h"  // build 9
#include "ios/mk9_ios_watch.h"            // build 9: CPU %, presents/s, thermal state name

REXCVAR_DEFINE_BOOL(mk9_perf_overlay, false, "MK9",
                    "iOS: performance overlay at the top of the screen (FPS, frame times, game/render/GPU ms, "
                    "memory, heat, audio underruns). The launcher's switch sets it, with mk9_perf = 1 for the "
                    "per-thread and GPU times");

extern std::atomic<float> g_mk9_stat_avg_ms;     // mk9_frame_counter.cpp
extern std::atomic<float> g_mk9_stat_low1_fps;   // mk9_frame_counter.cpp
extern std::atomic<int32_t> g_mk9_stat_over36;   // mk9_frame_counter.cpp
extern std::atomic<uint32_t> g_mk9_render_size;  // renut_engine/gpu/render/surfaces.cpp

namespace mk9::ios {

namespace {

class PerfOverlayDialog final : public rex::ui::ImGuiDialog {
 public:
  explicit PerfOverlayDialog(rex::ui::ImGuiDrawer* drawer) : ImGuiDialog(drawer) {}

 protected:
  void OnDraw(ImGuiIO& io) override {
    if (io.DisplaySize.x <= 0 || io.DisplaySize.y <= 0) return;
    // Slow values (memory, heat) once a second; the rest each frame (atomics only).
    const double now = CFAbsoluteTimeGetCurrent();
    if (now - slow_at_ >= 1.0) {
      slow_at_ = now;
      task_vm_info_data_t info{};
      mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
      footprint_mb_ = task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) ==
                              KERN_SUCCESS
                          ? int(info.phys_footprint >> 20)
                          : -1;
      // build 9: iOS's own names for NSProcessInfo.thermalState (builds 7/8 showed "HOT (throttling)" for
      // serious; iOS does not say whether it is throttling, only how hot it is).
      switch (NSProcessInfo.processInfo.thermalState) {
        case NSProcessInfoThermalStateNominal: thermal_ = "thermal nominal"; break;
        case NSProcessInfoThermalStateFair: thermal_ = "thermal fair"; break;
        case NSProcessInfoThermalStateSerious: thermal_ = "thermal SERIOUS"; break;
        case NSProcessInfoThermalStateCritical: thermal_ = "thermal CRITICAL"; break;
        default: thermal_ = "thermal ?"; break;
      }
    }

    const float avg_ms = g_mk9_stat_avg_ms.load(std::memory_order_relaxed);
    const float low1 = g_mk9_stat_low1_fps.load(std::memory_order_relaxed);
    const int over36 = g_mk9_stat_over36.load(std::memory_order_relaxed);
    const mk9::perf::Live live = mk9::perf::GetLive();  // zeros while the profiler is off
    const float fps = live.fps > 0 ? live.fps : (avg_ms > 0 ? 1000.0f / avg_ms : 0.0f);

    char l1[128], l2[160], l3[200];
    // build 9: game frames (content) and swap chain presents counted apart; the display refreshes at 60 Hz either way
    // (FIFO keeps the last image up until the next present).
    {
      const mk9::ios::watch::Live w = mk9::ios::watch::Get();
      std::snprintf(l1, sizeof(l1), "%.0f FPS (presents %.0f/s)   frame %.1f ms   1%% low %.0f   >36 ms: %d", fps,
                    w.presents_per_s, avg_ms, low1, over36);
    }
    if (mk9::perf::Running() && live.fps > 0) {
      const float gpu = live.gpu_ms;
      const char* limit = "on pace";
      if (live.frame_ms > 17.5f) {
        const float g = gpu > 0 ? gpu : 0.0f;
        limit = (g >= live.game_ms && g >= live.render_ms) ? "GPU-bound"
                : (live.game_ms >= live.render_ms)        ? "game-thread-bound"
                                                           : "render-thread-bound";
      }
      if (gpu >= 0) {
        std::snprintf(l2, sizeof(l2), "game %.1f | render %.1f | GPU %.1f ms   %s", live.game_ms, live.render_ms, gpu,
                      limit);
      } else {
        std::snprintf(l2, sizeof(l2), "game %.1f | render %.1f | GPU n/a   %s", live.game_ms, live.render_ms, limit);
      }
    } else {
      std::snprintf(l2, sizeof(l2), "game | render | GPU ms: starting...");
    }
    const uint32_t rs = g_mk9_render_size.load(std::memory_order_relaxed);
    const rex::audio::sdl::OutputStats audio = rex::audio::sdl::GetOutputStats();
    char res[32];
    if (rs) {
      std::snprintf(res, sizeof(res), "%ux%u", rs >> 16, rs & 0xFFFF);
    } else {
      std::snprintf(res, sizeof(res), "-");
    }
    const mk9::ios::watch::Live wl = mk9::ios::watch::Get();
    std::snprintf(l3, sizeof(l3), "render %s   RAM %d MB (%d free)   %s   CPU %d%%   audio underruns %llu", res,
                  footprint_mb_, wl.available_mb, thermal_, wl.cpu_total_pct, (unsigned long long)audio.frames_silence);

    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* font = ImGui::GetFont();
    const float size = std::max(10.0f, io.DisplaySize.y * 0.034f);
    // build 8: the output scaler (MetalFX / bilinear, render -> output -> screen, supersampling).
    char l4[256];
    std::snprintf(l4, sizeof(l4), "%s", renut::gpu::metalfx::StatusLine());
    // build 9: the hitch counters.
    const mk9::hitch::Totals ht = mk9::hitch::GetTotals();
    char l5[200];
    std::snprintf(l5, sizeof(l5), "hitches >%u ms: %llu   pipelines compiled: %llu (stalls %llu)   async-skipped %llu%s",
                  ht.threshold_ms, (unsigned long long)ht.hitches, (unsigned long long)ht.pipelines_built,
                  (unsigned long long)ht.pipelines_stalled, (unsigned long long)ht.async_skips,
                  ht.memory_warnings ? "   MEMORY WARNING" : "");
    // build 9: the busiest threads (% of one core) and the phase.
    char l6[200];
    {
      const mk9::ios::watch::Live w = mk9::ios::watch::Get();
      std::snprintf(l6, sizeof(l6), "%s   |   %s", mk9::hitch::Phase(), w.top_threads[0] ? w.top_threads : "-");
    }
    const char* lines[6] = {l1, l2, l3, l4, l5, l6};
    float w = 0;
    for (const char* l : lines) w = std::max(w, font->CalcTextSizeA(size, 1e9f, 0.0f, l).x);
    const float pad = size * 0.4f, lh = size * 1.15f;
    // Top centre, below the touch pad's Back / Start (~ 62 + 46 of 1080 px from the top).
    const float x = (io.DisplaySize.x - w) * 0.5f;
    const float y = io.DisplaySize.y * 0.135f;
    dl->AddRectFilled(ImVec2(x - pad, y - pad), ImVec2(x + w + pad, y + 6 * lh + pad),
                      ImGui::GetColorU32(ImVec4(0, 0, 0, 0.62f)), pad);
    const ImU32 fps_color = fps >= 58 ? IM_COL32(90, 230, 90, 255)
                            : fps >= 45 ? IM_COL32(240, 210, 60, 255)
                                        : IM_COL32(240, 80, 70, 255);
    const ImU32 white = IM_COL32(255, 255, 255, 235);
    for (int i = 0; i < 6; ++i) {
      dl->AddText(font, size, ImVec2(x, y + i * lh), i == 0 ? fps_color : white, lines[i]);
    }
  }

 private:
  double slow_at_ = 0;
  int footprint_mb_ = -1;
  const char* thermal_ = "?";
};

}  // namespace

std::unique_ptr<rex::ui::ImGuiDialog> CreatePerfOverlay(rex::ui::ImGuiDrawer* drawer) {
  if (!REXCVAR_GET(mk9_perf_overlay) || !drawer) return nullptr;
  return std::make_unique<PerfOverlayDialog>(drawer);
}

}  // namespace mk9::ios
