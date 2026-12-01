// android-port (2026-11-29, tester vc8): the built-in profiler (renut_engine/perf/mk9_perf.h says what it writes).
//
// Cost while on: two clock reads per guest draw and per Vulkan submit / descriptor write (plume_perf.h), a relaxed
// atomic add per counted Vulkan call, a mutex per game and render frame, and a 200 Hz SIGPROF per sampled thread
// (CPU-time timers: a thread that sleeps or waits takes no samples and no signals). Off: a relaxed load per counter.

#include "renut_engine/perf/mk9_perf.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <dlfcn.h>
#include <fcntl.h>
#include <link.h>
#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_init.h>

#include <plume_perf.h>
#include <rex/cvar.h>

#include "renut_engine/gpu/backend/gpu_profile.h"  // android-port (vc13): GPU time by kind of work
#include <rex/filesystem.h>
#include <rex/logging.h>

REXCVAR_DEFINE_INT32(mk9_perf, -1, "MK9",
                     "Built-in profiler (logs/perf.txt every 5 s, logs/perf_samples.txt): -1 = on in the tester app "
                     "only, 0 = off, 1 = on")
    .range(-1, 1)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(mk9_perf_sample_hz, 200, "MK9",
                     "Built-in profiler: CPU-time samples a second of the game and render threads (perf_samples.txt); "
                     "0 = no sampling")
    .range(0, 1000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// banjo_renut_tuning.cpp: the persistent pipeline cache written now (android-port, vc8).
namespace banjo::renut_gpu {
void SavePipelineCacheNow(const char *why);
}

namespace renut::gpu {
uint32_t OutputSizePacked();  // present.cpp (android-port vc13): the swapchain's size, width << 16 | height
}

namespace mk9::perf {
namespace {

namespace pp = plume::perf;
using Clock = std::chrono::steady_clock;

uint64_t ThreadCpuNs() {
  timespec ts;
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
  return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
}

// ---- Frame accumulators (game thread, render thread, GPU) ----------------------------------------------------------

struct Acc {
  uint32_t game_frames = 0;
  uint64_t game_cpu_ns = 0;
  double game_wait_ms = 0, frame_ms_sum = 0, frame_ms_max = 0;
  uint32_t render_frames = 0;
  double render_busy_ms = 0;
  uint64_t render_cpu_ns = 0;
  uint32_t gpu_frames = 0;
  double gpu_ms = 0, gpu_ms_max = 0;
  uint32_t split_frames = 0;  // android-port (vc13): frames with the work / present split
  double gpu_work_ms = 0, gpu_present_ms = 0;
  uint32_t over20 = 0, over34 = 0;
  std::array<uint16_t, 8192> frame_us10{};  // frame times in 10 us units (the window's percentiles)
  uint32_t frame_count = 0;
  void AddFrame(double ms) {
    frame_ms_sum += ms;
    frame_ms_max = std::max(frame_ms_max, ms);
    if (ms > 20.0) ++over20;
    if (ms > 34.0) ++over34;
    if (frame_count < frame_us10.size()) frame_us10[frame_count++] = uint16_t(std::min(ms * 100.0, 65535.0));
  }
};

struct RunTotals {
  double seconds = 0;
  uint64_t game_frames = 0, render_frames = 0, gpu_frames = 0;
  double game_cpu_ms = 0, game_wait_ms = 0, render_busy_ms = 0, render_cpu_ms = 0, gpu_ms = 0, frame_ms_max = 0;
  std::array<uint64_t, 256> hist_ms{};  // whole-run frame time histogram, 1 ms buckets (255: 255 ms and more)
  std::array<uint64_t, pp::kCounterCount> counters{};
  uint64_t pipeline_create_max_ns = 0;
  int64_t rss_max_kb = 0, gpu_bytes_max = 0;
  uint32_t windows = 0, bound_gpu = 0, bound_render = 0, bound_game = 0, bound_none = 0;
  double fps_min = 1e9;
};

struct State {
  std::mutex mutex;  // the accumulators
  Acc win, live;
  uint64_t last_game_ns = 0, last_game_cpu = 0, last_render_cpu = 0;
  RunTotals total;
  std::mutex totals_mutex;  // total (the writer thread updates it, Flush reads it)
  std::mutex write_mutex;  // the files
  std::vector<std::string> events;
  std::filesystem::path logs;
  std::string build_id;
  uintptr_t main_lo = 0, main_hi = 0, main_base = 0;
  Clock::time_point start;
  std::atomic<int> thermal_status{-1};
  std::atomic<float> battery_c{-1000.f};
  std::atomic<bool> flushed_final{false};
  Live live_out;
  std::mutex live_mutex;
};
State &S() {
  static State *s = new State;  // never destroyed: the writer thread outlives static destruction
  return *s;
}

// ---- Enabled -----------------------------------------------------------------------------------------------------

bool ReadEnabled() {
  const int32_t v = REXCVAR_GET(mk9_perf);
  if (v >= 0) return v == 1;
  char cmd[256] = {};
  if (FILE *f = std::fopen("/proc/self/cmdline", "rb")) {
    const size_t n = std::fread(cmd, 1, sizeof(cmd) - 1, f);
    cmd[n] = 0;
    std::fclose(f);
  }
  return std::strstr(cmd, ".tester") != nullptr;
}

// ---- The sampler (SIGPROF on per-thread CPU-time timers) ---------------------------------------------------------

constexpr int kThreads = 2;  // 0: game, 1: render
const char *const kThreadName[kThreads] = {"game", "render"};
constexpr uint32_t kTableSize = 16384;  // power of two

struct Table {
  std::atomic<uint64_t> key[kTableSize];
  std::atomic<uint32_t> count[kTableSize];
  std::atomic<uint32_t> dropped{0};
  void Insert(uint64_t pc) {
    uint32_t h = uint32_t((pc >> 2) * 0x9E3779B1u) & (kTableSize - 1);
    for (int probe = 0; probe < 64; ++probe, h = (h + 1) & (kTableSize - 1)) {
      uint64_t k = key[h].load(std::memory_order_relaxed);
      if (k == pc) {
        count[h].fetch_add(1, std::memory_order_relaxed);
        return;
      }
      if (k == 0) {
        if (key[h].compare_exchange_strong(k, pc, std::memory_order_relaxed) || k == pc) {
          count[h].fetch_add(1, std::memory_order_relaxed);
          return;
        }
      }
    }
    dropped.fetch_add(1, std::memory_order_relaxed);
  }
};
struct Sampled {
  Table pc, caller;
  std::atomic<uint64_t> samples{0};
  std::atomic<bool> armed{false};
  timer_t timer{};
};
Sampled *g_sampled = nullptr;
std::atomic<bool> g_running{false};  // Init done
std::atomic<bool> g_sampling{false};

void OnSigprof(int, siginfo_t *si, void *uc) {
  if (!si || si->si_code != SI_TIMER || !g_sampled) return;
  const int slot = si->si_value.sival_int;
  if (slot < 0 || slot >= kThreads) return;
  const ucontext_t *ctx = static_cast<const ucontext_t *>(uc);
#if defined(__aarch64__)
  const uint64_t pc = ctx->uc_mcontext.pc, lr = ctx->uc_mcontext.regs[30];
#elif defined(__x86_64__)
  const uint64_t pc = uint64_t(ctx->uc_mcontext.gregs[REG_RIP]), lr = 0;
#else
  const uint64_t pc = 0, lr = 0;
#endif
  Sampled &t = g_sampled[slot];
  if (pc) t.pc.Insert(pc);
  if (lr) t.caller.Insert(lr);
  t.samples.fetch_add(1, std::memory_order_relaxed);
}

void InstallHandlerOnce() {
  static std::once_flag once;
  std::call_once(once, [] {
    g_sampled = new Sampled[kThreads];
    struct sigaction sa;
    std::memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = OnSigprof;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGPROF, &sa, nullptr) == 0) g_sampling.store(true, std::memory_order_release);
  });
}

// Arms a CPU-time timer of the calling thread that sends it SIGPROF with 'slot'.
void SampleThisThread(int slot) {
  const int32_t hz = REXCVAR_GET(mk9_perf_sample_hz);
  if (hz <= 0) return;
  InstallHandlerOnce();
  if (!g_sampling.load(std::memory_order_acquire) || g_sampled[slot].armed.exchange(true)) return;
  sigevent sev;
  std::memset(&sev, 0, sizeof(sev));
  sev.sigev_notify = SIGEV_THREAD_ID;
  sev.sigev_signo = SIGPROF;
  sev.sigev_value.sival_int = slot;
#if defined(__BIONIC__)
  sev.sigev_notify_thread_id = int(syscall(SYS_gettid));
#else
  sev._sigev_un._tid = int(syscall(SYS_gettid));
#endif
  timer_t timer{};
  if (timer_create(CLOCK_THREAD_CPUTIME_ID, &sev, &timer) != 0) {
    Event("sampler: timer_create for the %s thread failed (errno %d); no samples", kThreadName[slot], errno);
    return;
  }
  itimerspec its{};
  its.it_interval.tv_nsec = long(1000000000L / hz);
  its.it_value = its.it_interval;
  if (timer_settime(timer, 0, &its, nullptr) != 0) {
    Event("sampler: timer_settime for the %s thread failed (errno %d)", kThreadName[slot], errno);
    timer_delete(timer);
    return;
  }
  g_sampled[slot].timer = timer;
  Event("sampler: %s thread (tid %d) sampled at %d Hz of its CPU time", kThreadName[slot], int(syscall(SYS_gettid)),
        hz);
}

// ---- Files -------------------------------------------------------------------------------------------------------

void AppendText(const char *name, const std::string &text) {
  State &s = S();
  if (s.logs.empty()) return;
  if (FILE *f = std::fopen((s.logs / name).string().c_str(), "ab")) {
    std::fwrite(text.data(), 1, text.size(), f);
    std::fflush(f);
    fsync(fileno(f));
    std::fclose(f);
  }
}

std::string Fmt(const char *format, ...) __attribute__((format(printf, 1, 2)));
std::string Fmt(const char *format, ...) {
  char buf[1024];
  va_list ap;
  va_start(ap, format);
  const int n = std::vsnprintf(buf, sizeof(buf), format, ap);
  va_end(ap);
  return std::string(buf, n < 0 ? 0 : std::min<size_t>(size_t(n), sizeof(buf) - 1));
}

double Since(const State &s) { return std::chrono::duration<double>(Clock::now() - s.start).count(); }

// libmain.so's address range and GNU build id (the symbolizer's key).
int FindMain(dl_phdr_info *info, size_t, void *data) {
  State &s = *static_cast<State *>(data);
  const char *name = info->dlpi_name ? info->dlpi_name : "";
  const char *slash = std::strrchr(name, '/');
  if (std::strcmp(slash ? slash + 1 : name, "libmain.so") != 0) return 0;
  s.main_base = uintptr_t(info->dlpi_addr);
  uintptr_t lo = UINTPTR_MAX, hi = 0;
  for (int i = 0; i < info->dlpi_phnum; ++i) {
    const ElfW(Phdr) &ph = info->dlpi_phdr[i];
    if (ph.p_type == PT_LOAD) {
      lo = std::min<uintptr_t>(lo, info->dlpi_addr + ph.p_vaddr);
      hi = std::max<uintptr_t>(hi, info->dlpi_addr + ph.p_vaddr + ph.p_memsz);
    } else if (ph.p_type == PT_NOTE) {
      const uint8_t *p = reinterpret_cast<const uint8_t *>(info->dlpi_addr + ph.p_vaddr);
      const uint8_t *end = p + ph.p_memsz;
      while (p + 12 <= end) {
        uint32_t namesz, descsz, type;
        std::memcpy(&namesz, p, 4);
        std::memcpy(&descsz, p + 4, 4);
        std::memcpy(&type, p + 8, 4);
        const uint8_t *nm = p + 12;
        const uint8_t *desc = nm + ((namesz + 3) & ~3u);
        if (desc + descsz > end) break;
        if (type == 3 /* NT_GNU_BUILD_ID */ && namesz == 4 && std::memcmp(nm, "GNU", 4) == 0) {
          s.build_id.clear();
          for (uint32_t b = 0; b < descsz; ++b) s.build_id += Fmt("%02x", desc[b]);
        }
        p = desc + ((descsz + 3) & ~3u);
      }
    }
  }
  s.main_lo = lo;
  s.main_hi = hi;
  return 1;
}

std::string ReadSmall(const char *path) {
  char buf[256] = {};
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return {};
  const ssize_t n = read(fd, buf, sizeof(buf) - 1);
  close(fd);
  if (n <= 0) return {};
  std::string v(buf, size_t(n));
  while (!v.empty() && (v.back() == '\n' || v.back() == ' ')) v.pop_back();
  return v;
}

int64_t RssKb() {
  const std::string statm = ReadSmall("/proc/self/statm");
  long size = 0, resident = 0;
  if (std::sscanf(statm.c_str(), "%ld %ld", &size, &resident) != 2) return -1;
  return int64_t(resident) * (sysconf(_SC_PAGESIZE) / 1024);
}

std::string CpuLine() {
  std::string freqs;
  int readable = 0;
  for (int c = 0; c < 8; ++c) {
    const std::string f =
        ReadSmall(Fmt("/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", c).c_str());
    if (!f.empty()) {
      ++readable;
      freqs += Fmt(" %ld", std::atol(f.c_str()) / 1000);
    } else {
      freqs += " ?";
    }
  }
  std::string line = readable ? "clocks MHz cpu0-7" + freqs : std::string("clocks: not readable (/sys denied)");
  // Thermal zones: the first few that are readable.
  std::string zones;
  int shown = 0;
  for (int z = 0; z < 40 && shown < 4; ++z) {
    const std::string t = ReadSmall(Fmt("/sys/class/thermal/thermal_zone%d/temp", z).c_str());
    if (t.empty()) continue;
    const std::string type = ReadSmall(Fmt("/sys/class/thermal/thermal_zone%d/type", z).c_str());
    const long v = std::atol(t.c_str());
    zones += Fmt(" %s %.1fC", type.empty() ? "?" : type.c_str(), v > 1000 ? v / 1000.0 : double(v));
    ++shown;
  }
  line += zones.empty() ? "; thermal zones not readable" : "; zones" + zones;
  State &s = S();
  static const char *const kStatus[] = {"none", "light", "moderate", "severe", "critical", "emergency", "shutdown"};
  const int st = s.thermal_status.load(std::memory_order_relaxed);
  line += st >= 0 && st <= 6 ? Fmt("; Android thermal status %d (%s)", st, kStatus[st])
                             : std::string("; Android thermal status unknown");
  const float bat = s.battery_c.load(std::memory_order_relaxed);
  if (bat > -100.f) line += Fmt(", battery %.1f C", bat);
  return line;
}

double Percentile(std::vector<uint16_t> &v, double p) {
  if (v.empty()) return 0;
  const size_t i = std::min(v.size() - 1, size_t(p * double(v.size() - 1) + 0.5));
  std::nth_element(v.begin(), v.begin() + i, v.end());
  return v[i] / 100.0;
}

double HistPercentile(const std::array<uint64_t, 256> &h, double p) {
  uint64_t total = 0;
  for (uint64_t c : h) total += c;
  if (!total) return 0;
  const uint64_t want = uint64_t(p * double(total));
  uint64_t run = 0;
  for (size_t i = 0; i < h.size(); ++i) {
    run += h[i];
    if (run > want) return double(i) + 0.5;
  }
  return 255;
}

const char *Verdict(double frame_ms, double game_ms, double render_ms, double gpu_ms, bool gpu_known) {
  const double target = 16.7;
  const double worst = std::max({game_ms, render_ms, gpu_known ? gpu_ms : 0.0});
  if (frame_ms <= target * 1.06) return "on pace (60 fps)";
  if (worst < target * 0.8)
    return "none of the three is over budget: waits / pacing / sync (see 'blocked')";
  if (gpu_known && gpu_ms >= game_ms && gpu_ms >= render_ms) return "GPU-bound (shaders, fill rate, resolution)";
  if (render_ms >= game_ms) return "RENDER-THREAD-bound (draw translation, Vulkan calls, uploads)";
  return "GAME-THREAD-bound (the recompiled game code)";
}

// ---- The 5 s window ----------------------------------------------------------------------------------------------

std::string TopPixelShaders(double frames);  // android-port (vc10), below

void WriteWindow(double seconds) {
  State &s = S();
  Acc a;
  {
    std::lock_guard lock(s.mutex);
    a = s.win;
    s.win = Acc{};
  }
  std::array<uint64_t, pp::kCounterCount> c{};
  // android-port (vc13): the counters keep running (the overlay's 1 s view reads them too); the window takes the
  // difference to its last reading. The two maxima are still taken and reset here.
  static std::array<uint64_t, pp::kCounterCount> base{};
  for (uint32_t i = 0; i < pp::kCounterCount; ++i) {
    if (i == pp::kPipelineCreateMaxNs || i == pp::kDecodeQueueMax) {
      c[i] = pp::g_counters[i].exchange(0, std::memory_order_relaxed);
      continue;
    }
    const uint64_t v = pp::g_counters[i].load(std::memory_order_relaxed);
    c[i] = v - base[i];
    base[i] = v;
  }

  std::unique_lock totals_lock(s.totals_mutex);
  RunTotals &t = s.total;
  t.seconds += seconds;
  t.game_frames += a.game_frames;
  t.render_frames += a.render_frames;
  t.gpu_frames += a.gpu_frames;
  t.game_cpu_ms += a.game_cpu_ns / 1e6;
  t.game_wait_ms += a.game_wait_ms;
  t.render_busy_ms += a.render_busy_ms;
  t.render_cpu_ms += a.render_cpu_ns / 1e6;
  t.gpu_ms += a.gpu_ms;
  t.frame_ms_max = std::max(t.frame_ms_max, a.frame_ms_max);
  for (uint32_t i = 0; i < a.frame_count; ++i) ++t.hist_ms[std::min<uint32_t>(a.frame_us10[i] / 100, 255)];
  for (uint32_t i = 0; i < pp::kCounterCount; ++i)
    if (i != pp::kPipelineCreateMaxNs && i != pp::kDecodeQueueMax) t.counters[i] += c[i];
  t.pipeline_create_max_ns = std::max(t.pipeline_create_max_ns, c[pp::kPipelineCreateMaxNs]);

  const int64_t rss = RssKb();
  const int64_t buf_b = pp::g_gauges[pp::kGpuBufferBytes].load(), img_b = pp::g_gauges[pp::kGpuImageBytes].load();
  t.rss_max_kb = std::max(t.rss_max_kb, rss);
  t.gpu_bytes_max = std::max(t.gpu_bytes_max, buf_b + img_b);

  const double gf = std::max<uint32_t>(1, a.game_frames);
  const double rf = std::max<uint32_t>(1, a.render_frames);
  const double fps = a.game_frames / std::max(seconds, 0.001);
  std::vector<uint16_t> ft(a.frame_us10.begin(), a.frame_us10.begin() + a.frame_count);
  const double p50 = Percentile(ft, 0.5), p99 = Percentile(ft, 0.99);
  const double frame_avg = a.game_frames ? a.frame_ms_sum / a.game_frames : 0;
  const double game_cpu = a.game_cpu_ns / 1e6 / gf;
  const double game_wait = a.game_wait_ms / gf;
  const double render_busy = a.render_busy_ms / rf;
  const double render_cpu = a.render_cpu_ns / 1e6 / rf;
  const bool gpu_known = a.gpu_frames > 0;
  const double gpu = gpu_known ? a.gpu_ms / a.gpu_frames : 0;
  auto ms_per = [&](pp::Counter k, double frames) { return c[k] / 1e6 / frames; };
  const double draw_ms = ms_per(pp::kDrawTranslateNs, rf), desc_ms = ms_per(pp::kDescriptorWriteNs, rf),
               submit_ms = ms_per(pp::kSubmitNs, rf), tex_ms = ms_per(pp::kTextureReadNs, rf),
               present_ms = ms_per(pp::kPresentNs, rf), acquire_ms = ms_per(pp::kAcquireNs, rf),
               pacing_ms = ms_per(pp::kPacingSleepNs, rf), fence_ms = ms_per(pp::kFenceWaitNs, rf);
  const char *verdict = Verdict(frame_avg, game_cpu, render_busy, gpu, gpu_known);
  ++t.windows;
  if (frame_avg <= 16.7 * 1.06) ++t.bound_none;
  else if (gpu_known && gpu >= game_cpu && gpu >= render_busy) ++t.bound_gpu;
  else if (render_busy >= game_cpu) ++t.bound_render;
  else ++t.bound_game;
  if (a.game_frames) t.fps_min = std::min(t.fps_min, fps);
  totals_lock.unlock();

  std::string o;
  o += Fmt("[%7.1f s] %.1f fps (%u frames in %.1f s) | frame avg %.1f ms, median %.1f, 99%% %.1f ms, max %.1f ms, "
           ">20 ms: %u, >34 ms: %u\n",
           Since(s), fps, a.game_frames, seconds, frame_avg, p50, p99, a.frame_ms_max, a.over20, a.over34);
  o += Fmt("  verdict      : %s\n", verdict);
  o += Fmt("  game thread  : %.2f ms CPU a frame; waited %.2f ms a frame for the render thread (Swap, fences)\n",
           game_cpu, game_wait);
  o += Fmt("  render thread: %.2f ms busy a frame (%.2f ms CPU, %u frames) = draw translation %.2f ms (%.0f guest draws "
           "a frame, %.1f us each) + descriptor writes %.2f + submits %.2f + texture untile/decode %.2f + other %.2f\n",
           render_busy, render_cpu, a.render_frames, draw_ms, c[pp::kDrawTranslates] / rf,
           c[pp::kDrawTranslates] ? c[pp::kDrawTranslateNs] / 1e3 / c[pp::kDrawTranslates] : 0.0, desc_ms, submit_ms,
           tex_ms, std::max(0.0, render_busy - draw_ms - desc_ms - submit_ms - tex_ms));
  if (gpu_known)
    o += Fmt("  GPU          : %.2f ms a frame (Vulkan timestamps, %u frames), longest %.2f ms\n", gpu, a.gpu_frames,
             a.gpu_ms_max);
  else
    o += "  GPU          : no timestamp results this window (queries unsupported or not yet read back)\n";
  // android-port (tester vc13): per-frame CPU next to the GPU, the work / present split, the GPU by kind of work.
  o += Fmt("  cpu/frame    : game thread %.2f ms CPU | render thread %.2f ms CPU (%.2f busy) of it: guest draw translation "
           "%.2f, descriptor writes %.2f, vkQueueSubmit %.2f, texture untile/decode %.2f | vkAcquire %.2f + vkQueuePresent "
           "%.2f (blocked, not CPU work)\n",
           game_cpu, render_cpu, render_busy, draw_ms, desc_ms, submit_ms, tex_ms, acquire_ms, present_ms);
  if (a.split_frames)
    o += Fmt("  GPU split    : game work %.2f ms + present pass %.2f ms a frame (%u frames; the present part includes any "
             "wait for the swapchain image; output %ux%u)\n",
             a.gpu_work_ms / a.split_frames, a.gpu_present_ms / a.split_frames, a.split_frames,
             renut::gpu::OutputSizePacked() >> 16, renut::gpu::OutputSizePacked() & 0xFFFF);
  {
    uint64_t timed = 0;
    const auto kinds = renut::gpu::gpu_profile::TakeWindow(false, 14, &timed);
    if (timed && !kinds.empty()) {
      double sum = 0;
      for (const auto &k : kinds) sum += k.ms;
      o += Fmt("  GPU by pass  : %llu timed frames; top kinds %.2f ms a frame (timestamps on pass boundaries):\n",
               (unsigned long long)timed, sum);
      for (const auto &k : kinds) {
        if (k.draws > 0)
          o += Fmt("      %7.3f ms  %s  (%.1f draws)\n", k.ms, k.name.c_str(), k.draws);
        else
          o += Fmt("      %7.3f ms  %s\n", k.ms, k.name.c_str());
      }
    }
  }
  o += Fmt("  blocked      : acquire %.2f ms, present %.2f ms, pacing sleep %.2f ms, GPU fence waits %.2f ms (%.1f) "
           "a render frame\n",
           acquire_ms, present_ms, pacing_ms, fence_ms, c[pp::kFenceWaits] / rf);
  o += Fmt("  per frame    : %.0f Vulkan draws, pipeline binds %.0f (of %.0f set calls), descriptor writes %.1f, "
           "descriptor set binds %.0f, vkQueueSubmit %.1f, buffer copies %.1f, texture copies %.1f, render-thread items "
           "%.0f\n",
           c[pp::kDraws] / rf, c[pp::kPipelineBinds] / rf, c[pp::kPipelineBindCalls] / rf, c[pp::kDescriptorWrites] / rf,
           c[pp::kDescriptorSetBinds] / rf, c[pp::kSubmits] / rf, c[pp::kBufferCopies] / rf,
           c[pp::kTextureCopies] / rf, c[pp::kRenderItems] / rf);
  // android-port (tester vc9): render passes and tile traffic (Mali), redundant binds skipped, BC decode workers.
  o += Fmt("  passes       : %.1f render passes a frame; attachments loaded %.1f, cleared %.1f, don't-care %.1f, stored "
           "%.1f a frame; clears folded into load ops %.1f, pass breaks avoided %.1f, descriptor set binds skipped %.0f "
           "a frame\n",
           c[pp::kRenderPasses] / rf, c[pp::kLoadOpsLoad] / rf, c[pp::kLoadOpsClear] / rf, c[pp::kLoadOpsDontCare] / rf,
           c[pp::kStoreOpsStore] / rf, c[pp::kClearsFolded] / rf, c[pp::kPassBreaksAvoided] / rf,
           c[pp::kDescriptorSetBindsSkipped] / rf);
  // android-port (tester vc10): why each pass ended, and the loads / stores the tracking removed.
  o += Fmt("  pass breaks  : %.1f a frame = other framebuffer %.1f, barrier %.1f, copy/resolve %.1f, clear-only %.1f, "
           "other %.1f (of the framebuffer ones, same attachments %.1f; merged into the open pass instead %.1f); loads skipped (contents undefined) %.1f, depth "
           "stores dropped %.1f a frame, depth store mispredicts %llu (window)\n",
           (c[pp::kPassBreakFramebuffer] + c[pp::kPassBreakBarrier] + c[pp::kPassBreakCopy] + c[pp::kPassBreakClearOnly] +
            c[pp::kPassBreakOther]) / rf,
           c[pp::kPassBreakFramebuffer] / rf, c[pp::kPassBreakBarrier] / rf, c[pp::kPassBreakCopy] / rf,
           c[pp::kPassBreakClearOnly] / rf, c[pp::kPassBreakOther] / rf, c[pp::kPassBreakSameTargets] / rf,
           c[pp::kPassBreaksMerged] / rf, c[pp::kLoadsSkippedInvalid] / rf, c[pp::kStoresSkippedDepth] / rf,
           (unsigned long long)c[pp::kDepthStoreMispredicts]);
  // android-port (tester vc12): barriers recorded inside an open render pass, by kind, and what became of them.
  o += Fmt("  barriers     : in an open pass a frame: ended it %.1f = attachment->copy/resolve src %.1f, attachment->read "
           "%.1f, attachment->other %.1f, buffer %.1f, non-attachment leaving a read layout %.1f, GENERAL %.1f; hoisted "
           "before the pass (no break) %.1f (into a read layout %.1f); redundant same-layout %.1f; passes resumed on the "
           "attachments a barrier ended (splits) %.1f; draws dropped (shader in no cache) %.1f\n",
           (c[pp::kBarrierAttachResolve] + c[pp::kBarrierAttachSample] + c[pp::kBarrierAttachOther] + c[pp::kBarrierBuffer] +
            c[pp::kBarrierFromRead] + c[pp::kBarrierGeneral]) / rf,
           c[pp::kBarrierAttachResolve] / rf, c[pp::kBarrierAttachSample] / rf, c[pp::kBarrierAttachOther] / rf,
           c[pp::kBarrierBuffer] / rf, c[pp::kBarrierFromRead] / rf, c[pp::kBarrierGeneral] / rf,
           c[pp::kBarriersHoisted] / rf, c[pp::kBarrierHoistToRead] / rf, c[pp::kBarrierRedundant] / rf,
           c[pp::kPassResumedAfterBarrier] / rf, c[pp::kDrawsDroppedNoShader] / rf);
  o += Fmt("  decode pool  : %llu BC decode slices on worker threads, deepest queue %llu (window)\n",
           (unsigned long long)c[pp::kDecodeJobs], (unsigned long long)c[pp::kDecodeQueueMax]);
  o += Fmt("  textures     : %llu uploads (%.1f a frame); CPU untile/convert %.2f MB in %.1f ms; of it BC decoded on the "
           "CPU %.2f MB in %.1f ms (window totals)\n",
           (unsigned long long)c[pp::kTextureUploads], c[pp::kTextureUploads] / rf, c[pp::kTextureReadBytes] / 1048576.0,
           c[pp::kTextureReadNs] / 1e6, c[pp::kBcDecodeBytes] / 1048576.0, c[pp::kBcDecodeNs] / 1e6);
  o += Fmt("  pipelines    : %llu created (any thread) in %.1f ms, longest %.1f ms; lookups %.0f a frame, %llu past the memo (slow "
           "path, window); pipeline cache loaded at start %.1f MB\n",
           (unsigned long long)c[pp::kPipelinesCreated], c[pp::kPipelineCreateNs] / 1e6,
           c[pp::kPipelineCreateMaxNs] / 1e6, c[pp::kPipelineLookups] / rf, (unsigned long long)c[pp::kPipelineMisses],
           pp::g_gauges[pp::kPipelineCacheLoadedBytes].load() / 1048576.0);
  // android-port (tester vc10): what the driver said about each creation, the cache file now, the list prebuild.
  o += Fmt("  pipe cache   : driver cache hits %llu, misses %llu, no feedback %llu (window); file %.1f MB now; list %lld "
           "records at start, %llu queued / %llu built ahead (window)\n",
           (unsigned long long)c[pp::kPipelineCacheHits], (unsigned long long)c[pp::kPipelineCacheMisses],
           (unsigned long long)c[pp::kPipelineCacheUnknown], pp::g_gauges[pp::kPipelineCacheSavedBytes].load() / 1048576.0,
           (long long)pp::g_gauges[pp::kPipelineListRecords].load(), (unsigned long long)c[pp::kPrebuildQueued],
           (unsigned long long)c[pp::kPrebuildBuilt]);
  if (c[pp::kMovieFrames] || c[pp::kMovieUploads])
    o += Fmt("  movies       : %llu frames decoded (FFmpeg) in %.1f ms, %llu uploaded to their texture\n",
             (unsigned long long)c[pp::kMovieFrames], c[pp::kMovieDecodeNs] / 1e6,
             (unsigned long long)c[pp::kMovieUploads]);
  o += Fmt("  memory       : RSS %lld MB; GPU buffers %.0f MB (%lld), images %.0f MB (%lld)\n", (long long)(rss / 1024),
           buf_b / 1048576.0, (long long)pp::g_gauges[pp::kGpuBuffers].load(), img_b / 1048576.0,
           (long long)pp::g_gauges[pp::kGpuImages].load());
  o += TopPixelShaders(rf);  // android-port (vc10)
  o += "  cpu          : " + CpuLine() + "\n";
  {
    std::lock_guard lock(s.write_mutex);
    AppendText("perf.txt", o);
  }
}

void WriteSamples(const char *why) {
  State &s = S();
  if (!g_sampled) return;
  struct Row {
    uint32_t count;
    int thread;
    bool caller;
    uint64_t pc;
  };
  std::vector<Row> rows;
  uint64_t samples[kThreads] = {};
  uint32_t dropped = 0;
  for (int t = 0; t < kThreads; ++t) {
    samples[t] = g_sampled[t].samples.load(std::memory_order_relaxed);
    for (int kind = 0; kind < 2; ++kind) {
      Table &tab = kind ? g_sampled[t].caller : g_sampled[t].pc;
      dropped += tab.dropped.load(std::memory_order_relaxed);
      for (uint32_t i = 0; i < kTableSize; ++i) {
        const uint64_t k = tab.key[i].load(std::memory_order_relaxed);
        const uint32_t n = tab.count[i].load(std::memory_order_relaxed);
        if (k && n) rows.push_back({n, t, kind == 1, k});
      }
    }
  }
  std::sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) { return a.count > b.count; });
  std::string o;
  o += Fmt("# MK9 perf samples (%s, %.1f s into the run). Symbolize the libmain.so lines with:\n", why, Since(s));
  o += "#   llvm-symbolizer --obj=libmain-unstripped.so --relative-address < offsets  (or addr2line -f -C -e)\n";
  o += Fmt("# libmain.so BuildId %s (must match the unstripped copy), loaded at 0x%llx\n",
           s.build_id.empty() ? "?" : s.build_id.c_str(), (unsigned long long)s.main_base);
  o += Fmt("# samples: game thread %llu, render thread %llu at %d Hz of each thread's CPU time; %u not recorded "
           "(table full)\n",
           (unsigned long long)samples[0], (unsigned long long)samples[1], int(REXCVAR_GET(mk9_perf_sample_hz)),
           dropped);
  o += "# columns: count  percent-of-thread  thread  kind(pc = where it was, caller = the return address)  module  "
       "offset\n";
  for (const Row &r : rows) {
    std::string module;
    uint64_t off = 0;
    if (r.pc >= s.main_lo && r.pc < s.main_hi) {
      module = "libmain.so";
      off = r.pc - s.main_base;
    } else {
      Dl_info info{};
      if (dladdr(reinterpret_cast<void *>(r.pc), &info) && info.dli_fname) {
        const char *slash = std::strrchr(info.dli_fname, '/');
        module = slash ? slash + 1 : info.dli_fname;
        off = r.pc - uintptr_t(info.dli_fbase);
      } else {
        module = "?";
        off = r.pc;
      }
    }
    const double pct = samples[r.thread] ? 100.0 * r.count / samples[r.thread] : 0;
    o += Fmt("%u\t%.2f\t%s\t%s\t%s\t0x%llx\n", r.count, pct, kThreadName[r.thread], r.caller ? "caller" : "pc",
             module.c_str(), (unsigned long long)off);
  }
  std::lock_guard lock(s.write_mutex);
  const std::filesystem::path tmp = s.logs / "perf_samples.txt.tmp";
  if (FILE *f = std::fopen(tmp.string().c_str(), "wb")) {
    std::fwrite(o.data(), 1, o.size(), f);
    std::fflush(f);
    fsync(fileno(f));
    std::fclose(f);
    std::error_code ec;
    std::filesystem::rename(tmp, s.logs / "perf_samples.txt", ec);
  }
}

