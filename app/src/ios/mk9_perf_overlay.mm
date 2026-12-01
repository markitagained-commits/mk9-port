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
 *
 * Build 9 (owner: the HUD was too big and in the way): compact by default, one small semi-transparent line in the
 * top-left corner of the safe area (clear of Back / Start at the top centre and above the health bars):
 *   "60 fps 16.7 ms | MFX ON | thermal nominal". Long-press it (0.5 s) to expand to the full view (the lines above
 *   plus the busiest threads), long-press again to collapse. mk9_perf_overlay_mode = compact / full picks the start
 *   (the launcher's Off / Compact / Full). The text is re-formatted 4 times a second, not every frame.
 */
#include "ios/mk9_perf_overlay.h"

#include <algorithm>
#include <atomic>
#include <cstdio>

#import <Foundation/Foundation.h>
#include <mach/mach.h>

#include <imgui.h>

#include <SDL3/SDL_events.h>

#include <rex/audio/sdl/sdl_audio_driver.h>
#include <rex/cvar.h>

#include "renut_engine/gpu/backend/metalfx_ios.h"
#include "renut_engine/perf/mk9_perf.h"
#include "renut_engine/perf/mk9_hitch.h"  // build 9
#include "ios/mk9_ios_watch.h"            // build 9: CPU %, presents/s, thermal state name

REXCVAR_DEFINE_STRING(mk9_perf_overlay_mode, "compact", "MK9",
                      "iOS performance overlay: compact (one line, top-left; long-press to expand) or full")
    .allowed({"compact", "full"});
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

// The overlay's box in normalized window coordinates (for the long-press test on SDL's finger events).
std::atomic<float> g_box_x0{0}, g_box_y0{0}, g_box_x1{0}, g_box_y1{0};
std::atomic<bool> g_expanded{false};

struct Press {
  SDL_FingerID finger = 0;
  uint64_t down_ns = 0;
  bool active = false;
};
Press g_press;  // SDL's event thread only

bool Inside(float x, float y) {
  return x >= g_box_x0.load(std::memory_order_relaxed) && x <= g_box_x1.load(std::memory_order_relaxed) &&
         y >= g_box_y0.load(std::memory_order_relaxed) && y <= g_box_y1.load(std::memory_order_relaxed);
}

bool SDLCALL OnTouch(void*, SDL_Event* e) {
  if (e->type == SDL_EVENT_FINGER_DOWN) {
    if (!g_press.active && Inside(e->tfinger.x, e->tfinger.y)) {
      g_press.active = true;
      g_press.finger = e->tfinger.fingerID;
      g_press.down_ns = e->tfinger.timestamp;
    }
  } else if (e->type == SDL_EVENT_FINGER_UP || e->type == SDL_EVENT_FINGER_CANCELED) {
    if (g_press.active && e->tfinger.fingerID == g_press.finger) {
      g_press.active = false;
      const uint64_t held = e->tfinger.timestamp - g_press.down_ns;
      if (e->type == SDL_EVENT_FINGER_UP && held >= 500'000'000ull && Inside(e->tfinger.x, e->tfinger.y))
        g_expanded.store(!g_expanded.load(std::memory_order_relaxed), std::memory_order_relaxed);
    }
  }
  return true;
}

class PerfOverlayDialog final : public rex::ui::ImGuiDialog {
 public:
  explicit PerfOverlayDialog(rex::ui::ImGuiDrawer* drawer) : ImGuiDialog(drawer) {
    g_expanded.store(REXCVAR_GET(mk9_perf_overlay_mode) == "full", std::memory_order_relaxed);
    SDL_AddEventWatch(OnTouch, nullptr);
  }
  ~PerfOverlayDialog() override { SDL_RemoveEventWatch(OnTouch, nullptr); }

 protected:
  void OnDraw(ImGuiIO& io) override {
    if (io.DisplaySize.x <= 0 || io.DisplaySize.y <= 0) return;
    const double now = CFAbsoluteTimeGetCurrent();
    const bool expanded = g_expanded.load(std::memory_order_relaxed);
    if (now - text_at_ >= 0.25 || expanded != was_expanded_) {
      text_at_ = now;
      was_expanded_ = expanded;
      Format(expanded);
    }
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* font = ImGui::GetFont();
    const float W = io.DisplaySize.x, H = io.DisplaySize.y;
    // Top-left of the safe area: 6 % of the width clears the notch side's inset on the XR / 16e (44-47 pt) in
    // either landscape; the very top, above the health bars; Back / Start sit at the top centre.
    const float size = std::max(9.0f, H * (expanded ? 0.024f : 0.021f));
    const float pad = size * 0.3f, lh = size * 1.12f;
    const float x = W * 0.06f, y = H * 0.008f + pad;
    float w = 0;
    for (int i = 0; i < count_; ++i) w = std::max(w, widths_[i]);
    w *= size / measured_size_;
    const float x1 = x + w + pad, y1 = y + count_ * lh + pad;
    dl->AddRectFilled(ImVec2(x - pad, y - pad), ImVec2(x1, y1), ImGui::GetColorU32(ImVec4(0, 0, 0, 0.42f)), pad);
    const ImU32 white = IM_COL32(255, 255, 255, 220);
    for (int i = 0; i < count_; ++i) dl->AddText(font, size, ImVec2(x, y + i * lh), i == 0 ? fps_color_ : white, lines_[i]);
    // A generous touch box (at least ~44 pt tall) for the long-press.
    const float touch_h = std::max(y1, H * 0.12f);
    g_box_x0.store(std::max(0.0f, (x - pad * 4) / W), std::memory_order_relaxed);
    g_box_y0.store(0.0f, std::memory_order_relaxed);
    g_box_x1.store(std::min(1.0f, (x1 + pad * 4) / W), std::memory_order_relaxed);
    g_box_y1.store(std::min(1.0f, touch_h / H), std::memory_order_relaxed);
  }

 private:
  void Format(bool expanded) {
    if (CFAbsoluteTimeGetCurrent() - slow_at_ >= 1.0) {
      slow_at_ = CFAbsoluteTimeGetCurrent();
      task_vm_info_data_t info{};
      mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
      footprint_mb_ = task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) ==
                              KERN_SUCCESS
                          ? int(info.phys_footprint >> 20)
                          : -1;
      // iOS's own names for NSProcessInfo.thermalState (builds 7/8 showed "HOT (throttling)" for serious; iOS does
      // not say whether it throttles, only how hot it is).
      switch (NSProcessInfo.processInfo.thermalState) {
        case NSProcessInfoThermalStateNominal: thermal_ = "nominal"; break;
        case NSProcessInfoThermalStateFair: thermal_ = "fair"; break;
        case NSProcessInfoThermalStateSerious: thermal_ = "SERIOUS"; break;
        case NSProcessInfoThermalStateCritical: thermal_ = "CRITICAL"; break;
        default: thermal_ = "?"; break;
      }
    }
    const float avg_ms = g_mk9_stat_avg_ms.load(std::memory_order_relaxed);
    const float low1 = g_mk9_stat_low1_fps.load(std::memory_order_relaxed);
    const int over36 = g_mk9_stat_over36.load(std::memory_order_relaxed);
    const mk9::perf::Live live = mk9::perf::GetLive();  // zeros while the profiler is off
    const float fps = live.fps > 0 ? live.fps : (avg_ms > 0 ? 1000.0f / avg_ms : 0.0f);
    fps_color_ = fps >= 58 ? IM_COL32(90, 230, 90, 255) : fps >= 45 ? IM_COL32(240, 210, 60, 255)
                                                                  : IM_COL32(240, 80, 70, 255);
    const mk9::ios::watch::Live wl = mk9::ios::watch::Get();
    const bool mfx = renut::gpu::metalfx::MetalFxOn();
    if (!expanded) {
      std::snprintf(lines_[0], sizeof(lines_[0]), "%.0f fps %.1f ms | MFX %s | thermal %s", fps, avg_ms,
                    mfx ? "ON" : "off", thermal_);
      count_ = 1;
    } else {
      std::snprintf(lines_[0], sizeof(lines_[0]), "%.0f FPS (presents %.0f/s)  frame %.1f ms  1%% low %.0f  >36 ms: %d",
                    fps, wl.presents_per_s, avg_ms, low1, over36);
      if (mk9::perf::Running() && live.fps > 0) {
        const float gpu = live.gpu_ms;
        const char* limit = "on pace";
        if (live.frame_ms > 17.5f) {
          const float g = gpu > 0 ? gpu : 0.0f;
          limit = (g >= live.game_ms && g >= live.render_ms) ? "GPU-bound"
                  : (live.game_ms >= live.render_ms)        ? "game-thread-bound"
                                                             : "render-thread-bound";
        }
        if (gpu >= 0)
          std::snprintf(lines_[1], sizeof(lines_[1]), "game %.1f | render %.1f | GPU %.1f ms  %s", live.game_ms,
                        live.render_ms, gpu, limit);
        else
          std::snprintf(lines_[1], sizeof(lines_[1]), "game %.1f | render %.1f | GPU n/a  %s", live.game_ms,
                        live.render_ms, limit);
      } else {
        std::snprintf(lines_[1], sizeof(lines_[1]), "game | render | GPU ms: starting...");
      }
      const uint32_t rs = g_mk9_render_size.load(std::memory_order_relaxed);
      const rex::audio::sdl::OutputStats audio = rex::audio::sdl::GetOutputStats();
      std::snprintf(lines_[2], sizeof(lines_[2]), "render %ux%u  RAM %d MB (%d free)  thermal %s  CPU %d%%  underruns %llu",
                    rs >> 16, rs & 0xFFFF, footprint_mb_, wl.available_mb, thermal_, wl.cpu_total_pct,
                    (unsigned long long)audio.frames_silence);
      std::snprintf(lines_[3], sizeof(lines_[3]), "%s", renut::gpu::metalfx::StatusLine());
      const mk9::hitch::Totals ht = mk9::hitch::GetTotals();
      std::snprintf(lines_[4], sizeof(lines_[4]), "hitches >%u ms: %llu  pipelines: %llu (stalls %llu)  async-skipped %llu%s",
                    ht.threshold_ms, (unsigned long long)ht.hitches, (unsigned long long)ht.pipelines_built,
                    (unsigned long long)ht.pipelines_stalled, (unsigned long long)ht.async_skips,
                    ht.memory_warnings ? "  MEMORY WARNING" : "");
      std::snprintf(lines_[5], sizeof(lines_[5]), "%s  |  %s", mk9::hitch::Phase(),
                    wl.top_threads[0] ? wl.top_threads : "-");
      count_ = 6;
    }
    ImFont* font = ImGui::GetFont();
    measured_size_ = 16.0f;  // widths scale linearly with the size: measured once at 16, scaled when drawn
    for (int i = 0; i < count_; ++i) widths_[i] = font->CalcTextSizeA(measured_size_, 1e9f, 0.0f, lines_[i]).x;
  }

  double text_at_ = -1, slow_at_ = -10;
  bool was_expanded_ = false;
  int footprint_mb_ = -1;
  const char* thermal_ = "?";
  char lines_[6][256] = {};
  float widths_[6] = {};
  float measured_size_ = 13.0f;
  int count_ = 0;
  ImU32 fps_color_ = IM_COL32(255, 255, 255, 255);
};

}  // namespace

std::unique_ptr<rex::ui::ImGuiDialog> CreatePerfOverlay(rex::ui::ImGuiDrawer* drawer) {
  if (!REXCVAR_GET(mk9_perf_overlay) || !drawer) return nullptr;
  return std::make_unique<PerfOverlayDialog>(drawer);
}

}  // namespace mk9::ios
