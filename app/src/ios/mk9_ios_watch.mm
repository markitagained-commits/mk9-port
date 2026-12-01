// ios-port (build 9): the 1 s watcher, breadcrumb, lifecycle / interruption log and MetricKit reports
// (mk9_ios_watch.h).
#include "ios/mk9_ios_watch.h"

#include <algorithm>
#include <atomic>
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
#include <vector>

#include <fcntl.h>
#include <mach/mach.h>
#include <os/proc.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <signal.h>
#include <unistd.h>

#import <AVFoundation/AVFoundation.h>
#import <Foundation/Foundation.h>
#import <MetricKit/MetricKit.h>
#import <UIKit/UIKit.h>

#include <rex/audio/sdl/sdl_audio_driver.h>
#include <rex/filesystem.h>
#include <rex/logging.h>

#include "renut_engine/perf/mk9_hitch.h"
#include "renut_engine/perf/mk9_perf.h"

namespace mk9::ios::watch {
namespace {

using Clock = std::chrono::steady_clock;

std::mutex g_live_mutex;
Live g_live;
std::atomic<const char *> g_app_state{"active"};
Clock::time_point g_start;

std::string g_logs;              // .../logs
char g_crumb_path[1024] = "";    // logs/breadcrumb.txt
char g_crumb_tmp[1024] = "";     // logs/breadcrumb.tmp
char g_signal_path[1024] = "";   // logs/breadcrumb_signal.txt
// The last breadcrumb text, for the signal handler (copied, never allocated in the handler).
char g_crumb_text[1024] = "";
std::atomic<int> g_crumb_len{0};

double Uptime() { return std::chrono::duration<double>(Clock::now() - g_start).count(); }

const char *ThermalName(NSProcessInfoThermalState t) {
  switch (t) {
    case NSProcessInfoThermalStateNominal: return "nominal";
    case NSProcessInfoThermalStateFair: return "fair";
    case NSProcessInfoThermalStateSerious: return "serious";
    case NSProcessInfoThermalStateCritical: return "critical";
    default: return "unknown";
  }
}

// perf.txt (both writers: the full profiler's event list and the hitch log, whichever is on).
void Log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void Log(const char *fmt, ...) {
  char buf[600];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  mk9::perf::Event("%s", buf);
  mk9::hitch::Line(buf);
  REXLOG_WARN("[ios] {}", buf);
}

std::string LiveSummary(const Live &l) {
  const mk9::perf::Live p = mk9::perf::GetLive();
  char buf[400];
  std::snprintf(buf, sizeof(buf),
                "phase %s, app %s | %.0f presents/s, %.0f game frames/s | game %.1f ms, render %.1f ms, GPU %.1f ms | "
                "CPU %d%% (%s) | footprint %d MB, available %d MB | thermal %s",
                mk9::hitch::Phase(), g_app_state.load(), l.presents_per_s, l.game_fps, p.game_ms, p.render_ms,
                p.gpu_ms, l.cpu_total_pct, l.top_threads, l.footprint_mb, l.available_mb, l.thermal);
  return buf;
}

// ---- breadcrumb ----

void WriteCrumb(const char *state, const Live &l) {
  const mk9::hitch::Totals t = mk9::hitch::GetTotals();
  char text[1024];
  const int n = std::snprintf(
      text, sizeof(text),
      "state %s\nuptime_s %.1f\nphase %s\napp %s\nfootprint_mb %d\navailable_mb %d\nthermal %s\npresents_per_s %.1f\n"
      "game_fps %.1f\ncpu_pct %d\ntop_threads %s\nhitches %llu\npipelines_built %llu\npipeline_stalls %llu\n"
      "memory_warnings %llu\n",
      state, Uptime(), mk9::hitch::Phase(), g_app_state.load(), l.footprint_mb, l.available_mb, l.thermal,
      l.presents_per_s, l.game_fps, l.cpu_total_pct, l.top_threads, (unsigned long long)t.hitches,
      (unsigned long long)t.pipelines_built, (unsigned long long)t.pipelines_stalled,
      (unsigned long long)t.memory_warnings);
  if (n <= 0) return;
  const int len = std::min<int>(n, int(sizeof(text)) - 1);
  std::memcpy(g_crumb_text, text, size_t(len));
  g_crumb_len.store(len, std::memory_order_release);
  const int fd = open(g_crumb_tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) return;
  (void)!write(fd, text, size_t(len));
  close(fd);
  rename(g_crumb_tmp, g_crumb_path);  // atomic: the file is always a whole breadcrumb
}

// Fatal signals the SDK does not use (SIGSEGV / SIGBUS are its guest-memory faults and stay its own): abort (C++
// terminate, MoltenVK / Metal asserts), traps (Swift / __builtin_trap), illegal instruction, FP. Writes the signal
// and the last breadcrumb with write(2) only, then hands over to the previous action.
struct sigaction g_prev[32];
void OnFatal(int sig, siginfo_t *info, void *ctx) {
  const int fd = open(g_signal_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd >= 0) {
    char head[96];
    const char *name = sig == SIGABRT ? "SIGABRT" : sig == SIGTRAP ? "SIGTRAP" : sig == SIGILL ? "SIGILL"
                       : sig == SIGFPE ? "SIGFPE" : "signal";
    // No snprintf in a signal handler: the number by hand.
    int k = 0;
    const char *p = "fatal ";
    while (*p) head[k++] = *p++;
    p = name;
    while (*p) head[k++] = *p++;
    head[k++] = '\n';
    (void)!write(fd, head, size_t(k));
    const int len = g_crumb_len.load(std::memory_order_acquire);
    if (len > 0) (void)!write(fd, g_crumb_text, size_t(len));
    close(fd);
  }
  sigaction(sig, &g_prev[sig], nullptr);
  if (g_prev[sig].sa_flags & SA_SIGINFO) {
    if (g_prev[sig].sa_sigaction) {
      g_prev[sig].sa_sigaction(sig, info, ctx);
      return;
    }
  }
  raise(sig);
}

void InstallSignals() {
  for (int sig : {SIGABRT, SIGTRAP, SIGILL, SIGFPE}) {
    struct sigaction sa {};
    sa.sa_sigaction = OnFatal;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, &g_prev[sig]);
  }
}

std::string ReadFile(const std::string &path) {
  std::string out;
  if (FILE *f = std::fopen(path.c_str(), "rb")) {
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    std::fclose(f);
  }
  return out;
}

// The previous run, from its breadcrumb: a clean exit, a kill in the background (normal on iOS), or a death in the
// foreground (jetsam, watchdog or a crash; the signal file and MetricKit say which when they can).
void ReportPreviousRun() {
  const std::string crumb = ReadFile(g_crumb_path);
  const std::string sig = ReadFile(g_signal_path);
  std::remove(g_signal_path);
  if (crumb.empty()) return;
  auto field = [&](const char *key) -> std::string {
    const std::string k = std::string("\n") + key + " ";
    std::string src = "\n" + crumb;
    const size_t at = src.find(k);
    if (at == std::string::npos) return "";
    const size_t from = at + k.size(), to = src.find('\n', from);
    return src.substr(from, to == std::string::npos ? std::string::npos : to - from);
  };
  const std::string state = field("state"), app = field("app");
  std::string verdict;
  if (state == "clean-exit") {
    verdict = "ended normally";
  } else if (!sig.empty()) {
    verdict = "CRASHED: " + sig.substr(0, sig.find('\n'));
  } else if (app == "background") {
    verdict = "was ended by iOS while in the background (normal: suspended apps are reclaimed)";
  } else {
    const int avail = std::atoi(field("available_mb").c_str());
    verdict = std::string("ended without a clean exit or a caught signal while ") + app +
              (avail >= 0 && avail < 300 ? ": very little memory was left (" + std::to_string(avail) +
                                               " MB available): most likely a jetsam (memory) kill"
                                         : ": a jetsam / watchdog kill or a SIGSEGV / SIGBUS crash (see MetricKit's "
                                           "report when iOS delivers it)");
  }
  Log("previous run %s; its last second: phase %s, uptime %s s, footprint %s MB, available %s MB, thermal %s, %s "
      "presents/s, CPU %s%% (%s), memory warnings %s",
      verdict.c_str(), field("phase").c_str(), field("uptime_s").c_str(), field("footprint_mb").c_str(),
      field("available_mb").c_str(), field("thermal").c_str(), field("presents_per_s").c_str(),
      field("cpu_pct").c_str(), field("top_threads").c_str(), field("memory_warnings").c_str());
  if (FILE *f = std::fopen((g_logs + "/previous_run.txt").c_str(), "wb")) {
    std::fprintf(f, "%s\n\n--- breadcrumb ---\n%s", verdict.c_str(), crumb.c_str());
    if (!sig.empty()) std::fprintf(f, "\n--- signal ---\n%s", sig.c_str());
    std::fclose(f);
  }
}

// ---- CPU per thread ----

struct Cpu {
  int total = -1;
  char top[112] = "";
};

Cpu SampleCpu() {
  Cpu out;
  thread_act_array_t threads = nullptr;
  mach_msg_type_number_t count = 0;
  if (task_threads(mach_task_self(), &threads, &count) != KERN_SUCCESS) return out;
  struct T {
    int pct10;  // tenths of a percent
    char name[24];
  };
  std::vector<T> list;
  list.reserve(count);
  int total10 = 0;
  for (mach_msg_type_number_t i = 0; i < count; ++i) {
    thread_extended_info_data_t info{};
    mach_msg_type_number_t n = THREAD_EXTENDED_INFO_COUNT;
    if (thread_info(threads[i], THREAD_EXTENDED_INFO, reinterpret_cast<thread_info_t>(&info), &n) == KERN_SUCCESS &&
        !(info.pth_flags & TH_FLAGS_IDLE)) {
      const int pct10 = int(info.pth_cpu_usage);  // TH_USAGE_SCALE (1000) = one core
      total10 += pct10;
      T t{pct10, ""};
      std::snprintf(t.name, sizeof(t.name), "%s", info.pth_name[0] ? info.pth_name : "?");
      list.push_back(t);
    }
    mach_port_deallocate(mach_task_self(), threads[i]);
  }
  vm_deallocate(mach_task_self(), vm_address_t(threads), vm_size_t(count * sizeof(thread_act_t)));
  std::sort(list.begin(), list.end(), [](const T &a, const T &b) { return a.pct10 > b.pct10; });
  out.total = total10 / 10;
  int k = 0;
  for (size_t i = 0; i < list.size() && i < 3; ++i) {
    if (list[i].pct10 < 20) break;  // under 2 %
    k += std::snprintf(out.top + k, sizeof(out.top) - size_t(k), "%s%s %d%%", i ? " " : "", list[i].name,
                       list[i].pct10 / 10);
    if (k >= int(sizeof(out.top))) break;
  }
  return out;
}

// ---- the thread ----

std::mutex g_wake_mutex;
std::condition_variable g_wake;

void Loop() {
  pthread_setname_np("mk9 watch");
  pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);  // an efficiency core is plenty
  uint64_t last_presents = mk9::hitch::Presents(), last_frames = mk9::hitch::GameFrames();
  Clock::time_point last = Clock::now();
  NSProcessInfoThermalState last_thermal = NSProcessInfo.processInfo.thermalState;
  Log("thermal state at start: %s", ThermalName(last_thermal));
  bool tight = false;
  uint32_t tick = 0;
  for (;;) {
    {
      std::unique_lock lock(g_wake_mutex);
      g_wake.wait_for(lock, std::chrono::seconds(1));  // sleeps; no polling
    }
    @autoreleasepool {
      const Clock::time_point now = Clock::now();
      const double dt = std::max(1e-3, std::chrono::duration<double>(now - last).count());
      last = now;
      Live l;
      const uint64_t presents = mk9::hitch::Presents(), frames = mk9::hitch::GameFrames();
      l.presents_per_s = float(double(presents - last_presents) / dt);
      l.game_fps = float(double(frames - last_frames) / dt);
      last_presents = presents;
      last_frames = frames;
      const Cpu cpu = SampleCpu();
      l.cpu_total_pct = cpu.total;
      std::snprintf(l.top_threads, sizeof(l.top_threads), "%s", cpu.top);
      task_vm_info_data_t vm{};
      mach_msg_type_number_t n = TASK_VM_INFO_COUNT;
      l.footprint_mb = task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&vm), &n) ==
                               KERN_SUCCESS
                           ? int(vm.phys_footprint >> 20)
                           : -1;
      const size_t avail = os_proc_available_memory();
      l.available_mb = avail ? int(avail >> 20) : -1;
      const NSProcessInfoThermalState thermal = NSProcessInfo.processInfo.thermalState;
      l.thermal = ThermalName(thermal);
      {
        std::lock_guard lock(g_live_mutex);
        g_live = l;
      }
      // Memory: below 350 MB left, the pools that can wait use fewer threads (mk9_hitch MemoryTight).
      const bool now_tight = l.available_mb >= 0 && l.available_mb < 350;
      if (now_tight != tight) {
        tight = now_tight;
        mk9::hitch::SetMemoryTight(tight);
        Log("memory %s: %d MB available, footprint %d MB", tight ? "TIGHT (background work throttled)" : "ok again",
            l.available_mb, l.footprint_mb);
      }
      if (thermal != last_thermal) {
        Log("thermal %s -> %s at %.1f s: %s", ThermalName(last_thermal), ThermalName(thermal), Uptime(),
            LiveSummary(l).c_str());
        last_thermal = thermal;
        mk9::perf::SetThermal(int(thermal), -1.0f);
      }
      WriteCrumb("running", l);
      if (++tick % 10 == 0) mk9::hitch::Line(("[watch] " + LiveSummary(l)).c_str());
    }
  }
}