void WriteSummary(const char *why) {
  State &s = S();
  RunTotals t;
  {
    std::lock_guard lock(s.totals_mutex);
    t = s.total;
  }
  const double gf = std::max<uint64_t>(1, t.game_frames), rf = std::max<uint64_t>(1, t.render_frames);
  std::string o;
  o += Fmt("\n=== summary (%s) after %.1f s of measured windows ===\n", why, t.seconds);
  o += Fmt("  %llu game frames, %.1f fps on average, slowest 5 s window %.1f fps; frame time median %.1f ms, 90%% %.1f, "
           "99%% %.1f, longest %.1f ms\n",
           (unsigned long long)t.game_frames, t.seconds > 0 ? t.game_frames / t.seconds : 0.0,
           t.fps_min > 1e8 ? 0.0 : t.fps_min, HistPercentile(t.hist_ms, 0.5), HistPercentile(t.hist_ms, 0.9),
           HistPercentile(t.hist_ms, 0.99), t.frame_ms_max);
  o += Fmt("  windows: %u on pace, %u GPU-bound, %u render-thread-bound, %u game-thread-bound (of %u)\n", t.bound_none,
           t.bound_gpu, t.bound_render, t.bound_game, t.windows);
  o += Fmt("  per frame: game thread %.2f ms CPU (waited %.2f), render thread %.2f ms busy (%.2f CPU), GPU %s\n",
           t.game_cpu_ms / gf, t.game_wait_ms / gf, t.render_busy_ms / rf, t.render_cpu_ms / rf,
           t.gpu_frames ? Fmt("%.2f ms", t.gpu_ms / t.gpu_frames).c_str() : "n/a (no timestamps)");
  const auto &c = t.counters;
  o += Fmt("  render thread per frame: draw translation %.2f ms (%.0f draws), descriptor writes %.2f ms, submits %.2f ms, "
           "texture untile/decode %.2f ms; blocked: acquire %.2f, present %.2f, pacing %.2f ms\n",
           c[pp::kDrawTranslateNs] / 1e6 / rf, c[pp::kDrawTranslates] / rf, c[pp::kDescriptorWriteNs] / 1e6 / rf,
           c[pp::kSubmitNs] / 1e6 / rf, c[pp::kTextureReadNs] / 1e6 / rf, c[pp::kAcquireNs] / 1e6 / rf,
           c[pp::kPresentNs] / 1e6 / rf, c[pp::kPacingSleepNs] / 1e6 / rf);
  o += Fmt("  pipelines created: %llu in %.0f ms (longest %.1f ms); texture uploads %llu, BC decoded on the CPU %.1f MB "
           "in %.0f ms\n",
           (unsigned long long)c[pp::kPipelinesCreated], c[pp::kPipelineCreateNs] / 1e6, t.pipeline_create_max_ns / 1e6,
           (unsigned long long)c[pp::kTextureUploads], c[pp::kBcDecodeBytes] / 1048576.0, c[pp::kBcDecodeNs] / 1e6);
  o += Fmt("  memory peak: RSS %lld MB, GPU allocations %.0f MB\n", (long long)(t.rss_max_kb / 1024),
           t.gpu_bytes_max / 1048576.0);
  o += "  hot spots: logs/perf_samples.txt\n";
  std::lock_guard lock(s.write_mutex);
  AppendText("perf.txt", o);
}

