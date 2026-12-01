// ios-port (build 9): the hitch logger (mk9_hitch.h).
#include "renut_engine/perf/mk9_hitch.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include <SDL3/SDL_events.h>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>

#if !defined(__SWITCH__)
#include <rex/audio/sdl/sdl_audio_driver.h>
#define MK9_HITCH_AUDIO 1
#endif
#if defined(__APPLE__)
#include <mach/mach.h>
#endif

#include "renut_engine/perf/mk9_perf.h"

REXCVAR_DECLARE(int32_t, mk9_hitch_log_ms);  // mk9_frame_counter.cpp

namespace mk9::hitch {
namespace {
std::atomic<const char*> g_phase{"starting"};
std::atomic<uint64_t> g_presents{0};
std::atomic<uint64_t> g_game_frames{0};
std::atomic<bool> g_memory_tight{false};
std::atomic<bool> g_app_paused{false};
std::mutex g_pause_mutex;
std::condition_variable g_pause_cv;
}  // namespace

namespace {

using Clock = std::chrono::steady_clock;

// Since the last game frame (exchanged to 0 there).
std::atomic<uint64_t> f_pipes{0}, f_pipes_rt{0}, f_pipe_ns{0}, f_pipe_max_ns{0}, f_skips{0};
std::atomic<uint64_t> f_tex{0}, f_tex_bytes{0}, f_tex_ns{0}, f_bc{0}, f_bc_bytes{0}, f_bc_ns{0};
std::atomic<uint64_t> f_upload{0}, f_memwarn{0};
std::atomic<uint64_t> f_render_frames{0}, f_render_us_max{0};
// Run totals.
std::atomic<uint64_t> t_hitches{0}, t_pipes{0}, t_pipes_rt{0}, t_skips{0}, t_memwarn{0};

void Max(std::atomic<uint64_t>& a, uint64_t v) {
  uint64_t cur = a.load(std::memory_order_relaxed);
  while (v > cur && !a.compare_exchange_weak(cur, v, std::memory_order_relaxed)) {
  }
}

}  // namespace

int64_t FootprintMb() {
#if defined(__APPLE__)
  task_vm_info_data_t info{};
  mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
  if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS)
    return int64_t(info.phys_footprint >> 20);
  return -1;
#elif defined(__linux__) || defined(__ANDROID__)
  long pages = 0;
  if (FILE* f = std::fopen("/proc/self/statm", "r")) {
    long size = 0;
    if (std::fscanf(f, "%ld %ld", &size, &pages) != 2) pages = 0;
    std::fclose(f);
  }
  return pages > 0 ? int64_t(pages) * sysconf(_SC_PAGESIZE) / (1 << 20) : -1;
#else
  return -1;
#endif
}

namespace {

struct Writer {
  std::mutex mutex;
  std::vector<std::string> lines;
  std::filesystem::path file;
  Clock::time_point start = Clock::now();
  uint64_t dropped = 0;
};
Writer& W() {
  static Writer* w = new Writer;  // never destroyed: the writer thread outlives static destruction
  return *w;
}

void Flush() {
  Writer& w = W();
  std::vector<std::string> lines;
  uint64_t dropped = 0;
  {
    std::lock_guard lock(w.mutex);
    lines.swap(w.lines);
    std::swap(dropped, w.dropped);
  }
  if (lines.empty() && !dropped) return;
  if (FILE* f = std::fopen(w.file.string().c_str(), "ab")) {
    for (const std::string& l : lines) std::fwrite(l.data(), 1, l.size(), f);
    if (dropped) std::fprintf(f, "[hitch] %llu more hitch lines dropped (more than 256 in a second)\n",
                              (unsigned long long)dropped);
    std::fflush(f);
    std::fclose(f);
  }
}

bool SDLCALL OnSdlEvent(void*, SDL_Event* e) {
  if (e->type == SDL_EVENT_LOW_MEMORY) OnMemoryWarning();
  return true;
}

uint32_t Threshold() {
  static const uint32_t ms = uint32_t(std::max(0, REXCVAR_GET(mk9_hitch_log_ms)));
  return ms;
}

void Init() {
  Writer& w = W();
  w.start = Clock::now();
  std::error_code ec;
  const std::filesystem::path logs = rex::filesystem::GetExecutableFolder() / "logs";
  std::filesystem::create_directories(logs, ec);
  w.file = logs / "perf.txt";
  // The full profiler rotates perf.txt itself (perf.prev.txt) and writes its header; without it, the hitch log does.
  if (!mk9::perf::Enabled()) {
    std::filesystem::path prev = logs / "perf.prev.txt";
    if (std::filesystem::exists(w.file, ec)) std::filesystem::rename(w.file, prev, ec);
    const std::time_t now = std::time(nullptr);
    char when[64] = {};
    std::strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S %z", std::localtime(&now));
    if (FILE* f = std::fopen(w.file.string().c_str(), "ab")) {
      std::fprintf(f, "MK9 perf log (hitches only: the full profiler mk9_perf is off), started %s.\n", when);
      std::fclose(f);
    }
  }
  if (FILE* f = std::fopen(w.file.string().c_str(), "ab")) {
    std::fprintf(f,
                 "[hitch] logging game frames over %u ms. Columns: frame index, length, then what happened since the "
                 "previous frame: pipelines built (rt = on the render thread, a stall; max = the longest build), draws "
                 "skipped while a pipeline compiled on a worker, texture levels read (BC = decoded on the CPU), bytes "
                 "uploaded, render-thread frames and the longest one, memory warnings (+ footprint), audio underrun "
                 "frames.\n",
                 Threshold());
    std::fclose(f);
  }
  SDL_AddEventWatch(OnSdlEvent, nullptr);
  std::thread([] {
    for (;;) {
      std::this_thread::sleep_for(std::chrono::seconds(1));
      Flush();
    }
  }).detach();
}

}  // namespace

