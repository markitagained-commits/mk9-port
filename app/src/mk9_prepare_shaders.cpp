// ios-port (build 9): the "Preparing shaders" screen (mk9_prepare_shaders.h).
#include "mk9_prepare_shaders.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <thread>
#include <utility>

#include <imgui.h>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ui/imgui_dialog.h>

#include "renut_engine/gpu/render/pipeline_prepare.h"  // not pipeline.h: plume is the renderer target's
#include "renut_engine/perf/mk9_hitch.h"
#include "renut_engine/perf/mk9_perf.h"

REXCVAR_DEFINE_BOOL(mk9_prepare_shaders, false, "MK9",
                    "Before the game starts, build every graphics pipeline of this device's pipeline list and the "
                    "shipped one on all cores, with a progress screen (first launch slower, later launches load the "
                    "driver's cache). Pipelines met later in the game are compiled in the background "
                    "(mk9_async_pipelines_vk) and remembered for the next launch");

namespace banjo::renut_gpu {
void SavePipelineCacheNow(const char* why);  // banjo_renut_tuning.cpp
}

namespace mk9::prepare {
namespace {

renut::gpu::PrepareProgress g_progress;
std::chrono::steady_clock::time_point g_start;
int64_t g_footprint_start = -1;

class PrepareDialog final : public rex::ui::ImGuiDialog {
 public:
  explicit PrepareDialog(rex::ui::ImGuiDrawer* drawer) : ImGuiDialog(drawer) {}

 protected:
  void OnDraw(ImGuiIO& io) override {
    const float W = io.DisplaySize.x, H = io.DisplaySize.y;
    if (W <= 0 || H <= 0) return;
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_start).count();
    if (now - mem_at_ >= 0.5) {
      mem_at_ = now;
      footprint_ = mk9::hitch::FootprintMb();
    }
    const uint32_t total = g_progress.total.load(std::memory_order_acquire);
    const uint32_t done = std::min(g_progress.done.load(std::memory_order_acquire), total);
    const uint32_t released = g_progress.released.load(std::memory_order_relaxed);
    const uint32_t failed = g_progress.failed.load(std::memory_order_relaxed);
    const uint32_t threads = g_progress.threads.load(std::memory_order_relaxed);
    const float frac = total ? float(done) / float(total) : 0.0f;

    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* font = ImGui::GetFont();
    // Opaque: covers everything drawn before it (the touch pad).
    dl->AddRectFilled(ImVec2(0, 0), ImVec2(W, H), IM_COL32(12, 14, 20, 255));
    const float title = std::max(14.0f, H * 0.065f), body = std::max(11.0f, H * 0.036f);
    auto centred = [&](float size, float y, ImU32 color, const char* text) {
      const ImVec2 ts = font->CalcTextSizeA(size, 1e9f, 0.0f, text);
      dl->AddText(font, size, ImVec2((W - ts.x) * 0.5f, y), color, text);
    };
    centred(title, H * 0.25f, IM_COL32(255, 255, 255, 255), "Preparing shaders");
    centred(body, H * 0.25f + title * 1.4f, IM_COL32(190, 196, 210, 255),
            "Building every graphics pipeline once, before the game starts. Later launches load them from the cache.");

    // The bar.
    const float bw = W * 0.6f, bh = std::max(10.0f, H * 0.035f), bx = (W - bw) * 0.5f, by = H * 0.5f;
    dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw, by + bh), IM_COL32(45, 50, 64, 255), bh * 0.5f);
    if (frac > 0)
      dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + std::max(bh, bw * frac), by + bh), IM_COL32(64, 168, 255, 255),
                        bh * 0.5f);
    char line[192];
    if (total) {
      std::snprintf(line, sizeof(line), "%u of %u pipelines  (%.0f %%)   %u threads   %.1f s", done, total,
                    frac * 100.0f, threads, now);
    } else {
      std::snprintf(line, sizeof(line), "Reading the pipeline lists...   %.1f s", now);
    }
    centred(body, by + bh * 1.8f, IM_COL32(235, 238, 245, 255), line);
    std::snprintf(line, sizeof(line), "memory %lld MB%s%s", (long long)footprint_,
                  released ? "   (low memory: later ones compiled to the cache only)" : "",
                  failed ? "   some failed (logged)" : "");
    centred(body * 0.85f, by + bh * 1.8f + body * 1.6f, IM_COL32(150, 156, 170, 255), line);
  }

 private:
  double mem_at_ = -1;
  int64_t footprint_ = -1;
};

std::unique_ptr<PrepareDialog> g_dialog;

}  // namespace

bool Enabled() { return REXCVAR_GET(mk9_prepare_shaders); }

void Start(rex::ui::ImGuiDrawer* drawer, std::function<void()> done) {
  g_start = std::chrono::steady_clock::now();
  mk9::hitch::SetPhase("preparing shaders");
  g_footprint_start = mk9::hitch::FootprintMb();
  if (drawer) g_dialog = std::make_unique<PrepareDialog>(drawer);
  std::thread([done = std::move(done)] {
    renut::gpu::PreparePipelines(g_progress);
    const renut::gpu::PrepareProgress& p = g_progress;
    char msg[512];
    std::snprintf(msg, sizeof(msg),
                  "shaders prepared: %u pipelines (%u from this device's list, %u from the shipped list) in %.2f s on "
                  "%u threads: %u kept built, %u compiled to the cache and released (low memory), %u failed; "
                  "footprint %lld -> %lld MB",
                  p.total.load(), p.own.load(), p.seed.load(), p.seconds.load(), p.threads.load(), p.kept.load(),
                  p.released.load(), p.failed.load(), (long long)g_footprint_start,
                  (long long)mk9::hitch::FootprintMb());
    REXLOG_WARN("[mk9] {}", msg);
    mk9::hitch::Line(msg);
    mk9::perf::Event("%s", msg);
    // The driver's cache now holds every compile: on disk before the game starts (a crash later keeps it).
    banjo::renut_gpu::SavePipelineCacheNow("shaders prepared");
    mk9::hitch::SetPhase("starting the game");
    done();
  }).detach();
}

void Finish() { g_dialog.reset(); }

}  // namespace mk9::prepare