void FlushEvents() {
  State &s = S();
  std::vector<std::string> ev;
  {
    std::lock_guard lock(s.mutex);
    ev.swap(s.events);
  }
  if (ev.empty()) return;
  std::string o;
  for (auto &e : ev) o += e;
  std::lock_guard lock(s.write_mutex);
  AppendText("perf.txt", o);
}

void UpdateLive() {
  State &s = S();
  Acc a;
  {
    std::lock_guard lock(s.mutex);
    a = s.live;
    s.live = Acc{};
  }
  Live l;
  if (a.game_frames) {
    l.fps = float(a.game_frames);  // the live window is one second
    l.frame_ms = float(a.frame_ms_sum / a.game_frames);
    l.game_ms = float(a.game_cpu_ns / 1e6 / a.game_frames);
  }
  if (a.render_frames) l.render_ms = float(a.render_busy_ms / a.render_frames);
  l.gpu_ms = a.gpu_frames ? float(a.gpu_ms / a.gpu_frames) : -1.f;
  // android-port (vc13): the render thread's parts from the counters' last second (they keep running).
  {
    static uint64_t prev_translate = 0, prev_submit = 0;
    const uint64_t tr = pp::g_counters[pp::kDrawTranslateNs].load(std::memory_order_relaxed);
    const uint64_t su = pp::g_counters[pp::kSubmitNs].load(std::memory_order_relaxed);
    if (a.render_frames) {
      l.render_cpu_ms = float(a.render_cpu_ns / 1e6 / a.render_frames);
      l.translate_ms = float((tr - prev_translate) / 1e6 / a.render_frames);
      l.submit_ms = float((su - prev_submit) / 1e6 / a.render_frames);
    }
    prev_translate = tr;
    prev_submit = su;
  }
  if (a.split_frames) {
    l.gpu_work_ms = float(a.gpu_work_ms / a.split_frames);
    l.gpu_present_ms = float(a.gpu_present_ms / a.split_frames);
  }
  {
    const auto kinds = renut::gpu::gpu_profile::TakeWindow(true, 3, nullptr);
    std::string top;
    for (const auto &k : kinds) {
      std::string name = k.name;
      if (name.rfind("draws ", 0) == 0) name = name.substr(6);  // "640x360 color+depth"
      if (name.size() > 26) name.resize(26);
      top += Fmt("%s%.1f %s", top.empty() ? "" : "\n", k.ms, name.c_str());
    }
    std::snprintf(l.gpu_top, sizeof(l.gpu_top), "%s", top.c_str());
  }
  std::lock_guard lock(s.live_mutex);
  s.live_out = l;
}