bool Enabled() {
  static const bool on = [] {
    if (!Threshold()) return false;
    Init();
    return true;
  }();
  return on;
}

void CountPipelineBuilt(uint64_t ns, bool render_thread) {
  f_pipes.fetch_add(1, std::memory_order_relaxed);
  f_pipe_ns.fetch_add(ns, std::memory_order_relaxed);
  Max(f_pipe_max_ns, ns);
  t_pipes.fetch_add(1, std::memory_order_relaxed);
  if (render_thread) {
    f_pipes_rt.fetch_add(1, std::memory_order_relaxed);
    t_pipes_rt.fetch_add(1, std::memory_order_relaxed);
  }
}

void CountAsyncSkip() {
  f_skips.fetch_add(1, std::memory_order_relaxed);
  t_skips.fetch_add(1, std::memory_order_relaxed);
}

void CountTextureRead(uint64_t bytes, uint64_t ns, bool decoded) {
  f_tex.fetch_add(1, std::memory_order_relaxed);
  f_tex_bytes.fetch_add(bytes, std::memory_order_relaxed);
  f_tex_ns.fetch_add(ns, std::memory_order_relaxed);
  if (decoded) {
    f_bc.fetch_add(1, std::memory_order_relaxed);
    f_bc_bytes.fetch_add(bytes, std::memory_order_relaxed);
    f_bc_ns.fetch_add(ns, std::memory_order_relaxed);
  }
}

void CountUploadBytes(uint64_t bytes) { f_upload.fetch_add(bytes, std::memory_order_relaxed); }

void OnMemoryWarning() {
  f_memwarn.fetch_add(1, std::memory_order_relaxed);
  t_memwarn.fetch_add(1, std::memory_order_relaxed);
  // Also a line of its own right away (a memory warning can precede a kill by jetsam).
  if (Enabled()) {
    Writer& w = W();
    char buf[160];
    std::snprintf(buf, sizeof(buf), "[hitch %8.1f s] MEMORY WARNING from the OS, footprint %lld MB\n",
                  std::chrono::duration<double>(Clock::now() - w.start).count(), (long long)FootprintMb());
    std::lock_guard lock(w.mutex);
    w.lines.emplace_back(buf);
  }
}

void OnRenderFrame(double busy_ms) {
  f_render_frames.fetch_add(1, std::memory_order_relaxed);
  Max(f_render_us_max, uint64_t(std::max(0.0, busy_ms) * 1000.0));
}