// ---- MetricKit ----

}  // namespace
}  // namespace mk9::ios::watch

API_AVAILABLE(ios(14.0))
@interface MK9MetricSubscriber : NSObject <MXMetricManagerSubscriber>
@end

@implementation MK9MetricSubscriber
- (void)save:(NSData *)json kind:(const char *)kind {
  if (!json) return;
  char name[96];
  std::snprintf(name, sizeof(name), "/metrickit_%s_%lld.json", kind, (long long)std::time(nullptr));
  [json writeToFile:[NSString stringWithUTF8String:(mk9::ios::watch::g_logs + name).c_str()] atomically:YES];
}
- (void)didReceiveMetricPayloads:(NSArray<MXMetricPayload *> *)payloads API_AVAILABLE(ios(14.0)) {
  for (MXMetricPayload *p in payloads) {
    [self save:p.JSONRepresentation kind:"metrics"];
    MXForegroundExitData *fg = p.applicationExitMetrics.foregroundExitData;
    if (fg) {
      mk9::ios::watch::Log(
          "MetricKit foreground exits (%s .. %s): normal %lu, memory limit (jetsam) %lu, watchdog %lu, bad access "
          "%lu, illegal instruction %lu, abnormal %lu",
          p.timeStampBegin.description.UTF8String, p.timeStampEnd.description.UTF8String,
          (unsigned long)fg.cumulativeNormalAppExitCount, (unsigned long)fg.cumulativeMemoryResourceLimitExitCount,
          (unsigned long)fg.cumulativeAppWatchdogExitCount, (unsigned long)fg.cumulativeBadAccessExitCount,
          (unsigned long)fg.cumulativeIllegalInstructionExitCount, (unsigned long)fg.cumulativeAbnormalExitCount);
    }
  }
}
- (void)didReceiveDiagnosticPayloads:(NSArray<MXDiagnosticPayload *> *)payloads API_AVAILABLE(ios(14.0)) {
  for (MXDiagnosticPayload *p in payloads) {
    [self save:p.JSONRepresentation kind:"diagnostics"];
    for (MXCrashDiagnostic *c in p.crashDiagnostics) {
      mk9::ios::watch::Log("MetricKit crash: exception type %s code %s signal %s, %s%s",
                           c.exceptionType.description.UTF8String ?: "-", c.exceptionCode.description.UTF8String ?: "-",
                           c.signal.description.UTF8String ?: "-", c.terminationReason.UTF8String ?: "",
                           c.virtualMemoryRegionInfo ? (" | " + std::string(c.virtualMemoryRegionInfo.UTF8String)).c_str()
                                                     : "");
    }
    for (MXHangDiagnostic *h in p.hangDiagnostics) {
      mk9::ios::watch::Log("MetricKit hang: %s", h.hangDuration.description.UTF8String ?: "?");
    }
  }
}
@end