bool SDLCALL OnSdlEvent(void *, SDL_Event *e) {
  if (e->type == SDL_EVENT_DID_ENTER_BACKGROUND || e->type == SDL_EVENT_TERMINATING) {
    const char *why = e->type == SDL_EVENT_TERMINATING ? "terminating" : "went to the background";
    // Off the UI thread: the cache save asks the driver for its data and writes megabytes.
    std::thread([why] {
      banjo::renut_gpu::SavePipelineCacheNow(why);
      Flush(why);
    }).detach();
  }
  return true;
}

void Writer() {
  State &s = S();
  auto window_start = Clock::now();
  uint32_t ticks = 0;
  for (;;) {
    std::this_thread::sleep_for(std::chrono::seconds(1));
    UpdateLive();
    FlushEvents();
    ++ticks;
    const auto now = Clock::now();
    const double seconds = std::chrono::duration<double>(now - window_start).count();
    if (seconds >= 5.0) {
      window_start = now;
      WriteWindow(seconds);
    }
    // android-port (tester vc11): the samples every 5 s window too (was 30 s), so a zip taken at any moment, or a run
    // swiped away, has current data. perf.txt itself is appended, flushed and fsynced every window (AppendText).
    if (ticks % 5 == 0) WriteSamples("every 5 s");
  }
}