void OnGameFrame(uint64_t frame_us, uint64_t frame_index) {
  if (g_game_frames.fetch_add(1, std::memory_order_relaxed) == 0) SetPhase("game");
  if (!Enabled()) return;
  const uint64_t pipes = f_pipes.exchange(0, std::memory_order_relaxed);
  const uint64_t pipes_rt = f_pipes_rt.exchange(0, std::memory_order_relaxed);
  const uint64_t pipe_ns = f_pipe_ns.exchange(0, std::memory_order_relaxed);
  const uint64_t pipe_max = f_pipe_max_ns.exchange(0, std::memory_order_relaxed);
  const uint64_t skips = f_skips.exchange(0, std::memory_order_relaxed);
  const uint64_t tex = f_tex.exchange(0, std::memory_order_relaxed);
  const uint64_t tex_bytes = f_tex_bytes.exchange(0, std::memory_order_relaxed);
  const uint64_t tex_ns = f_tex_ns.exchange(0, std::memory_order_relaxed);
  const uint64_t bc = f_bc.exchange(0, std::memory_order_relaxed);
  const uint64_t bc_bytes = f_bc_bytes.exchange(0, std::memory_order_relaxed);
  const uint64_t bc_ns = f_bc_ns.exchange(0, std::memory_order_relaxed);
  const uint64_t upload = f_upload.exchange(0, std::memory_order_relaxed);
  const uint64_t memwarn = f_memwarn.exchange(0, std::memory_order_relaxed);
  const uint64_t rframes = f_render_frames.exchange(0, std::memory_order_relaxed);
  const uint64_t rmax = f_render_us_max.exchange(0, std::memory_order_relaxed);
  uint64_t underrun = 0;
#if defined(MK9_HITCH_AUDIO)
  static uint64_t last_silence = 0;
  const uint64_t silence = rex::audio::sdl::GetOutputStats().frames_silence;
  underrun = silence >= last_silence ? silence - last_silence : 0;
  last_silence = silence;
#endif
  // MK9's cinematics and movies run at their own 30 fps: a steady run of ~33 ms frames is that, not a hitch (one
  // line when such a run starts, none per frame).
  static uint32_t run30 = 0;
  const bool frame30 = frame_us >= 30000 && frame_us <= 37000;
  run30 = frame30 ? run30 + 1 : 0;
  if (frame_us < uint64_t(Threshold()) * 1000) return;
  if (run30 >= 4) {
    if (run30 == 4) Line("[hitch] steady ~33 ms frames (a 30 fps cinematic or movie): not logged until it ends");
    return;
  }
  t_hitches.fetch_add(1, std::memory_order_relaxed);
  Writer& w = W();
  char buf[512];
  const int n = std::snprintf(
      buf, sizeof(buf),
      "[hitch %8.1f s] frame %llu: %.1f ms | pipelines %llu (rt %llu, %.1f ms, max %.1f ms) | async-skipped draws "
      "%llu | textures %llu (%.0f KB, %.1f ms; BC %llu, %.0f KB, %.1f ms) | upload %.0f KB | render frames %llu, max "
      "%.1f ms | memwarn %llu%s | audio underrun frames %llu\n",
      std::chrono::duration<double>(Clock::now() - w.start).count(), (unsigned long long)frame_index,
      frame_us / 1000.0, (unsigned long long)pipes, (unsigned long long)pipes_rt, pipe_ns / 1e6, pipe_max / 1e6,
      (unsigned long long)skips, (unsigned long long)tex, tex_bytes / 1024.0, tex_ns / 1e6, (unsigned long long)bc,
      bc_bytes / 1024.0, bc_ns / 1e6, upload / 1024.0, (unsigned long long)rframes, rmax / 1000.0,
      (unsigned long long)memwarn, memwarn ? (" (footprint " + std::to_string(FootprintMb()) + " MB)").c_str() : "",
      (unsigned long long)underrun);
  if (n <= 0) return;
  std::lock_guard lock(w.mutex);
  if (w.lines.size() < 256)
    w.lines.emplace_back(buf, std::min<size_t>(size_t(n), sizeof(buf) - 1));
  else
    ++w.dropped;
}

void Line(const char* text) {
  if (!Enabled() || !text) return;
  Writer& w = W();
  char head[48];
  std::snprintf(head, sizeof(head), "[%8.1f s] ", std::chrono::duration<double>(Clock::now() - w.start).count());
  std::lock_guard lock(w.mutex);
  w.lines.emplace_back(std::string(head) + text + "\n");
}

void SetPhase(const char* phase) {
  const char* prev = g_phase.exchange(phase ? phase : "?", std::memory_order_relaxed);
  if (prev != phase && phase) {
    char buf[96];
    std::snprintf(buf, sizeof(buf), "[phase] %s", phase);
    Line(buf);
  }
}
const char* Phase() { return g_phase.load(std::memory_order_relaxed); }
void CountPresent() { g_presents.fetch_add(1, std::memory_order_relaxed); }
uint64_t Presents() { return g_presents.load(std::memory_order_relaxed); }
uint64_t GameFrames() { return g_game_frames.load(std::memory_order_relaxed); }
void SetMemoryTight(bool tight) { g_memory_tight.store(tight, std::memory_order_relaxed); }
bool MemoryTight() { return g_memory_tight.load(std::memory_order_relaxed); }

void SetAppPaused(bool paused) {
  {
    std::lock_guard lock(g_pause_mutex);
    g_app_paused.store(paused, std::memory_order_release);
  }
  if (!paused) g_pause_cv.notify_all();
}
bool AppPaused() { return g_app_paused.load(std::memory_order_acquire); }
void WaitWhilePaused() {
  if (!g_app_paused.load(std::memory_order_acquire)) return;
  const auto since = Clock::now();
  {
    std::unique_lock lock(g_pause_mutex);
    g_pause_cv.wait(lock, [] { return !g_app_paused.load(std::memory_order_acquire); });
  }
  char buf[96];
  std::snprintf(buf, sizeof(buf), "[pause] game thread resumed after %.1f s paused",
                std::chrono::duration<double>(Clock::now() - since).count());
  Line(buf);
}

Totals GetTotals() {
  Totals t;
  t.hitches = t_hitches.load(std::memory_order_relaxed);
  t.pipelines_built = t_pipes.load(std::memory_order_relaxed);
  t.pipelines_stalled = t_pipes_rt.load(std::memory_order_relaxed);
  t.async_skips = t_skips.load(std::memory_order_relaxed);
  t.memory_warnings = t_memwarn.load(std::memory_order_relaxed);
  t.threshold_ms = Threshold();
  return t;
}

}  // namespace mk9::hitch