namespace mk9::ios::watch {
namespace {

id g_metric_subscriber = nil;
std::vector<id> g_observers;

void Observe(NSNotificationName name, void (^block)(NSNotification *)) {
  g_observers.push_back([NSNotificationCenter.defaultCenter addObserverForName:name
                                                                        object:nil
                                                                         queue:nil
                                                                    usingBlock:block]);
}

void SetAppState(const char *state, const char *why) {
  g_app_state.store(state);
  Live l = Get();
  Log("app %s (%s) at %.1f s: %s", state, why, Uptime(), LiveSummary(l).c_str());
  WriteCrumb("running", l);
}

void InstallObservers() {
  // build 9 (owner): the game pauses whenever the app is not active - home, the app switcher, a call, Control
  // Centre, a notification pulled down: the game thread stops at its next Swap, nothing more is presented (no GPU
  // work in the background), the audio output pauses, and the logs are flushed. Active again: audio resumes and the
  // game continues from the frame it stopped at.
  Observe(UIApplicationWillResignActiveNotification, ^(NSNotification *) {
    mk9::hitch::SetAppPaused(true);
    rex::audio::sdl::SetOutputPaused(true);
    SetAppState("inactive", "home / app switcher / call / Control Centre / notification: game paused");
    mk9::perf::Flush("app inactive");
  });
  Observe(UIApplicationDidBecomeActiveNotification, ^(NSNotification *) {
    SetAppState("active", "active again: game resumed");
    rex::audio::sdl::SetOutputPaused(false);
    mk9::hitch::SetAppPaused(false);
  });
  Observe(UIApplicationDidEnterBackgroundNotification, ^(NSNotification *) {
    mk9::hitch::SetAppPaused(true);  // already paused by resign-active; kept in case iOS skipped it
    SetAppState("background", "entered the background");
    mk9::perf::Flush("app in background");
  });
  Observe(UIApplicationWillEnterForegroundNotification, ^(NSNotification *) {
    SetAppState("inactive", "returning to the foreground (resumes when active)");
  });
  Observe(UIApplicationWillTerminateNotification, ^(NSNotification *) {
    Live l = Get();
    WriteCrumb("clean-exit", l);
  });
  Observe(UIApplicationDidReceiveMemoryWarningNotification, ^(NSNotification *) {
    Live l = Get();
    Log("iOS memory warning at %.1f s: %s", Uptime(), LiveSummary(l).c_str());
  });
  Observe(AVAudioSessionInterruptionNotification, ^(NSNotification *note) {
    // SDL's CoreAudio back end pauses its AudioQueue on "began" and restarts it on "ended"; the pump keeps the game's
    // audio clock going meanwhile (audio_sdl_pump: frames dropped while the device does not consume, no backlog).
    const NSUInteger type = [note.userInfo[AVAudioSessionInterruptionTypeKey] unsignedIntegerValue];
    const NSUInteger options = [note.userInfo[AVAudioSessionInterruptionOptionKey] unsignedIntegerValue];
    long reason = -1;
    if (@available(iOS 14.5, *)) {
      if (NSNumber *r = note.userInfo[AVAudioSessionInterruptionReasonKey]) reason = r.longValue;
    }
    Log("audio session interruption %s%s (reason %ld) at %.1f s",
        type == AVAudioSessionInterruptionTypeBegan ? "BEGAN" : "ENDED",
        type == AVAudioSessionInterruptionTypeEnded
            ? ((options & AVAudioSessionInterruptionOptionShouldResume) ? ", should resume" : ", no resume hint")
            : "",
        reason, Uptime());
  });
  Observe(AVAudioSessionRouteChangeNotification, ^(NSNotification *note) {
    Log("audio route change (reason %lu) at %.1f s",
        (unsigned long)[note.userInfo[AVAudioSessionRouteChangeReasonKey] unsignedIntegerValue], Uptime());
  });
  Observe(AVAudioSessionMediaServicesWereResetNotification, ^(NSNotification *) {
    Log("audio media services were reset at %.1f s", Uptime());
  });
  Observe(UIScreenCapturedDidChangeNotification, ^(NSNotification *note) {
    UIScreen *screen = (UIScreen *)note.object ?: UIScreen.mainScreen;
    Live l = Get();
    Log("screen capture / recording %s at %.1f s: %s", screen.captured ? "STARTED" : "stopped", Uptime(),
        LiveSummary(l).c_str());
  });
  Observe(NSProcessInfoThermalStateDidChangeNotification, ^(NSNotification *) {
    g_wake.notify_all();  // the watcher logs the change with this moment's frame cost now, not up to 1 s later
  });
}

}  // namespace

Live Get() {
  std::lock_guard lock(g_live_mutex);
  return g_live;
}

void Start() {
  static std::once_flag once;
  std::call_once(once, [] {
    g_start = Clock::now();
    std::error_code ec;
    const std::filesystem::path logs = rex::filesystem::GetExecutableFolder() / "logs";
    std::filesystem::create_directories(logs, ec);
    g_logs = logs.string();
    std::snprintf(g_crumb_path, sizeof(g_crumb_path), "%s/breadcrumb.txt", g_logs.c_str());
    std::snprintf(g_crumb_tmp, sizeof(g_crumb_tmp), "%s/breadcrumb.tmp", g_logs.c_str());
    std::snprintf(g_signal_path, sizeof(g_signal_path), "%s/breadcrumb_signal.txt", g_logs.c_str());
    ReportPreviousRun();
    InstallSignals();
    {
      UIApplicationState st = UIApplicationStateActive;
      if (NSThread.isMainThread) st = UIApplication.sharedApplication.applicationState;
      g_app_state.store(st == UIApplicationStateBackground ? "background" : st == UIApplicationStateInactive ? "inactive"
                                                                                                         : "active");
    }
    InstallObservers();
    if (@available(iOS 14.0, *)) {
      MK9MetricSubscriber *sub = [MK9MetricSubscriber new];
      g_metric_subscriber = sub;
      [MXMetricManager.sharedManager addSubscriber:sub];
      // Reports iOS already holds (iOS 15+ delivers a crash's diagnostics at the next launch).
      NSArray<MXDiagnosticPayload *> *past = MXMetricManager.sharedManager.pastDiagnosticPayloads;
      if (past.count) [sub didReceiveDiagnosticPayloads:past];
    }
    Live l;
    WriteCrumb("running", l);
    std::thread(Loop).detach();
  });
}

}  // namespace mk9::ios::watch