void Init() {
  State &s = S();
  s.start = Clock::now();
  s.logs = rex::filesystem::GetExecutableFolder() / "logs";
  std::error_code ec;
  std::filesystem::create_directories(s.logs, ec);
  for (const char *name : {"perf.txt", "perf_samples.txt"}) {
    std::filesystem::path p = s.logs / name;
    std::filesystem::path prev = p;
    prev.replace_extension(".prev.txt");
    if (std::filesystem::exists(p, ec)) std::filesystem::rename(p, prev, ec);
  }
  dl_iterate_phdr(FindMain, &s);
  const std::time_t now = std::time(nullptr);
  char when[64] = {};
  std::strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S %z", std::localtime(&now));
  AppendText("perf.txt",
             Fmt("MK9 perf log, started %s. libmain.so BuildId %s. Every 5 s: one block; times are averages per frame "
                 "of that window.\n"
                 "Game thread = the recompiled game (guest CPU); render thread = Renut's translation of the game's "
                 "Direct3D calls to Vulkan (MK9 runs on Renut's D3D-level renderer, not on a Xenos command "
                 "processor); GPU = Vulkan timestamp queries.\n",
                 when, s.build_id.empty() ? "?" : s.build_id.c_str()));
  pp::g_on.store(true, std::memory_order_relaxed);
  SDL_AddEventWatch(OnSdlEvent, nullptr);
  std::thread(Writer).detach();
  g_running.store(true, std::memory_order_release);
}

}  // namespace

bool Enabled() {
  static const bool on = [] {
    const bool v = ReadEnabled();
    if (v) Init();
    return v;
  }();
  return on;
}

void OnGameFrame() {
  if (!Enabled()) return;
  State &s = S();
  static thread_local bool registered = false;
  if (!registered) {
    registered = true;
    SampleThisThread(0);
    Event("first game frame (Swap) on tid %d", int(syscall(SYS_gettid)));
  }
  const uint64_t now = pp::NowNs();
  const uint64_t cpu = ThreadCpuNs();
  // android-port (vc10): Swap comes from more than one thread over a run (the "first game frame (Swap) on tid" events);
  // the CPU time is a per-thread clock, so a frame from another thread than the last one subtracted another thread's
  // clock (vc9's 118248359446 ms). The previous reading is now kept per thread.
  static thread_local uint64_t last_cpu_this_thread = 0;
  const uint64_t cpu_ns = (last_cpu_this_thread && cpu >= last_cpu_this_thread) ? cpu - last_cpu_this_thread : 0;
  last_cpu_this_thread = cpu;
  std::lock_guard lock(s.mutex);
  if (s.last_game_ns) {
    const double ms = (now - s.last_game_ns) / 1e6;
    for (Acc *a : {&s.win, &s.live}) {
      ++a->game_frames;
      a->game_cpu_ns += cpu_ns;
      a->AddFrame(ms);
    }
  }
  s.last_game_ns = now;
  s.last_game_cpu = cpu;
}

void OnRenderFrame(double busy_ms) {
  if (!Enabled()) return;
  State &s = S();
  const uint64_t cpu = ThreadCpuNs();
  std::lock_guard lock(s.mutex);
  const uint64_t cpu_ns = s.last_render_cpu ? cpu - s.last_render_cpu : 0;
  s.last_render_cpu = cpu;
  for (Acc *a : {&s.win, &s.live}) {
    ++a->render_frames;
    a->render_busy_ms += busy_ms;
    a->render_cpu_ns += cpu_ns;
  }
}

void OnGpuFrame(double ms) {
  if (!Enabled()) return;
  State &s = S();
  std::lock_guard lock(s.mutex);
  for (Acc *a : {&s.win, &s.live}) {
    ++a->gpu_frames;
    a->gpu_ms += ms;
    a->gpu_ms_max = std::max(a->gpu_ms_max, ms);
  }
}

void OnGpuSplit(double work_ms, double present_ms) {
  if (!Enabled()) return;
  State &s = S();
  std::lock_guard lock(s.mutex);
  for (Acc *a : {&s.win, &s.live}) {
    ++a->split_frames;
    a->gpu_work_ms += work_ms;
    a->gpu_present_ms += present_ms;
  }
}

void OnGameWait(double ms) {
  if (!Enabled()) return;
  State &s = S();
  std::lock_guard lock(s.mutex);
  s.win.game_wait_ms += ms;
  s.live.game_wait_ms += ms;
}

void RegisterRenderThread() {
  if (!Enabled()) return;
  SampleThisThread(1);
}

void Event(const char *format, ...) {
  char buf[768];
  va_list ap;
  va_start(ap, format);
  std::vsnprintf(buf, sizeof(buf), format, ap);
  va_end(ap);
  REXLOG_WARN("[perf] {}", buf);
  if (!Enabled()) return;
  State &s = S();
  std::string line = Fmt("[%7.1f s] event: %s\n", Since(s), buf);
  std::lock_guard lock(s.mutex);
  if (s.events.size() < 4096) s.events.push_back(std::move(line));
}

void LogGameInputBindings(const char *game_root) {
  if (!Enabled() || !game_root || !*game_root) return;
  std::string path = std::string(game_root) + "/Config/Coalesced.ini";
  FILE *f = std::fopen(path.c_str(), "rb");
  if (!f) {
    path = std::string(game_root) + "/config/coalesced.ini";
    f = std::fopen(path.c_str(), "rb");
  }
  if (!f) {
    Event("input bindings: Config/Coalesced.ini not found under %s", game_root);
    return;
  }
  std::string data;
  char buf[65536];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0 && data.size() < (8u << 20)) data.append(buf, n);
  std::fclose(f);
  // UTF-16 text (either byte order) read as bytes: drop the zero bytes.
  size_t zeros = 0;
  for (char c : data) zeros += c == 0;
  if (zeros > data.size() / 4) data.erase(std::remove(data.begin(), data.end(), '\0'), data.end());
  std::vector<std::string> seen;
  size_t at = 0;
  while ((at = data.find("XboxTypeS_", at)) != std::string::npos && seen.size() < 80) {
    size_t b = data.rfind('\n', at);
    b = b == std::string::npos ? 0 : b + 1;
    size_t e = data.find_first_of("\r\n", at);
    if (e == std::string::npos) e = data.size();
    std::string line = data.substr(b, std::min<size_t>(e - b, 300));
    for (char &c : line)
      if ((unsigned char)c < 32) c = ' ';
    if (std::find(seen.begin(), seen.end(), line) == seen.end()) {
      seen.push_back(line);
      Event("input binding: %s", line.c_str());
    }
    at = e;
  }
  Event("input bindings: %zu lines naming XboxTypeS_ keys in %s (%zu bytes)", seen.size(), path.c_str(), data.size());
}

namespace {
struct ShaderDraws {
  std::mutex mutex;
  std::unordered_map<uint64_t, std::pair<uint64_t, uint32_t>> draws;  // hash -> (draws, SPIR-V bytes)
};
ShaderDraws &PsDraws() {
  static ShaderDraws d;
  return d;
}
}  // namespace

void CountPixelShaderDraw(uint64_t hash, uint32_t spirv_bytes) {
  if (!pp::On()) return;
  ShaderDraws &d = PsDraws();
  std::lock_guard lock(d.mutex);
  auto &e = d.draws[hash];
  ++e.first;
  e.second = spirv_bytes;
}

namespace {
// The window's top pixel shaders (and the table emptied), for WriteWindow.
std::string TopPixelShaders(double frames) {
  std::vector<std::pair<uint64_t, std::pair<uint64_t, uint32_t>>> v;
  {
    ShaderDraws &d = PsDraws();
    std::lock_guard lock(d.mutex);
    v.assign(d.draws.begin(), d.draws.end());
    d.draws.clear();
  }
  if (v.empty() || frames <= 0) return std::string();
  std::sort(v.begin(), v.end(), [](const auto &x, const auto &y) {
    return x.second.first * uint64_t(x.second.second) > y.second.first * uint64_t(y.second.second);
  });
  std::string o = Fmt("  pixel shaders: %zu distinct; top by draws x SPIR-V size:", v.size());
  for (size_t i = 0; i < v.size() && i < 8; ++i)
    o += Fmt(" %016llx %.1f/frame %u KB;", (unsigned long long)v[i].first, v[i].second.first / frames,
             v[i].second.second >> 10);
  return o + "\n";
}
}  // namespace

bool Running() { return g_running.load(std::memory_order_acquire); }

void Flush(const char *why) {
  if (!Running()) return;
  FlushEvents();
  WriteSamples(why);
  // The summary once per run (the activity finishing); a trip to the background only refreshes the samples.
  const bool final_one = std::strcmp(why, "went to the background") != 0;
  if (final_one && !S().flushed_final.exchange(true)) WriteSummary(why);
}

// android-port (tester vc11): the logs are being exported (Share / Save / in-game LOG / going to the background):
// pending events and the samples written and fsynced now, and the moment noted in perf.txt.
void Snapshot(const char *why) {
  if (!Running()) return;
  Event("logs exported (%s), %.1f s into the run", why,
        std::chrono::duration<double>(Clock::now() - S().start).count());
  FlushEvents();
  WriteSamples(why);
}

void CountMovie(uint32_t frames, uint64_t decode_ns) {
  pp::Add(pp::kMovieFrames, frames);
  pp::Add(pp::kMovieDecodeNs, decode_ns);
}

void SetThermal(int status, float battery_c) {
  S().thermal_status.store(status, std::memory_order_relaxed);
  S().battery_c.store(battery_c, std::memory_order_relaxed);
}

Live GetLive() {
  if (!Running()) return {};
  State &s = S();
  std::lock_guard lock(s.live_mutex);
  return s.live_out;
}

}  // namespace mk9::perf

// The SDK's kernel (movie file opens, xboxkrnl_io.cpp) reaches the profiler through this weak C symbol.
extern "C" void mk9_perf_event_c(const char *line) { mk9::perf::Event("%s", line); }
