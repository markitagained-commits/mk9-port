// libmk9guard.so (fix/play-crash, 2026-11-28): a small crash guard loaded by Java before libmain.so.
// - sigaction handlers (SIGSEGV SIGBUS SIGILL SIGFPE SIGABRT SIGTRAP) on the alternate signal stack bionic gives every
//   thread; on a fatal signal it writes logs/tombstone_guard.txt (async-signal-safe: open/write only, static buffers):
//   one summary line, signal/code/fault address, registers, a frame-pointer walk and an unwinder backtrace with
//   module+offset, the /proc/self/maps lines of those frames, thread name, RSS/free memory, uptime, the last 200 log
//   lines, the device/GPU header and the last stage reached. Then it hands the signal to the previous handler
//   (debuggerd -> ApplicationExitInfo tombstone).
// - The game's SDK installs its own SIGSEGV/SIGILL/SIGBUS handler later. A watchdog thread notices and wraps it: the
//   SDK still sees every fault first (guest memory, MMIO), but the same fault repeating 3 times in a row on a thread
//   (main's SDK handler returns on a fault it does not own, so the instruction faults forever: a frozen app, no log)
//   is treated as fatal and reported.
// - logs/stage.txt: the last stage reached, rewritten at each stage (survives SIGKILL / low-memory kills).
// - __android_log_write/__android_log_print are interposed (-z global) to keep a 200-line ring; stages are also
//   detected from those lines.
// - Vulkan swapchain hook (2026-11-29): libmain.so imports no vk* symbol; volk and SDL get vkGetInstanceProcAddr with
//   dlsym() and everything else through it. The guard patches libmain's GOT slot for dlsym (after libmain is loaded,
//   before SDL_main runs) and hands out wrappers for vkGetInstanceProcAddr / vkGetDeviceProcAddr / vkCreateDevice /
//   vkGetPhysicalDeviceSurfaceFormatsKHR / vkCreateSwapchainKHR. Mali-G68 on Android 17 crashed inside
//   vkCreateSwapchainKHR (gralloc rejected AHB format 0x3b, R10G10B10A10). See "Vulkan swapchain hook" below.
// - Run 3 (2026-11-29): the format 0 swapchain is followed into vkGetSwapchainImagesKHR / vkCreateImageView /
//   vkCreateRenderPass(2) / vkCreateFramebuffer (format 0 for a swapchain thing -> the real swapchain format);
//   vkGetPhysicalDeviceSurfaceFormats(2)KHR calls logged with their caller; vkCreateDevice logs requested vs available
//   features / extensions / formats / memory heaps and switches off what the device lacks; D24S8 / X8D24 fall back to
//   D32S8 / D32 when the device cannot attach them; pipeline cache blobs from another GPU/driver are dropped; the first
//   50 results of every wrapped call are logged ("vk:" lines in stages.log, fsync'd). libmain's sigaction / signal
//   imports are hooked so the guard stays the first handler and writes its tombstone even when the game's own
//   SIGSEGV handler gives up (run 3 died with SIGNALED 11 and no tombstone of any kind).
// - Build 4 (2026-11-29, run 4: "stack corruption detected" SIGABRT in libGLES_mali under vkCreatePipelineLayout, called
//   from libmain+0x4ef8940): hook modes Full / Minimal / Off and the optional Khronos validation layer (tester Setup
//   screen); a "last vk call" breadcrumb for every vk function the game loads (wrappers + assembly trampolines) in the
//   tombstone; read-only logging + validation of vkCreateDescriptorSetLayout / vkCreatePipelineLayout; the full device
//   limits; BGRA8 render targets made RGBA8 like the swapchain; the BC1-BC5 CPU-decode fallback. See mk9guard_crumbs.h,
//   mk9guard_vk4.h, bc_decode.h.
// Build: android/guard/build.sh (NDK sysroot; no game code).
#define _GNU_SOURCE
#include <android/log.h>
#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include <unwind.h>
#include <vulkan/vulkan.h>

#define TAG "mk9guard"
#define RING_LINES 200
#define RING_LINE 240

static char g_logs[512];
static char g_header[4096];
static char g_stage[96] = "none";
static char g_stage_path[600], g_tomb_path[600], g_stages_log[600];
static struct timespec g_start;
static char g_ring[RING_LINES][RING_LINE];
static volatile unsigned g_ring_next;
static pthread_mutex_t g_ring_mu = PTHREAD_MUTEX_INITIALIZER;

static const int kSigs[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP};
static struct sigaction g_prev[65];   // what was there before the guard (debuggerd/ART)
static struct sigaction g_inner[65];  // a handler installed after the guard (the game SDK), wrapped
static volatile int g_has_inner[65];
static volatile int g_in_crash;
// Vulkan hook mode (tester Setup screen, build 4): Off = no Vulkan interception (crash logging only), Minimal = the
// swapchain format fix and its format follow-ups only, Full = everything (default).
enum { MODE_OFF = 0, MODE_MINIMAL = 1, MODE_FULL = 2 };
static volatile int g_hook_mode = MODE_FULL;
static volatile int g_validation;
static volatile int g_surface_has_bgra;  // the surface lists a B8G8R8A8 format

// ---- tiny async-signal-safe writer ----
typedef struct { int fd; char b[4096]; size_t n; } Out;
static void o_flush(Out* o) { if (o->n && o->fd >= 0) { ssize_t r = write(o->fd, o->b, o->n); (void)r; } o->n = 0; }
static void o_s(Out* o, const char* s) { while (s && *s) { if (o->n == sizeof o->b) o_flush(o); o->b[o->n++] = *s++; } }
static void o_hex(Out* o, uint64_t v) { char t[19] = "0x"; for (int i = 0; i < 16; i++) t[2 + i] = "0123456789abcdef"[(v >> (60 - 4 * i)) & 15]; t[18] = 0; o_s(o, t); }
static void o_dec(Out* o, long long v) { char t[24]; int i = 23; t[i] = 0; int neg = v < 0; unsigned long long u = neg ? -(unsigned long long)v : (unsigned long long)v; do { t[--i] = '0' + u % 10; u /= 10; } while (u && i > 1); if (neg) t[--i] = '-'; o_s(o, t + i); }

static long long now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (t.tv_sec - g_start.tv_sec) * 1000LL + (t.tv_nsec - g_start.tv_nsec) / 1000000; }

static int read_file(const char* path, char* buf, size_t cap) {
  int fd = open(path, O_RDONLY | O_CLOEXEC); if (fd < 0) { buf[0] = 0; return 0; }
  size_t n = 0; ssize_t r; while (n + 1 < cap && (r = read(fd, buf + n, cap - 1 - n)) > 0) n += (size_t)r;
  close(fd); buf[n] = 0; return (int)n;
}
static long long kb_field(const char* text, const char* key) {
  const char* p = strstr(text, key); if (!p) return -1; p += strlen(key);
  while (*p == ' ' || *p == '\t' || *p == ':') p++; long long v = 0; while (*p >= '0' && *p <= '9') v = v * 10 + (*p++ - '0'); return v;
}

// ---- stage breadcrumb ----
static void write_stage(const char* stage, const char* detail) {
  if (!g_stage_path[0]) return;
  if (strcmp(stage, g_stage) != 0) { strncpy(g_stage, stage, sizeof g_stage - 1); }
  char st[2048]; read_file("/proc/self/status", st, sizeof st);
  Out o; o.n = 0;
  o.fd = open(g_stage_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  o_s(&o, "stage="); o_s(&o, stage); o_s(&o, " t="); o_dec(&o, now_ms()); o_s(&o, "ms rss=");
  o_dec(&o, kb_field(st, "VmRSS") / 1024); o_s(&o, "MB pid="); o_dec(&o, getpid());
  if (detail && *detail) { o_s(&o, " "); o_s(&o, detail); }
  o_s(&o, "\n"); o_flush(&o); if (o.fd >= 0) { fsync(o.fd); close(o.fd); }
  o.fd = open(g_stages_log, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
  o_s(&o, stage); o_s(&o, " +"); o_dec(&o, now_ms()); o_s(&o, "ms rss="); o_dec(&o, kb_field(st, "VmRSS") / 1024); o_s(&o, "MB");
  if (detail && *detail) { o_s(&o, " "); o_s(&o, detail); }
  o_s(&o, "\n"); o_flush(&o); if (o.fd >= 0) close(o.fd);
}

static const char* kOrder[] = {"setup", "iso_check", "sdl_init", "vulkan_instance", "vulkan_device", "swapchain",
                               "pipeline_cache", "game_boot", "first_frame"};
static int stage_rank(const char* s) { for (int i = 0; i < 9; i++) if (!strcmp(s, kOrder[i])) return i; return -1; }

// Native stages from the game's own log lines (strings in libmain.so).
static void stage_from_line(const char* m) {
  const char* s = NULL;
  if (strstr(m, "Vulkan instance API version") || strstr(m, "quality preset")) s = "vulkan_instance";
  else if (strstr(m, "Renderer: ") || strstr(m, "| driver version")) s = "vulkan_device";
  else if (strstr(m, "Swapchain: ")) s = "swapchain";
  else if (strstr(m, "Pipeline cache: ") || strstr(m, "pipeline cache")) s = "pipeline_cache";
  else if (strstr(m, "Loading XEX image") || strstr(m, "game files: sizes checked")) s = "game_boot";
  else if (strstr(m, "[presenter]") || strstr(m, "[mk9] Swap ")) s = "first_frame";
  if (s && stage_rank(s) > stage_rank(g_stage)) write_stage(s, NULL);
  if (strstr(m, "failed") || strstr(m, "Missing") || strstr(m, "Unable to")) {
    // Failures are kept in stages.log too: one line, so the report shows what failed at that stage.
    if (g_stages_log[0]) { int fd = open(g_stages_log, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
      if (fd >= 0) { Out o; o.fd = fd; o.n = 0; o_s(&o, "  ! "); o_s(&o, m); o_s(&o, "\n"); o_flush(&o); close(fd); } }
  }
}

static void ring_add(int prio, const char* tag, const char* msg) {
  if (!msg) return;
  pthread_mutex_lock(&g_ring_mu);
  char* d = g_ring[g_ring_next % RING_LINES];
  snprintf(d, RING_LINE, "%lld %c %s: %s", now_ms(), "??VDIWEF"[prio & 7], tag ? tag : "", msg);
  g_ring_next++;
  pthread_mutex_unlock(&g_ring_mu);
  stage_from_line(msg);
}

// ---- interposed liblog (resolved before liblog when the linker honours DF_1_GLOBAL) ----
typedef int (*log_write_fn)(int, const char*, const char*);
typedef int (*log_vprint_fn)(int, const char*, const char*, va_list);
static log_write_fn real_write(void) { static log_write_fn f; if (!f) f = (log_write_fn)dlsym(RTLD_NEXT, "__android_log_write"); return f; }
static log_vprint_fn real_vprint(void) { static log_vprint_fn f; if (!f) f = (log_vprint_fn)dlsym(RTLD_NEXT, "__android_log_vprint"); return f; }
__attribute__((visibility("default"))) int __android_log_write(int prio, const char* tag, const char* text) {
  ring_add(prio, tag, text);
  log_write_fn f = real_write(); return f ? f(prio, tag, text) : 0;
}
__attribute__((visibility("default"))) int __android_log_print(int prio, const char* tag, const char* fmt, ...) {
  char buf[1024]; va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
  ring_add(prio, tag, buf);
  log_write_fn f = real_write(); return f ? f(prio, tag, buf) : 0;
}
__attribute__((visibility("default"))) int __android_log_vprint(int prio, const char* tag, const char* fmt, va_list ap) {
  char buf[1024]; va_list c; va_copy(c, ap); vsnprintf(buf, sizeof buf, fmt, c); va_end(c);
  ring_add(prio, tag, buf);
  log_vprint_fn f = real_vprint(); return f ? f(prio, tag, fmt, ap) : 0;
}

// ---- tombstone ----
static void o_vk_breadcrumbs(Out* o);  // mk9guard_vk4.h
static char g_maps[256 * 1024];
static uintptr_t g_frames[64];
static int g_nframes;

static const char* sig_name(int s) {
  switch (s) { case SIGSEGV: return "SIGSEGV"; case SIGBUS: return "SIGBUS"; case SIGILL: return "SIGILL";
    case SIGFPE: return "SIGFPE"; case SIGABRT: return "SIGABRT"; case SIGTRAP: return "SIGTRAP"; } return "?";
}
static const char* code_name(int s, int c) {
  if (c == SI_USER) return "SI_USER"; if (c == SI_TKILL) return "SI_TKILL"; if (c == SI_QUEUE) return "SI_QUEUE";
  if (s == SIGSEGV) return c == SEGV_MAPERR ? "SEGV_MAPERR" : c == SEGV_ACCERR ? "SEGV_ACCERR" : "?";
  if (s == SIGBUS) return c == BUS_ADRALN ? "BUS_ADRALN" : c == BUS_ADRERR ? "BUS_ADRERR" : c == BUS_OBJERR ? "BUS_OBJERR" : "?";
  if (s == SIGILL) return c == ILL_ILLOPC ? "ILL_ILLOPC" : c == ILL_ILLOPN ? "ILL_ILLOPN" : c == ILL_PRVOPC ? "ILL_PRVOPC" : "?";
  if (s == SIGFPE) return c == FPE_INTDIV ? "FPE_INTDIV" : "?";
  return "?";
}
// Finds pc in the maps text: module path (or "?") and offset (pc - start + file offset).
static void lookup(uintptr_t pc, const char** name, size_t* name_len, uintptr_t* off, const char** line, size_t* line_len) {
  *name = "?"; *name_len = 1; *off = pc; *line = NULL; *line_len = 0;
  const char* p = g_maps;
  while (*p) {
    const char* e = strchr(p, '\n'); if (!e) e = p + strlen(p);
    uintptr_t lo = 0, hi = 0, fo = 0; const char* q = p;
    while (*q && *q != '-') { lo = lo * 16 + (*q <= '9' ? *q - '0' : (*q | 32) - 'a' + 10); q++; } q++;
    while (*q && *q != ' ') { hi = hi * 16 + (*q <= '9' ? *q - '0' : (*q | 32) - 'a' + 10); q++; }
    if (pc >= lo && pc < hi) {
      q++; q += 5;  // perms + space
      while (*q && *q != ' ') { fo = fo * 16 + (*q <= '9' ? *q - '0' : (*q | 32) - 'a' + 10); q++; }
      const char* path = q; int fields = 0;  // skip " dev inode"
      while (path < e && fields < 2) { while (path < e && *path == ' ') path++; while (path < e && *path != ' ') path++; fields++; }
      while (path < e && *path == ' ') path++;
      if (path < e) { const char* slash = path; for (const char* r = path; r < e; r++) if (*r == '/') slash = r + 1; *name = slash; *name_len = e - slash; }
      *off = pc - lo + fo; *line = p; *line_len = e - p; return;
    }
    p = *e ? e + 1 : e;
  }
}
static void o_frame(Out* o, int i, uintptr_t pc) {
  const char* n; size_t nl; uintptr_t off; const char* l; size_t ll;
  lookup(pc, &n, &nl, &off, &l, &ll);
  o_s(o, "  #"); if (i < 10) o_s(o, "0"); o_dec(o, i); o_s(o, " pc "); o_hex(o, off); o_s(o, "  ");
  char tmp[160]; size_t k = nl < sizeof tmp - 1 ? nl : sizeof tmp - 1; memcpy(tmp, n, k); tmp[k] = 0; o_s(o, tmp);
  Dl_info dl; if (dladdr((void*)pc, &dl) && dl.dli_sname) { o_s(o, " ("); o_s(o, dl.dli_sname); o_s(o, ")"); }
  o_s(o, "\n");
}
static _Unwind_Reason_Code unwind_cb(struct _Unwind_Context* c, void* arg) {
  (void)arg; uintptr_t pc = _Unwind_GetIP(c); if (!pc || g_nframes >= 64) return _URC_END_OF_STACK;
  g_frames[g_nframes++] = pc; return _URC_NO_REASON;
}

static void write_tombstone(int sig, siginfo_t* info, void* ctx, const char* why) {
  static char buf[16384];
  read_file("/proc/self/maps", g_maps, sizeof g_maps);
  uintptr_t pc = 0, lr = 0, sp = 0, fp = 0;
#if defined(__aarch64__)
  ucontext_t* uc = (ucontext_t*)ctx;
  if (uc) { pc = uc->uc_mcontext.pc; lr = uc->uc_mcontext.regs[30]; sp = uc->uc_mcontext.sp; fp = uc->uc_mcontext.regs[29]; }
#endif
  const char* n; size_t nl; uintptr_t off; const char* l; size_t ll; lookup(pc, &n, &nl, &off, &l, &ll);
  char mod[128]; size_t k = nl < sizeof mod - 1 ? nl : sizeof mod - 1; memcpy(mod, n, k); mod[k] = 0;
  char tpath[64], tname[32] = "?"; snprintf(tpath, sizeof tpath, "/proc/self/task/%d/comm", (int)gettid());
  read_file(tpath, tname, sizeof tname); for (char* c = tname; *c; c++) if (*c == '\n') *c = 0;

  Out o; o.n = 0; o.fd = open(g_tomb_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  // Summary line first.
  o_s(&o, "MK9 CRASH: "); o_s(&o, sig_name(sig)); o_s(&o, " ("); o_s(&o, code_name(sig, info ? info->si_code : 0));
  o_s(&o, ") in "); o_s(&o, mod); o_s(&o, "+"); o_hex(&o, off); o_s(&o, " fault addr "); o_hex(&o, info ? (uintptr_t)info->si_addr : 0);
  o_s(&o, " thread '"); o_s(&o, tname); o_s(&o, "' at stage "); o_s(&o, g_stage); o_s(&o, " after "); o_dec(&o, now_ms() / 1000); o_s(&o, " s");
  if (why) { o_s(&o, " ["); o_s(&o, why); o_s(&o, "]"); }
  o_s(&o, "\n");
  o_vk_breadcrumbs(&o);
  o_s(&o, "\n");
  o_s(&o, g_header);
  read_file("/proc/self/status", buf, sizeof buf);
  o_s(&o, "memory: rss "); o_dec(&o, kb_field(buf, "VmRSS") / 1024); o_s(&o, " MB, peak "); o_dec(&o, kb_field(buf, "VmHWM") / 1024);
  o_s(&o, " MB, swap "); o_dec(&o, kb_field(buf, "VmSwap") / 1024);
  read_file("/proc/meminfo", buf, sizeof buf);
  o_s(&o, " MB; device available "); o_dec(&o, kb_field(buf, "MemAvailable") / 1024); o_s(&o, " MB of "); o_dec(&o, kb_field(buf, "MemTotal") / 1024); o_s(&o, " MB\n");
  o_s(&o, "signal "); o_dec(&o, sig); o_s(&o, " code "); o_dec(&o, info ? info->si_code : 0); o_s(&o, " pid "); o_dec(&o, getpid()); o_s(&o, " tid "); o_dec(&o, gettid()); o_s(&o, "\n");
#if defined(__aarch64__)
  if (uc) {
    for (int i = 0; i < 29; i++) { o_s(&o, i < 10 ? " x0" : " x"); o_dec(&o, i); o_s(&o, " "); o_hex(&o, uc->uc_mcontext.regs[i]); if (i % 4 == 3) o_s(&o, "\n"); }
    o_s(&o, "\n fp "); o_hex(&o, fp); o_s(&o, " lr "); o_hex(&o, lr); o_s(&o, " sp "); o_hex(&o, sp); o_s(&o, " pc "); o_hex(&o, pc); o_s(&o, "\n");
  }
#endif
  // Backtrace: pc, lr, then frame records (fp chain), then the unwinder (from the handler; may stop at the signal frame).
  o_s(&o, "\nbacktrace (frame pointers):\n");
  int idx = 0; uintptr_t frames[64]; int nf = 0;
  frames[nf++] = pc; if (lr) frames[nf++] = lr;
  uintptr_t f = fp;
  for (int i = 0; i < 40 && f >= sp && f < sp + (16u << 20) && !(f & 7); i++) {
    uintptr_t* rec = (uintptr_t*)f; uintptr_t next = rec[0], ret = rec[1];
    if (!ret || nf >= 64) break; if (ret != lr || i > 0) frames[nf++] = ret; if (next <= f) break; f = next;
  }
  for (int i = 0; i < nf; i++) o_frame(&o, idx++, frames[i]);
  g_nframes = 0; _Unwind_Backtrace(unwind_cb, NULL);
  o_s(&o, "backtrace (unwinder):\n");
  for (int i = 0; i < g_nframes; i++) o_frame(&o, i, g_frames[i]);
  // maps excerpt: the mapping of every frame, once.
  o_s(&o, "\nmaps (frames):\n");
  const char* seen[80]; int ns = 0;
  for (int i = 0; i < nf + g_nframes; i++) {
    uintptr_t a = i < nf ? frames[i] : g_frames[i - nf];
    lookup(a, &n, &nl, &off, &l, &ll); if (!l) continue;
    int dup = 0; for (int j = 0; j < ns; j++) if (seen[j] == l) dup = 1; if (dup || ns >= 80) continue; seen[ns++] = l;
    char line[300]; size_t m = ll < sizeof line - 2 ? ll : sizeof line - 2; memcpy(line, l, m); line[m] = '\n'; line[m + 1] = 0; o_s(&o, "  "); o_s(&o, line);
  }
  if (info && (sig == SIGSEGV || sig == SIGBUS)) {
    lookup((uintptr_t)info->si_addr, &n, &nl, &off, &l, &ll);
    o_s(&o, "fault address mapping: ");
    if (l) { char line[300]; size_t m = ll < sizeof line - 2 ? ll : sizeof line - 2; memcpy(line, l, m); line[m] = '\n'; line[m + 1] = 0; o_s(&o, line); }
    else o_s(&o, "(unmapped)\n");
  }
  o_s(&o, "\nstages:\n"); read_file(g_stages_log, buf, sizeof buf); o_s(&o, buf);
  o_s(&o, "\nlast log lines:\n");
  unsigned end = g_ring_next, start = end > RING_LINES ? end - RING_LINES : 0;
  for (unsigned i = start; i < end; i++) { o_s(&o, g_ring[i % RING_LINES]); o_s(&o, "\n"); }
  if (end == 0) o_s(&o, "(none captured in-process: see logcat.txt in the report)\n");
  o_flush(&o); if (o.fd >= 0) { fsync(o.fd); close(o.fd); }
  // One line to logcat too.
  char sum[400]; snprintf(sum, sizeof sum, "fatal %s in %s+0x%lx at stage %s (logs/tombstone_guard.txt)", sig_name(sig), mod, (unsigned long)off, g_stage);
  log_write_fn w = real_write(); if (w) w(ANDROID_LOG_FATAL, TAG, sum);
}

static void call_action(struct sigaction* a, int sig, siginfo_t* info, void* ctx) {
  if (a->sa_flags & SA_SIGINFO) { if (a->sa_sigaction) a->sa_sigaction(sig, info, ctx); }
  else if (a->sa_handler != SIG_DFL && a->sa_handler != SIG_IGN && a->sa_handler) a->sa_handler(sig);
}
static int is_default(struct sigaction* a) { return !(a->sa_flags & SA_SIGINFO) && (a->sa_handler == SIG_DFL || a->sa_handler == SIG_IGN); }

static void die(int sig, siginfo_t* info, void* ctx, const char* why) {
  if (__sync_lock_test_and_set(&g_in_crash, 1) == 0) write_tombstone(sig, info, ctx, why);
  // Hand over to what was there before the guard (debuggerd's handler: the system tombstone / ApplicationExitInfo).
  struct sigaction dfl; memset(&dfl, 0, sizeof dfl); dfl.sa_handler = SIG_DFL;
  sigaction(sig, is_default(&g_prev[sig]) ? &dfl : &g_prev[sig], NULL);
  // A fault re-runs the faulting instruction into the restored handler on return; anything else is re-raised.
  if (!((sig == SIGSEGV || sig == SIGBUS || sig == SIGILL || sig == SIGFPE) && info && info->si_code > 0)) raise(sig);
}

// ---- Vulkan swapchain hook (2026-11-29) ----
// Run 2 on a Galaxy A16 (Mali-G68, Android 17): SIGSEGV in libGLES_mali.so handle_image_format, called from
// vulkan::driver::CreateSwapchainKHR, right after gralloc4 rejected AHB format 0x3b (R10G10B10A10_UNORM) with usage
// 0xb00 and the loader logged "VkGetPhysicalDeviceImageFormatProperties2 for AHB usage failed: -11". The swapchain
// request named a format (or flags / a format list) the driver cannot back.
//
// libmain.so imports no Vulkan symbol (readelf: the only related import is dlsym@LIBC, one JUMP_SLOT; BIND_NOW,
// RELRO). volk (plume) and SDL3 both fetch vkGetInstanceProcAddr with dlsym(libvulkan, ...) and everything else
// through it. So the guard patches that one GOT slot and wraps:
//   dlsym("vkGetInstanceProcAddr")      -> gipa_hook
//   gipa/gdpa("vkGetInstanceProcAddr")  -> gipa_hook,  ("vkGetDeviceProcAddr") -> gdpa_hook
//   ("vkCreateDevice")                  -> remembers device -> physical device
//   ("vkGetPhysicalDeviceSurfaceFormatsKHR") -> logs the list once per surface, and lists the formats this hook
//                                          prefers first, so the caller's own pick (and its render passes / image
//                                          views, which use the format the caller chose) already matches.
//   ("vkCreateSwapchainKHR")            -> patched copy of the create info (see swapchain_hook).
// Everything is logged to logs/stages.log (prefix "vk:") and logcat (tag mk9guard).

typedef void* (*dlsym_fn)(void*, const char*);
static dlsym_fn g_real_dlsym;
static volatile int g_hook_done;
static uintptr_t g_main_lo, g_main_hi;  // libmain.so executable range (guest code + runtime)
static char g_hook_result[200] = "not tried";
static pthread_mutex_t g_hook_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_vk_mu = PTHREAD_MUTEX_INITIALIZER;

static PFN_vkGetInstanceProcAddr g_real_gipa;
static PFN_vkGetDeviceProcAddr g_real_gdpa;
static PFN_vkCreateDevice g_real_create_device;
static PFN_vkCreateSwapchainKHR g_real_create_swapchain;
static PFN_vkGetPhysicalDeviceSurfaceFormatsKHR g_real_formats;
static PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR g_real_caps;

#define MAX_DEV 8
static struct { VkDevice dev; VkPhysicalDevice phys; } g_devs[MAX_DEV];
#define MAX_SURF 8
static VkSurfaceKHR g_logged_surf[MAX_SURF];
static int g_nlogged_surf;

static void vk_log(const char* fmt, ...) {
  char line[1024]; va_list ap; va_start(ap, fmt); vsnprintf(line, sizeof line, fmt, ap); va_end(ap);
  if (g_stages_log[0]) {
    int fd = open(g_stages_log, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    if (fd >= 0) { Out o; o.fd = fd; o.n = 0; o_s(&o, "vk: "); o_s(&o, line); o_s(&o, "\n"); o_flush(&o); fsync(fd); close(fd); }
  }
  log_write_fn w = real_write(); if (w) w(ANDROID_LOG_INFO, TAG, line);
}
// "log once" helper: returns 1 the first time a given key (small int) is seen.
static volatile int g_once[256];
static int once(int key) { return __sync_lock_test_and_set(&g_once[key & 255], 1) == 0; }
// First-50-results counter per wrapped entry point.
enum { C_IV, C_RP, C_RP2, C_FB, C_SCI, C_IMG, C_MEM, C_PC, C_GP, C_SUB, C_ACQ, C_PRES, C_FMT, C_FMT2, C_DEV, C_N };
static volatile int g_calls[C_N];
static int first50(int c) { return __sync_fetch_and_add(&g_calls[c], 1) < 50; }

static const char* fmt_name(VkFormat f) {
  switch ((int)f) {
    case 0: return "UNDEFINED"; case 4: return "R5G6B5_UNORM_PACK16"; case 9: return "R8_UNORM"; case 16: return "R8G8_UNORM"; case 37: return "R8G8B8A8_UNORM";
    case 43: return "R8G8B8A8_SRGB"; case 44: return "B8G8R8A8_UNORM"; case 50: return "B8G8R8A8_SRGB";
    case 58: return "A2R10G10B10_UNORM_PACK32"; case 64: return "A2B10G10R10_UNORM_PACK32";
    case 97: return "R16G16B16A16_SFLOAT"; case 23: return "R8G8B8_UNORM"; case 29: return "R8G8B8_SRGB";
    case 124: return "D16_UNORM"; case 125: return "X8_D24_UNORM_PACK32"; case 126: return "D32_SFLOAT";
    case 128: return "D16_UNORM_S8_UINT"; case 129: return "D24_UNORM_S8_UINT"; case 130: return "D32_SFLOAT_S8_UINT"; case 1000156009: return "R10X6G10X6B10X6A10X6_UNORM_4PACK16 (AHB 0x3b)";
    default: return "?";
  }
}

// Preference: R8G8B8A8 UNORM/SRGB, then B8G8R8A8 UNORM/SRGB, all with SRGB_NONLINEAR. 0 = not a safe format.
static int fmt_rank(VkSurfaceFormatKHR f) {
  if (f.colorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) return 0;
  switch (f.format) {
    case VK_FORMAT_R8G8B8A8_UNORM: return 4; case VK_FORMAT_R8G8B8A8_SRGB: return 3;
    case VK_FORMAT_B8G8R8A8_UNORM: return 2; case VK_FORMAT_B8G8R8A8_SRGB: return 1;
    default: return 0;
  }
}

static VkPhysicalDevice phys_of(VkDevice d) {
  VkPhysicalDevice p = VK_NULL_HANDLE;
  pthread_mutex_lock(&g_vk_mu);
  for (int i = 0; i < MAX_DEV; i++) if (g_devs[i].dev == d) { p = g_devs[i].phys; break; }
  pthread_mutex_unlock(&g_vk_mu);
  return p;
}

// ---- swapchain / image format tracking (run 3) ----
// Run 3: the game asked for a format 0 (UNDEFINED) swapchain; the hook created it as 37 R8G8B8A8_UNORM and the process
// died about a second later with no tombstone. The game's image views / render passes / framebuffers for the swapchain
// most likely still say format 0. The wrappers below put the swapchain's real format wherever the game passes 0 for
// something that belongs to the swapchain.
#define MAX_SC 16
static struct { VkSwapchainKHR sc; VkFormat fmt, asked; } g_sc[MAX_SC];
static volatile VkFormat g_sc_fmt;  // format of the newest swapchain the hook created (0 = none yet)
#define MAX_IMG 512
// Images whose format the guard knows: swapchain images (kind 1) and images the guard re-formatted (kind 2).
static struct { VkImage img; VkFormat fmt, asked; int kind; } g_img[MAX_IMG];
static int g_nimg;

static void sc_record(VkSwapchainKHR sc, VkFormat fmt, VkFormat asked) {
  pthread_mutex_lock(&g_vk_mu);
  int slot = -1;
  for (int i = 0; i < MAX_SC; i++) if (g_sc[i].sc == sc || (!g_sc[i].sc && slot < 0)) { slot = i; if (g_sc[i].sc == sc) break; }
  if (slot < 0) slot = 0;
  g_sc[slot].sc = sc; g_sc[slot].fmt = fmt; g_sc[slot].asked = asked; g_sc_fmt = fmt;
  pthread_mutex_unlock(&g_vk_mu);
}
static VkFormat sc_format(VkSwapchainKHR sc) {
  VkFormat f = VK_FORMAT_UNDEFINED;
  pthread_mutex_lock(&g_vk_mu);
  for (int i = 0; i < MAX_SC; i++) if (g_sc[i].sc == sc) { f = g_sc[i].fmt; break; }
  pthread_mutex_unlock(&g_vk_mu);
  return f ? f : g_sc_fmt;
}
static void img_record(VkImage img, VkFormat fmt, VkFormat asked, int kind) {
  if (!img) return;
  pthread_mutex_lock(&g_vk_mu);
  int slot = -1;
  for (int i = 0; i < g_nimg; i++) if (g_img[i].img == img) { slot = i; break; }
  if (slot < 0) { if (g_nimg < MAX_IMG) slot = g_nimg++; else slot = (int)((uintptr_t)img % MAX_IMG); }
  g_img[slot].img = img; g_img[slot].fmt = fmt; g_img[slot].asked = asked; g_img[slot].kind = kind;
  pthread_mutex_unlock(&g_vk_mu);
}
static int img_lookup(VkImage img, VkFormat* fmt, VkFormat* asked) {
  int kind = 0;
  pthread_mutex_lock(&g_vk_mu);
  for (int i = 0; i < g_nimg; i++) if (g_img[i].img == img) { *fmt = g_img[i].fmt; *asked = g_img[i].asked; kind = g_img[i].kind; break; }
  pthread_mutex_unlock(&g_vk_mu);
  return kind;
}
static void img_forget(VkImage img) {
  pthread_mutex_lock(&g_vk_mu);
  for (int i = 0; i < g_nimg; i++) if (g_img[i].img == img) { g_img[i] = g_img[--g_nimg]; break; }
  pthread_mutex_unlock(&g_vk_mu);
}

#include "mk9guard_crumbs.h"

// Who called a wrapper: "libmain.so+0x1234" (for the formats logs).
static void caller_of(void* ra, char* out, size_t cap) {
  Dl_info d; memset(&d, 0, sizeof d);
  if (ra && dladdr(ra, &d) && d.dli_fname) {
    const char* b = strrchr(d.dli_fname, '/'); b = b ? b + 1 : d.dli_fname;
    snprintf(out, cap, "%s+0x%lx%s%s", b, (unsigned long)((uintptr_t)ra - (uintptr_t)d.dli_fbase), d.dli_sname ? " " : "", d.dli_sname ? d.dli_sname : "");
  } else snprintf(out, cap, "%p", ra);
}

static void* libvulkan(void) {
  static void* h; if (!h) h = dlopen("libvulkan.so", RTLD_NOW | RTLD_NOLOAD); if (!h) h = dlopen("libvulkan.so", RTLD_NOW);
  return h;
}
static void ensure_wsi_queries(void) {
  if (!g_real_formats && libvulkan())
    g_real_formats = (PFN_vkGetPhysicalDeviceSurfaceFormatsKHR)dlsym(libvulkan(), "vkGetPhysicalDeviceSurfaceFormatsKHR");
  if (!g_real_caps && libvulkan())
    g_real_caps = (PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)dlsym(libvulkan(), "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
}

// Full list from the driver (caller frees). Returns count, or -1.
static int get_formats(VkPhysicalDevice p, VkSurfaceKHR s, VkSurfaceFormatKHR** out, VkResult* res) {
  *out = NULL; ensure_wsi_queries(); if (!g_real_formats) { *res = VK_ERROR_INITIALIZATION_FAILED; return -1; }
  uint32_t n = 0; *res = g_real_formats(p, s, &n, NULL); if (*res != VK_SUCCESS) return -1;
  VkSurfaceFormatKHR* v = (VkSurfaceFormatKHR*)calloc(n ? n : 1, sizeof *v);
  if (!v) { *res = VK_ERROR_OUT_OF_HOST_MEMORY; return -1; }
  *res = g_real_formats(p, s, &n, v);
  if (*res != VK_SUCCESS && *res != VK_INCOMPLETE) { free(v); return -1; }
  *out = v; return (int)n;
}

static void log_formats_once(VkSurfaceKHR s, const VkSurfaceFormatKHR* v, int n) {
  pthread_mutex_lock(&g_vk_mu);
  int seen = 0; for (int i = 0; i < g_nlogged_surf; i++) if (g_logged_surf[i] == s) seen = 1;
  if (!seen && g_nlogged_surf < MAX_SURF) g_logged_surf[g_nlogged_surf++] = s;
  pthread_mutex_unlock(&g_vk_mu);
  for (int i = 0; i < n; i++) if (v[i].format == VK_FORMAT_B8G8R8A8_UNORM || v[i].format == VK_FORMAT_B8G8R8A8_SRGB) g_surface_has_bgra = 1;
  if (seen) return;
  char b[900]; size_t k = 0; b[0] = 0;
  for (int i = 0; i < n && k + 80 < sizeof b; i++)
    k += snprintf(b + k, sizeof b - k, "%s%d %s/cs%d", i ? ", " : "", (int)v[i].format, fmt_name(v[i].format), (int)v[i].colorSpace);
  vk_log("surface %p reports %d formats: %s", (void*)s, n, b);
}

// The surface's own list, logged; the safe formats (fmt_rank > 0) moved to the front in preference order, the
// rest kept after them in the driver's order. Callers that pick "the first sRGB 8888" or "formats[0]" (SDL's
// renderer does the latter when its wanted format is missing) then pick R8G8B8A8_UNORM and build their render passes
// and views for it. Nothing is removed, so a caller asking for a specific listed format still finds it.
static VKAPI_ATTR VkResult VKAPI_CALL formats_hook(VkPhysicalDevice p, VkSurfaceKHR s, uint32_t* count, VkSurfaceFormatKHR* out) {
  VKB("vkGetPhysicalDeviceSurfaceFormatsKHR");
  char who[160]; caller_of(__builtin_return_address(0), who, sizeof who);
  uint32_t asked = count ? *count : 0;
  VkSurfaceFormatKHR* v; VkResult r;
  int n = get_formats(p, s, &v, &r);
  if (n < 0) {
    VkResult rr = g_real_formats ? g_real_formats(p, s, count, out) : r;
    vk_log("vkGetPhysicalDeviceSurfaceFormatsKHR from %s: own query failed (%d), passed through -> %d", who, (int)r, (int)rr);
    return rr;
  }
  log_formats_once(s, v, n);
  // stable sort by rank, descending
  for (int i = 1; i < n; i++) {
    VkSurfaceFormatKHR x = v[i]; int j = i - 1;
    while (j >= 0 && fmt_rank(v[j]) < fmt_rank(x)) { v[j + 1] = v[j]; j--; }
    v[j + 1] = x;
  }
  VkResult res;
  if (!count) { free(v); return VK_ERROR_INITIALIZATION_FAILED; }
  if (!out) { *count = (uint32_t)n; res = VK_SUCCESS; }
  else {
    uint32_t c = asked < (uint32_t)n ? asked : (uint32_t)n;
    memcpy(out, v, c * sizeof *v); *count = c;
    res = c < (uint32_t)n ? VK_INCOMPLETE : VK_SUCCESS;
  }
  if (first50(C_FMT)) {
    if (!out) vk_log("vkGetPhysicalDeviceSurfaceFormatsKHR from %s: count query -> %u formats, result %d", who, *count, (int)res);
    else vk_log("vkGetPhysicalDeviceSurfaceFormatsKHR from %s: array of %u -> wrote %u, first %d %s/cs%d, result %d%s", who,
                asked, *count, *count ? (int)out[0].format : -1, *count ? fmt_name(out[0].format) : "-",
                *count ? (int)out[0].colorSpace : -1, (int)res,
                asked == 0 ? " (caller passed an array with count 0: it gets no formats and may fall back to UNDEFINED)" : "");
  }
  free(v);
  return res;
}

// vkGetPhysicalDeviceSurfaceFormats2KHR (VK_KHR_get_surface_capabilities2): same reordering as above, each
// VkSurfaceFormat2KHR keeps the caller's sType/pNext and gets the reordered surfaceFormat.
static PFN_vkGetPhysicalDeviceSurfaceFormats2KHR g_real_formats2;
static VKAPI_ATTR VkResult VKAPI_CALL formats2_hook(VkPhysicalDevice p, const VkPhysicalDeviceSurfaceInfo2KHR* info,
                                                    uint32_t* count, VkSurfaceFormat2KHR* out) {
  VKB("vkGetPhysicalDeviceSurfaceFormats2KHR");
  char who[160]; caller_of(__builtin_return_address(0), who, sizeof who);
  if (!g_real_formats2) return VK_ERROR_INITIALIZATION_FAILED;
  if (!count || !info) return g_real_formats2(p, info, count, out);
  uint32_t asked = *count, n = 0;
  VkResult r = g_real_formats2(p, info, &n, NULL);
  VkSurfaceFormat2KHR* v = (r == VK_SUCCESS) ? (VkSurfaceFormat2KHR*)calloc(n ? n : 1, sizeof *v) : NULL;
  if (v) {
    for (uint32_t i = 0; i < n; i++) v[i].sType = VK_STRUCTURE_TYPE_SURFACE_FORMAT_2_KHR;
    r = g_real_formats2(p, info, &n, v);
  }
  if (!v || (r != VK_SUCCESS && r != VK_INCOMPLETE)) {
    free(v);
    VkResult rr = g_real_formats2(p, info, count, out);
    vk_log("vkGetPhysicalDeviceSurfaceFormats2KHR from %s: own query failed (%d), passed through -> %d", who, (int)r, (int)rr);
    return rr;
  }
  VkSurfaceFormatKHR* f = (VkSurfaceFormatKHR*)calloc(n ? n : 1, sizeof *f);
  for (uint32_t i = 0; f && i < n; i++) f[i] = v[i].surfaceFormat;
  if (f) {
    log_formats_once(info->surface, f, (int)n);
    for (int i = 1; i < (int)n; i++) {
      VkSurfaceFormatKHR x = f[i]; int j = i - 1;
      while (j >= 0 && fmt_rank(f[j]) < fmt_rank(x)) { f[j + 1] = f[j]; j--; }
      f[j + 1] = x;
    }
  }
  VkResult res;
  if (!out) { *count = n; res = VK_SUCCESS; }
  else {
    uint32_t c = asked < n ? asked : n;
    for (uint32_t i = 0; i < c; i++) out[i].surfaceFormat = f ? f[i] : v[i].surfaceFormat;
    *count = c; res = c < n ? VK_INCOMPLETE : VK_SUCCESS;
  }
  if (first50(C_FMT2))
    vk_log("vkGetPhysicalDeviceSurfaceFormats2KHR from %s: %s %u -> %u, first %d %s, result %d", who, out ? "array of" : "count query",
           asked, *count, (out && *count) ? (int)out[0].surfaceFormat.format : -1,
           (out && *count) ? fmt_name(out[0].surfaceFormat.format) : "-", (int)res);
  free(f); free(v);
  return res;
}

static void describe(const char* what, const VkSwapchainCreateInfoKHR* ci) {
  char chain[200]; size_t k = 0; chain[0] = 0;
  for (const VkBaseInStructure* b = (const VkBaseInStructure*)ci->pNext; b && k + 16 < sizeof chain; b = b->pNext)
    k += snprintf(chain + k, sizeof chain - k, "%s%d", k ? "," : "", (int)b->sType);
  vk_log("%s: format %d %s, colorspace %d, extent %ux%u, minImages %u, usage 0x%x, flags 0x%x, alpha 0x%x, "
         "transform 0x%x, present %d, sharing %d, layers %u, pNext [%s]",
         what, (int)ci->imageFormat, fmt_name(ci->imageFormat), (int)ci->imageColorSpace, ci->imageExtent.width,
         ci->imageExtent.height, ci->minImageCount, (unsigned)ci->imageUsage, (unsigned)ci->flags,
         (unsigned)ci->compositeAlpha, (unsigned)ci->preTransform, (int)ci->presentMode, (int)ci->imageSharingMode,
         ci->imageArrayLayers, chain);
}

static VKAPI_ATTR VkResult VKAPI_CALL swapchain_hook(VkDevice dev, const VkSwapchainCreateInfoKHR* in,
                                                    const VkAllocationCallbacks* alloc, VkSwapchainKHR* sc) {
  VKB("vkCreateSwapchainKHR");
  if (!g_real_create_swapchain) return VK_ERROR_INITIALIZATION_FAILED;
  if (!in) return g_real_create_swapchain(dev, in, alloc, sc);
  VkSwapchainCreateInfoKHR ci = *in;
  describe("swapchain requested", in);
  VkPhysicalDevice p = phys_of(dev);
  ensure_wsi_queries();

  // Flags: no MUTABLE_FORMAT (and so no format list), no PROTECTED.
  ci.flags &= ~(VkSwapchainCreateFlagsKHR)(VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR | VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR);
  // pNext: drop every VkImageFormatListCreateInfo. The chain lives in the caller's memory; a format list that is
  // not first is unlinked for the duration of the call only (its predecessor's pNext is restored afterwards).
  VkBaseInStructure* unlinked_prev[4]; const void* unlinked_next[4]; int nunlinked = 0;
  while (ci.pNext && ((const VkBaseInStructure*)ci.pNext)->sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO)
    ci.pNext = ((const VkBaseInStructure*)ci.pNext)->pNext;
  for (VkBaseInStructure* b = (VkBaseInStructure*)ci.pNext; b && b->pNext;) {
    const VkBaseInStructure* nx = b->pNext;
    if (nx->sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO && nunlinked < 4) {
      unlinked_prev[nunlinked] = b; unlinked_next[nunlinked] = nx; nunlinked++;
      b->pNext = nx->pNext;
    } else b = (VkBaseInStructure*)b->pNext;
  }

  int have_caps = 0; VkSurfaceCapabilitiesKHR caps; memset(&caps, 0, sizeof caps);
  if (p && g_real_caps && g_real_caps(p, ci.surface, &caps) == VK_SUCCESS) have_caps = 1;
  else vk_log("no surface caps (physical device %s): usage/alpha/extent left as requested", p ? "known" : "unknown");

  // Format: keep the caller's when the surface lists it and it is one of the safe ones; else the best safe one the
  // surface reports.
  if (p) {
    VkSurfaceFormatKHR* v; VkResult r; int n = get_formats(p, ci.surface, &v, &r);
    if (n > 0) {
      log_formats_once(ci.surface, v, n);
      int listed = 0, best = -1;
      for (int i = 0; i < n; i++) {
        if (v[i].format == ci.imageFormat && v[i].colorSpace == ci.imageColorSpace) listed = 1;
        if (fmt_rank(v[i]) && (best < 0 || fmt_rank(v[i]) > fmt_rank(v[best]))) best = i;
      }
      VkSurfaceFormatKHR want = { ci.imageFormat, ci.imageColorSpace };
      if (!(listed && fmt_rank(want)) && best >= 0) {
        vk_log("format %d %s cs%d -> %d %s cs%d. MISMATCH RISK: the caller built its render pass / image views for "
               "format %d; if it does not re-read the format, those no longer match the swapchain images",
               (int)ci.imageFormat, fmt_name(ci.imageFormat), (int)ci.imageColorSpace, (int)v[best].format,
               fmt_name(v[best].format), (int)v[best].colorSpace, (int)in->imageFormat);
        ci.imageFormat = v[best].format; ci.imageColorSpace = v[best].colorSpace;
      } else if (!listed) {
        vk_log("format %d is not listed by the surface and no safe format is listed: left as requested", (int)ci.imageFormat);
      }
    } else {
      vk_log("vkGetPhysicalDeviceSurfaceFormatsKHR failed (%d): format left as requested", (int)r);
    }
    free(v);
  }

  if (have_caps) {
    VkImageUsageFlags u = ci.imageUsage & caps.supportedUsageFlags;
    if (!u) u = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT & caps.supportedUsageFlags;
    if (!u) u = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ci.imageUsage = u;
    VkCompositeAlphaFlagsKHR a = caps.supportedCompositeAlpha;
    if (a & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    else if (a & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) ci.compositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    else if (a && !(a & ci.compositeAlpha)) ci.compositeAlpha = (VkCompositeAlphaFlagBitsKHR)(a & -a);
    uint32_t w = ci.imageExtent.width, h = ci.imageExtent.height;
    if (w < caps.minImageExtent.width) w = caps.minImageExtent.width;
    if (h < caps.minImageExtent.height) h = caps.minImageExtent.height;
    if (caps.maxImageExtent.width && w > caps.maxImageExtent.width) w = caps.maxImageExtent.width;
    if (caps.maxImageExtent.height && h > caps.maxImageExtent.height) h = caps.maxImageExtent.height;
    ci.imageExtent.width = w; ci.imageExtent.height = h;
    if (!(caps.supportedTransforms & ci.preTransform))
      ci.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : caps.currentTransform;
    vk_log("surface caps: current %ux%u, min %ux%u, max %ux%u, images %u..%u, usage 0x%x, alpha 0x%x, transforms 0x%x (current 0x%x)",
           caps.currentExtent.width, caps.currentExtent.height, caps.minImageExtent.width, caps.minImageExtent.height,
           caps.maxImageExtent.width, caps.maxImageExtent.height, caps.minImageCount, caps.maxImageCount,
           (unsigned)caps.supportedUsageFlags, (unsigned)caps.supportedCompositeAlpha,
           (unsigned)caps.supportedTransforms, (unsigned)caps.currentTransform);
  }
  describe("swapchain patched", &ci);
  VkResult r = g_real_create_swapchain(dev, &ci, alloc, sc);
  for (int i = nunlinked - 1; i >= 0; i--) unlinked_prev[i]->pNext = unlinked_next[i];
  vk_log("vkCreateSwapchainKHR -> %d", (int)r);
  if (r == VK_SUCCESS && sc && *sc) {
    sc_record(*sc, ci.imageFormat, in->imageFormat);
    if (in->imageFormat != ci.imageFormat)
      vk_log("swapchain %p: the game believes format %d %s, images are %d %s; views / render passes / framebuffers that "
             "say %d get %d from here on", (void*)*sc, (int)in->imageFormat, fmt_name(in->imageFormat), (int)ci.imageFormat,
             fmt_name(ci.imageFormat), (int)in->imageFormat, (int)ci.imageFormat);
    if (have_caps && ci.preTransform != caps.currentTransform)
      vk_log("NOTE rotation: swapchain preTransform 0x%x, surface currentTransform 0x%x. Valid (the compositor rotates, "
             "costs a GPU pass per frame); not changed: rendering pre-rotated needs the game to rotate its output",
             (unsigned)ci.preTransform, (unsigned)caps.currentTransform);
  }
  return r;
}

// ---- device: features / extensions / formats / memory (run 3 review) ----
static const char* kFeatNames[55] = {
  "robustBufferAccess", "fullDrawIndexUint32", "imageCubeArray", "independentBlend", "geometryShader",
  "tessellationShader", "sampleRateShading", "dualSrcBlend", "logicOp", "multiDrawIndirect", "drawIndirectFirstInstance",
  "depthClamp", "depthBiasClamp", "fillModeNonSolid", "depthBounds", "wideLines", "largePoints", "alphaToOne",
  "multiViewport", "samplerAnisotropy", "textureCompressionETC2", "textureCompressionASTC_LDR", "textureCompressionBC",
  "occlusionQueryPrecise", "pipelineStatisticsQuery", "vertexPipelineStoresAndAtomics", "fragmentStoresAndAtomics",
  "shaderTessellationAndGeometryPointSize", "shaderImageGatherExtended", "shaderStorageImageExtendedFormats",
  "shaderStorageImageMultisample", "shaderStorageImageReadWithoutFormat", "shaderStorageImageWriteWithoutFormat",
  "shaderUniformBufferArrayDynamicIndexing", "shaderSampledImageArrayDynamicIndexing",
  "shaderStorageBufferArrayDynamicIndexing", "shaderStorageImageArrayDynamicIndexing", "shaderClipDistance",
  "shaderCullDistance", "shaderFloat64", "shaderInt64", "shaderInt16", "shaderResourceResidency", "shaderResourceMinLod",
  "sparseBinding", "sparseResidencyBuffer", "sparseResidencyImage2D", "sparseResidencyImage3D", "sparseResidency2Samples",
  "sparseResidency4Samples", "sparseResidency8Samples", "sparseResidency16Samples", "sparseResidencyAliased",
  "variableMultisampleRate", "inheritedQueries" };
_Static_assert(sizeof(VkPhysicalDeviceFeatures) == 55 * sizeof(VkBool32), "VkPhysicalDeviceFeatures layout");

static VkPhysicalDeviceMemoryProperties g_mem; static volatile int g_have_mem;
static volatile VkFormat g_depth_sub;   // replacement for D24_UNORM_S8_UINT when the device cannot attach it (0 = none)
static volatile VkFormat g_x8d24_sub;   // replacement for X8_D24_UNORM_PACK32
static volatile int g_bc_ok = 1;        // textureCompressionBC
static volatile long long g_mem_total;  // bytes allocated through vkAllocateMemory minus freed (approx: frees unknown size)

static void* vkfn(const char* n) { return libvulkan() ? dlsym(libvulkan(), n) : NULL; }

static VkFormatFeatureFlags opt_features(VkPhysicalDevice p, VkFormat f) {
  PFN_vkGetPhysicalDeviceFormatProperties fp = (PFN_vkGetPhysicalDeviceFormatProperties)vkfn("vkGetPhysicalDeviceFormatProperties");
  VkFormatProperties pr; memset(&pr, 0, sizeof pr); if (fp) fp(p, f, &pr); return pr.optimalTilingFeatures;
}

static void device_report(VkPhysicalDevice p) {
  PFN_vkGetPhysicalDeviceProperties gp = (PFN_vkGetPhysicalDeviceProperties)vkfn("vkGetPhysicalDeviceProperties");
  if (gp) { VkPhysicalDeviceProperties pr; memset(&pr, 0, sizeof pr); gp(p, &pr);
    vk_log("device: %s, API %u.%u.%u, driver 0x%x, vendor 0x%x id 0x%x, maxImageDimension2D %u, maxColorAttachments %u, "
           "maxBoundDescriptorSets %u, maxPushConstantsSize %u, maxStorageBufferRange %u, maxMemoryAllocationCount %u",
           pr.deviceName, VK_API_VERSION_MAJOR(pr.apiVersion), VK_API_VERSION_MINOR(pr.apiVersion), VK_API_VERSION_PATCH(pr.apiVersion),
           pr.driverVersion, pr.vendorID, pr.deviceID, pr.limits.maxImageDimension2D, pr.limits.maxColorAttachments,
           pr.limits.maxBoundDescriptorSets, pr.limits.maxPushConstantsSize, pr.limits.maxStorageBufferRange,
           pr.limits.maxMemoryAllocationCount); }
  // Formats the renderer depends on (optimal tiling feature bits; 0x200 = depth/stencil attachment, 0x1 = sampled,
  // 0x1000 = linear filter, 0x80 = color attachment, 0x2 = storage).
  static const VkFormat kF[] = { VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_X8_D24_UNORM_PACK32, VK_FORMAT_D32_SFLOAT,
    VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D16_UNORM, VK_FORMAT_D16_UNORM_S8_UINT, VK_FORMAT_BC1_RGBA_UNORM_BLOCK,
    VK_FORMAT_BC2_UNORM_BLOCK, VK_FORMAT_BC3_UNORM_BLOCK, VK_FORMAT_BC4_UNORM_BLOCK, VK_FORMAT_BC5_UNORM_BLOCK,
    VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_A2B10G10R10_UNORM_PACK32,
    VK_FORMAT_B4G4R4A4_UNORM_PACK16, VK_FORMAT_A1R5G5B5_UNORM_PACK16, VK_FORMAT_R16_UNORM, VK_FORMAT_R16G16B16A16_UNORM };
  static const char* kFN[] = { "D24S8", "X8D24", "D32", "D32S8", "D16", "D16S8", "BC1", "BC2", "BC3", "BC4", "BC5",
    "RGBA16UI", "RGBA16F", "A2B10G10R10", "B4G4R4A4", "A1R5G5B5", "R16_UNORM", "RGBA16_UNORM" };
  char b[700]; size_t k = 0; b[0] = 0;
  for (unsigned i = 0; i < sizeof kF / sizeof kF[0] && k + 30 < sizeof b; i++)
    k += snprintf(b + k, sizeof b - k, "%s%s 0x%x", i ? ", " : "", kFN[i], (unsigned)opt_features(p, kF[i]));
  vk_log("formats (optimal tiling features): %s", b);
  const VkFormatFeatureFlags DS = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
  if (!(opt_features(p, VK_FORMAT_D24_UNORM_S8_UINT) & DS)) {
    VkFormat sub = (opt_features(p, VK_FORMAT_D32_SFLOAT_S8_UINT) & DS) ? VK_FORMAT_D32_SFLOAT_S8_UINT
                 : (opt_features(p, VK_FORMAT_D16_UNORM_S8_UINT) & DS) ? VK_FORMAT_D16_UNORM_S8_UINT : VK_FORMAT_UNDEFINED;
    g_depth_sub = sub;
    vk_log("FIX depth: D24_UNORM_S8_UINT cannot be a depth attachment here; every D24S8 image / view / render pass "
           "attachment becomes %s", sub == VK_FORMAT_D32_SFLOAT_S8_UINT ? "D32_SFLOAT_S8_UINT" : sub ? "D16_UNORM_S8_UINT" : "NOTHING (no fallback with stencil!)");
  }
  if (!(opt_features(p, VK_FORMAT_X8_D24_UNORM_PACK32) & DS) && (opt_features(p, VK_FORMAT_D32_SFLOAT) & DS)) {
    g_x8d24_sub = VK_FORMAT_D32_SFLOAT;
    vk_log("FIX depth: X8_D24_UNORM_PACK32 cannot be a depth attachment here; it becomes D32_SFLOAT");
  }
  PFN_vkGetPhysicalDeviceMemoryProperties gm = (PFN_vkGetPhysicalDeviceMemoryProperties)vkfn("vkGetPhysicalDeviceMemoryProperties");
  if (gm) {
    gm(p, &g_mem); g_have_mem = 1;
    k = 0; b[0] = 0;
    for (uint32_t i = 0; i < g_mem.memoryHeapCount && k + 40 < sizeof b; i++)
      k += snprintf(b + k, sizeof b - k, "%sheap%u %lld MB flags 0x%x", i ? ", " : "", i, (long long)(g_mem.memoryHeaps[i].size >> 20), (unsigned)g_mem.memoryHeaps[i].flags);
    for (uint32_t i = 0; i < g_mem.memoryTypeCount && k + 30 < sizeof b; i++)
      k += snprintf(b + k, sizeof b - k, "; type%u heap%u 0x%x", i, g_mem.memoryTypes[i].heapIndex, (unsigned)g_mem.memoryTypes[i].propertyFlags);
    vk_log("memory: %s", b);
  }
}

// Requested features vs the device's; requested-but-missing ones are switched off for the call (vkCreateDevice would
// fail with VK_ERROR_FEATURE_NOT_PRESENT otherwise, and the game's code already checks the device's features before
// using geometry shaders / non-solid fill / depth clamp). Restored in the caller's struct afterwards.
static int strip_features(VkPhysicalDevice p, VkPhysicalDeviceFeatures* req, VkBool32 saved[55], const char* where) {
  PFN_vkGetPhysicalDeviceFeatures gf = (PFN_vkGetPhysicalDeviceFeatures)vkfn("vkGetPhysicalDeviceFeatures");
  if (!gf || !req) return 0;
  VkPhysicalDeviceFeatures have; memset(&have, 0, sizeof have); gf(p, &have);
  VkBool32* r = (VkBool32*)req; const VkBool32* h = (const VkBool32*)&have;
  memcpy(saved, r, sizeof(VkBool32) * 55);
  char on[1200], miss[600], absent[1400]; size_t a = 0, m = 0, x = 0; on[0] = miss[0] = absent[0] = 0; int stripped = 0;
  for (int i = 0; i < 55; i++) {
    if (r[i] && h[i] && a + 40 < sizeof on) a += snprintf(on + a, sizeof on - a, "%s%s", a ? "," : "", kFeatNames[i]);
    if (r[i] && !h[i]) { if (m + 40 < sizeof miss) m += snprintf(miss + m, sizeof miss - m, "%s%s", m ? "," : "", kFeatNames[i]); r[i] = VK_FALSE; stripped++; }
    if (!h[i] && x + 40 < sizeof absent) x += snprintf(absent + x, sizeof absent - x, "%s%s", x ? "," : "", kFeatNames[i]);
  }
  g_bc_ok = have.textureCompressionBC;
  vk_log("features requested (%s) and available: %s", where, on[0] ? on : "(none)");
  vk_log("features the device lacks: %s", absent[0] ? absent : "(none)");
  if (stripped) vk_log("FIX features: requested but not available, switched off for vkCreateDevice: %s", miss);
  if (!have.textureCompressionBC)
    vk_log("WARN BC: textureCompressionBC is not available. The native renderer (sa2_native_draws) maps DXT1/3/5, DXN, "
           "DXT5A and CTX1 (as BC1 RGB) straight to BC1-BC5 images without a support check. %s",
           g_hook_mode >= MODE_FULL ? "Guard fallback ON: those images are created uncompressed (RGBA8 / R8 / RG8) and their uploads decoded on the CPU (\"FIX BC\" / \"BC:\" lines)"
                                    : "Guard fallback OFF in this mode");
  return stripped;
}

static void log_limits(VkPhysicalDevice p);  // mk9guard_vk4.h
static PFN_vkEnumerateDeviceExtensionProperties g_enum_ext;
static VKAPI_ATTR VkResult VKAPI_CALL create_device_hook(VkPhysicalDevice p, const VkDeviceCreateInfo* in,
                                                        const VkAllocationCallbacks* a, VkDevice* d) {
  if (!g_real_create_device) return VK_ERROR_INITIALIZATION_FAILED;
  VKB("vkCreateDevice");
  if (!in) return g_real_create_device(p, in, a, d);
  if (g_hook_mode < MODE_FULL) {
    // Minimal: only remember device -> physical device (the swapchain fix needs it); nothing else is read or changed.
    VkResult r = g_real_create_device(p, in, a, d);
    vk_log("vkCreateDevice -> %d (Minimal mode: not inspected)", (int)r);
    if (r == VK_SUCCESS && d && *d) {
      pthread_mutex_lock(&g_vk_mu);
      int slot = -1;
      for (int i = 0; i < MAX_DEV; i++) if (g_devs[i].dev == *d || (!g_devs[i].dev && slot < 0)) { slot = i; if (g_devs[i].dev == *d) break; }
      if (slot < 0) slot = 0;
      g_devs[slot].dev = *d; g_devs[slot].phys = p;
      pthread_mutex_unlock(&g_vk_mu);
    }
    return r;
  }
  device_report(p);
  log_limits(p);
  VkDeviceCreateInfo ci = *in;
  // Features: pEnabledFeatures or a VkPhysicalDeviceFeatures2 in pNext.
  VkBool32 saved[55]; VkPhysicalDeviceFeatures* req = NULL; const char* where = "pEnabledFeatures";
  if (ci.pEnabledFeatures) req = (VkPhysicalDeviceFeatures*)ci.pEnabledFeatures;
  else for (VkBaseOutStructure* b = (VkBaseOutStructure*)ci.pNext; b; b = b->pNext)
    if (b->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) { req = &((VkPhysicalDeviceFeatures2*)b)->features; where = "VkPhysicalDeviceFeatures2"; break; }
  if (req) strip_features(p, req, saved, where); else vk_log("features requested: none");
  // Extensions: log; drop the ones the device does not have (the call would fail with EXTENSION_NOT_PRESENT).
  if (!g_enum_ext) g_enum_ext = (PFN_vkEnumerateDeviceExtensionProperties)vkfn("vkEnumerateDeviceExtensionProperties");
  uint32_t ne = 0; VkExtensionProperties* ext = NULL;
  if (g_enum_ext && g_enum_ext(p, NULL, &ne, NULL) == VK_SUCCESS && ne) {
    ext = (VkExtensionProperties*)calloc(ne, sizeof *ext);
    if (ext && g_enum_ext(p, NULL, &ne, ext) != VK_SUCCESS && ext) { free(ext); ext = NULL; ne = 0; }
  }
  const char** names = ci.enabledExtensionCount ? (const char**)calloc(ci.enabledExtensionCount, sizeof *names) : NULL;
  uint32_t kept = 0; char lb[1500], db[400]; size_t lk = 0, dk = 0; lb[0] = db[0] = 0;
  for (uint32_t i = 0; i < ci.enabledExtensionCount; i++) {
    const char* e = ci.ppEnabledExtensionNames[i]; int ok = !ext;
    for (uint32_t j = 0; ext && j < ne && !ok; j++) if (!strcmp(ext[j].extensionName, e)) ok = 1;
    if (ok) { if (names) names[kept++] = e; if (lk + 70 < sizeof lb) lk += snprintf(lb + lk, sizeof lb - lk, "%s%s", lk ? "," : "", e); }
    else if (dk + 70 < sizeof db) dk += snprintf(db + dk, sizeof db - dk, "%s%s", dk ? "," : "", e);
  }
  vk_log("extensions requested and available: %s", lb[0] ? lb : "(none)");
  if (names && db[0]) { vk_log("FIX extensions: not available, dropped from vkCreateDevice: %s", db); ci.ppEnabledExtensionNames = names; ci.enabledExtensionCount = kept; }
  {
    static const char* kWatch[] = { "VK_KHR_swapchain", "VK_KHR_dynamic_rendering", "VK_EXT_fragment_shader_interlock",
      "VK_KHR_shader_float16_int8", "VK_EXT_shader_stencil_export", "VK_KHR_imageless_framebuffer", "VK_KHR_maintenance4",
      "VK_EXT_descriptor_indexing", "VK_KHR_timeline_semaphore", "VK_KHR_synchronization2", "VK_EXT_custom_border_color",
      "VK_KHR_portability_subset", "VK_EXT_extended_dynamic_state" };
    char wb[700]; size_t wk = 0; wb[0] = 0;
    for (unsigned i = 0; i < sizeof kWatch / sizeof kWatch[0]; i++) {
      int have = 0; for (uint32_t j = 0; ext && j < ne; j++) if (!strcmp(ext[j].extensionName, kWatch[i])) have = 1;
      wk += snprintf(wb + wk, sizeof wb - wk > 0 ? sizeof wb - wk : 0, "%s%s=%d", i ? " " : "", kWatch[i] + 3, have);
      if (wk >= sizeof wb) wk = sizeof wb - 1;
    }
    vk_log("device extensions (%u total) of interest: %s", ne, wb);
  }
  VkResult r = g_real_create_device(p, &ci, a, d);
  if (req) memcpy(req, saved, sizeof saved);
  free(names); free(ext);
  vk_log("vkCreateDevice -> %d", (int)r);
  if (r == VK_SUCCESS && d && *d) {
    pthread_mutex_lock(&g_vk_mu);
    int slot = -1;
    for (int i = 0; i < MAX_DEV; i++) if (g_devs[i].dev == *d || (!g_devs[i].dev && slot < 0)) { slot = i; if (g_devs[i].dev == *d) break; }
    if (slot < 0) slot = 0;
    g_devs[slot].dev = *d; g_devs[slot].phys = p;
    pthread_mutex_unlock(&g_vk_mu);
    vk_log("device %p created on physical device %p", (void*)*d, (void*)p);
  }
  return r;
}

static int frame_log(int c, VkResult r);
#include "mk9guard_vk4.h"

static VkFormat depth_fix(VkFormat f) {
  if (f == VK_FORMAT_D24_UNORM_S8_UINT && g_depth_sub) return g_depth_sub;
  if (f == VK_FORMAT_X8_D24_UNORM_PACK32 && g_x8d24_sub) return g_x8d24_sub;
  return f;
}
static int is_bc(VkFormat f) { return f >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && f <= VK_FORMAT_BC7_SRGB_BLOCK; }

// ---- vkGetSwapchainImagesKHR ----
static PFN_vkGetSwapchainImagesKHR g_real_sc_images;
static VKAPI_ATTR VkResult VKAPI_CALL sc_images_hook(VkDevice dev, VkSwapchainKHR sc, uint32_t* count, VkImage* imgs) {
  VKB("vkGetSwapchainImagesKHR");
  VkResult r = g_real_sc_images(dev, sc, count, imgs);
  if (imgs && count && (r == VK_SUCCESS || r == VK_INCOMPLETE)) {
    VkFormat f = sc_format(sc), asked = VK_FORMAT_UNDEFINED;
    pthread_mutex_lock(&g_vk_mu);
    for (int i = 0; i < MAX_SC; i++) if (g_sc[i].sc == sc) asked = g_sc[i].asked;
    pthread_mutex_unlock(&g_vk_mu);
    for (uint32_t i = 0; i < *count; i++) img_record(imgs[i], f, asked, 1);
    vk_log("vkGetSwapchainImagesKHR(%p) -> %d, %u images, format %d %s (game asked %d)", (void*)sc, (int)r, *count, (int)f, fmt_name(f), (int)asked);
  } else if (first50(C_SCI)) vk_log("vkGetSwapchainImagesKHR(%p) %s -> %d, count %u", (void*)sc, imgs ? "array" : "count", (int)r, count ? *count : 0);
  return r;
}

// ---- vkCreateImage / vkDestroyImage ----
static PFN_vkCreateImage g_real_create_image;
static PFN_vkDestroyImage g_real_destroy_image;
static VKAPI_ATTR VkResult VKAPI_CALL create_image_hook(VkDevice dev, const VkImageCreateInfo* in, const VkAllocationCallbacks* a, VkImage* img) {
  VKB("vkCreateImage");
  if (!in) return g_real_create_image(dev, in, a, img);
  VkImageCreateInfo ci = *in; VkFormat fixed = depth_fix(in->format); int kind = 0; const char* note = "";
  if (fixed != in->format) { ci.format = fixed; kind = 2; note = " (depth fallback)"; if (once(10)) vk_log("FIX image: depth format %d -> %d (first of these)", (int)in->format, (int)fixed); }
  // BGRA8 render target on a surface without BGRA: the swapchain's RGBA8 (all modes but Off).
  if (!kind && (in->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) && bgra_alias(in->format) != in->format) {
    ci.format = bgra_alias(in->format); kind = 3; note = " (BGRA8 render target -> RGBA8)";
    if (once(11)) vk_log("FIX vkCreateImage: render target format %d %s -> %d %s, like the swapchain (the surface has no BGRA8; first of these)",
                         (int)in->format, fmt_name(in->format), (int)ci.format, fmt_name(ci.format));
  }
  if (!kind && (in->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) && (in->format == VK_FORMAT_B8G8R8A8_UNORM || in->format == VK_FORMAT_B8G8R8A8_SRGB) && !g_sc_fmt && once(12))
    vk_log("WARN vkCreateImage: BGRA8 render target created before any swapchain: not aliased (its render passes may be later; logged once)");
  // BC on a device that cannot sample it (Full only): uncompressed image, decoded at upload.
  BcMap bm = { VK_FORMAT_UNDEFINED, BCK_NONE }; int bc = 0;
  if (g_hook_mode >= MODE_FULL && is_bc(in->format)) {
    VkPhysicalDevice p = phys_of(dev);
    if (!bc_supported(p, in->format)) {
      bm = bc_map(in->format);
      int has_list = 0;
      for (const VkBaseInStructure* b = (const VkBaseInStructure*)in->pNext; b; b = b->pNext) if (b->sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO) has_list = 1;
      if (!bm.sub || has_list || in->imageType == VK_IMAGE_TYPE_3D) {
        if (once(100 + (int)(in->format - VK_FORMAT_BC1_RGB_UNORM_BLOCK)))
          vk_log("WARN BC image: format %d, %ux%u, %u mips, usage 0x%x: device cannot sample it and the guard has no fallback for it (%s); calling the driver unchanged",
                 (int)in->format, in->extent.width, in->extent.height, in->mipLevels, (unsigned)in->usage,
                 !bm.sub ? "format not handled" : has_list ? "format list in pNext" : "3D BC image");
      } else {
        bc = 1; kind = 4; ci.format = bm.sub;
        ci.flags &= ~(VkImageCreateFlags)(VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT);
        note = " (BC -> uncompressed)";
      }
    }
  }
  VkResult r = g_real_create_image(dev, &ci, a, img);
  if (r == VK_SUCCESS && img && *img) {
    if (kind == 2 || kind == 3) img_record(*img, ci.format, in->format, kind); else img_forget(*img);
    if (bc) {
      BcImage* rec = (BcImage*)malloc(sizeof *rec);
      if (rec) {
        rec->orig = in->format; rec->sub = bm.sub; rec->kind = bm.kind; rec->dev = dev; rec->w = in->extent.width; rec->h = in->extent.height;
        rec->d = in->extent.depth; rec->mips = in->mipLevels; rec->layers = in->arrayLayers;
        pthread_mutex_lock(&g_bc_mu); free(hm_get(&g_bcimg, HK(*img))); hm_put(&g_bcimg, HK(*img), rec); g_bc_any = 1; pthread_mutex_unlock(&g_bc_mu);
      }
      int k = __sync_fetch_and_add(&g_bc_images, 1);
      if (k < 20 || (k & 255) == 0)
        vk_log("FIX BC image #%d: format %d -> %d %s, %ux%u, %u mips, %u layers, usage 0x%x (decoded on the CPU at upload)", k, (int)in->format, (int)bm.sub,
               fmt_name(bm.sub), in->extent.width, in->extent.height, in->mipLevels, in->arrayLayers, (unsigned)in->usage);
    }
  }
  if (first50(C_IMG) || r != VK_SUCCESS)
    vk_log("vkCreateImage %ux%ux%u format %d%s usage 0x%x samples %u mips %u -> %d", in->extent.width, in->extent.height,
           in->extent.depth, (int)ci.format, note, (unsigned)in->usage, (unsigned)in->samples, in->mipLevels, (int)r);
  return r;
}
static VKAPI_ATTR void VKAPI_CALL destroy_image_hook(VkDevice dev, VkImage img, const VkAllocationCallbacks* a) {
  VKB("vkDestroyImage");
  img_forget(img);
  if (g_bc_any) { pthread_mutex_lock(&g_bc_mu); free(hm_del(&g_bcimg, HK(img))); pthread_mutex_unlock(&g_bc_mu); }
  g_real_destroy_image(dev, img, a);
}

// ---- vkCreateImageView ----
static PFN_vkCreateImageView g_real_create_view;
static VKAPI_ATTR VkResult VKAPI_CALL create_view_hook(VkDevice dev, const VkImageViewCreateInfo* in, const VkAllocationCallbacks* a, VkImageView* v) {
  VKB("vkCreateImageView");
  if (!in) return g_real_create_view(dev, in, a, v);
  VkImageViewCreateInfo ci = *in; VkFormat kf = 0, asked = 0; int kind = img_lookup(in->image, &kf, &asked);
  const char* why = NULL; int key = 22;
  if (kind == 1 && kf && (in->format == VK_FORMAT_UNDEFINED || (in->format == asked && asked != kf))) { ci.format = kf; why = "swapchain image"; key = 20; }
  else if (kind == 1 && bgra_alias(in->format) != in->format) { ci.format = bgra_alias(in->format); why = "BGRA8 view of an RGBA8 swapchain image"; key = 24; }
  else if (kind == 2 && (in->format == asked || in->format == VK_FORMAT_UNDEFINED)) { ci.format = kf; why = "re-formatted depth image"; key = 21; }
  else if (kind == 3 && (in->format == asked || in->format == VK_FORMAT_UNDEFINED || bgra_alias(in->format) != in->format)) { ci.format = in->format == asked || !in->format ? kf : bgra_alias(in->format); why = "BGRA8 render target made RGBA8"; key = 25; }
  else if (depth_fix(in->format) != in->format) { ci.format = depth_fix(in->format); why = "depth fallback"; }
  if (!why && g_bc_any && is_bc(in->format)) {
    pthread_mutex_lock(&g_bc_mu); BcImage* bi = (BcImage*)hm_get(&g_bcimg, HK(in->image)); VkFormat sub = bi ? bi->sub : 0; pthread_mutex_unlock(&g_bc_mu);
    if (bi) { BcMap m = bc_map(in->format); ci.format = m.sub ? m.sub : sub; why = "view of a BC image decoded on the CPU"; key = 26;
      if (m.sub && m.sub != sub && once(27)) vk_log("WARN vkCreateImageView: BC view format %d on an image created as %d: view %d vs image %d (logged once)", (int)in->format, (int)sub, (int)m.sub, (int)sub); }
  }
  if (why && once(key))
    vk_log("FIX vkCreateImageView: format %d -> %d %s (%s; logged once)", (int)in->format, (int)ci.format, fmt_name(ci.format), why);
  if (!why && in->format == VK_FORMAT_UNDEFINED && once(23))
    vk_log("WARN vkCreateImageView: format 0 on image %p that is not a swapchain image (left as is; logged once)", (void*)in->image);
  VkResult r = g_real_create_view(dev, &ci, a, v);
  if (first50(C_IV) || r != VK_SUCCESS)
    vk_log("vkCreateImageView image %p%s type %d format %d aspect 0x%x -> %d", (void*)in->image, kind == 1 ? " (swapchain)" : "",
           (int)in->viewType, (int)ci.format, (unsigned)in->subresourceRange.aspectMask, (int)r);
  return r;
}

// ---- render passes ----
static int is_depth_ref(uint32_t att, const VkSubpassDescription* sp, uint32_t n) {
  for (uint32_t i = 0; i < n; i++) if (sp[i].pDepthStencilAttachment && sp[i].pDepthStencilAttachment->attachment == att) return 1;
  return 0;
}
static int is_depth_ref2(uint32_t att, const VkSubpassDescription2* sp, uint32_t n) {
  for (uint32_t i = 0; i < n; i++) if (sp[i].pDepthStencilAttachment && sp[i].pDepthStencilAttachment->attachment == att) return 1;
  return 0;
}
// New format for one attachment, or the same one. present = finalLayout is PRESENT_SRC.
static VkFormat att_fix(VkFormat f, int depth, int present, const char** why) {
  VkFormat sc = g_sc_fmt; *why = NULL;
  if (f == VK_FORMAT_UNDEFINED && !depth && sc) { *why = "color attachment format 0"; return sc; }
  if (depth) { VkFormat d = depth_fix(f); if (d != f) { *why = "depth fallback"; return d; } }
  if (!depth && bgra_alias(f) != f) { *why = "BGRA8 color attachment on an RGBA8-only surface (swapchain is RGBA8)"; return bgra_alias(f); }
  if (present && sc && f != sc) {
    VkFormat asked = VK_FORMAT_UNDEFINED;
    pthread_mutex_lock(&g_vk_mu); for (int i = 0; i < MAX_SC; i++) if (g_sc[i].fmt == sc && g_sc[i].sc) asked = g_sc[i].asked; pthread_mutex_unlock(&g_vk_mu);
    if (f == asked) { *why = "presented attachment in the game's swapchain format"; return sc; }
  }
  return f;
}
static PFN_vkCreateRenderPass g_real_rp;
static VKAPI_ATTR VkResult VKAPI_CALL rp_hook(VkDevice dev, const VkRenderPassCreateInfo* in, const VkAllocationCallbacks* a, VkRenderPass* rp) {
  VKB("vkCreateRenderPass");
  if (!in || !in->attachmentCount) { VkResult r = g_real_rp(dev, in, a, rp); if (first50(C_RP)) vk_log("vkCreateRenderPass (no attachments) -> %d", (int)r); return r; }
  VkRenderPassCreateInfo ci = *in;
  VkAttachmentDescription* at = (VkAttachmentDescription*)malloc(in->attachmentCount * sizeof *at);
  if (!at) return g_real_rp(dev, in, a, rp);
  memcpy(at, in->pAttachments, in->attachmentCount * sizeof *at);
  char fb[160]; size_t fk = 0; fb[0] = 0;
  for (uint32_t i = 0; i < in->attachmentCount; i++) {
    const char* why; VkFormat nf = att_fix(at[i].format, is_depth_ref(i, in->pSubpasses, in->subpassCount), at[i].finalLayout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, &why);
    if (why && once(30 + (why[0] == 'c' ? 0 : why[0] == 'd' ? 1 : why[0] == 'B' ? 4 : 2)))
      vk_log("FIX vkCreateRenderPass: attachment %u format %d -> %d %s (%s; logged once)", i, (int)at[i].format, (int)nf, fmt_name(nf), why);
    if (!why && at[i].format == VK_FORMAT_UNDEFINED && once(33)) vk_log("WARN vkCreateRenderPass: depth attachment %u has format 0 (left; logged once)", i);
    at[i].format = nf;
    fk += snprintf(fb + fk, sizeof fb - fk > 0 ? sizeof fb - fk : 0, "%s%d", i ? "," : "", (int)nf); if (fk >= sizeof fb) fk = sizeof fb - 1;
  }
  ci.pAttachments = at;
  VkResult r = g_real_rp(dev, &ci, a, rp);
  if (first50(C_RP) || r != VK_SUCCESS) vk_log("vkCreateRenderPass %u attachments [%s], %u subpasses -> %d", in->attachmentCount, fb, in->subpassCount, (int)r);
  free(at);
  return r;
}
static PFN_vkCreateRenderPass2 g_real_rp2;
static VKAPI_ATTR VkResult VKAPI_CALL rp2_hook(VkDevice dev, const VkRenderPassCreateInfo2* in, const VkAllocationCallbacks* a, VkRenderPass* rp) {
  VKB("vkCreateRenderPass2");
  if (!in || !in->attachmentCount) { VkResult r = g_real_rp2(dev, in, a, rp); if (first50(C_RP2)) vk_log("vkCreateRenderPass2 (no attachments) -> %d", (int)r); return r; }
  VkRenderPassCreateInfo2 ci = *in;
  VkAttachmentDescription2* at = (VkAttachmentDescription2*)malloc(in->attachmentCount * sizeof *at);
  if (!at) return g_real_rp2(dev, in, a, rp);
  memcpy(at, in->pAttachments, in->attachmentCount * sizeof *at);
  char fb[160]; size_t fk = 0; fb[0] = 0;
  for (uint32_t i = 0; i < in->attachmentCount; i++) {
    const char* why; VkFormat nf = att_fix(at[i].format, is_depth_ref2(i, in->pSubpasses, in->subpassCount), at[i].finalLayout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, &why);
    if (why && once(40 + (why[0] == 'c' ? 0 : why[0] == 'd' ? 1 : why[0] == 'B' ? 4 : 2)))
      vk_log("FIX vkCreateRenderPass2: attachment %u format %d -> %d %s (%s; logged once)", i, (int)at[i].format, (int)nf, fmt_name(nf), why);
    if (!why && at[i].format == VK_FORMAT_UNDEFINED && once(43)) vk_log("WARN vkCreateRenderPass2: depth attachment %u has format 0 (left; logged once)", i);
    at[i].format = nf;
    fk += snprintf(fb + fk, sizeof fb - fk > 0 ? sizeof fb - fk : 0, "%s%d", i ? "," : "", (int)nf); if (fk >= sizeof fb) fk = sizeof fb - 1;
  }
  ci.pAttachments = at;
  VkResult r = g_real_rp2(dev, &ci, a, rp);
  if (first50(C_RP2) || r != VK_SUCCESS) vk_log("vkCreateRenderPass2 %u attachments [%s], %u subpasses -> %d", in->attachmentCount, fb, in->subpassCount, (int)r);
  free(at);
  return r;
}

// ---- vkCreateFramebuffer ----
static PFN_vkCreateFramebuffer g_real_fb;
static VKAPI_ATTR VkResult VKAPI_CALL fb_hook(VkDevice dev, const VkFramebufferCreateInfo* in, const VkAllocationCallbacks* a, VkFramebuffer* fb) {
  VKB("vkCreateFramebuffer");
  if (!in) return g_real_fb(dev, in, a, fb);
  // Imageless framebuffers carry formats: a 0 there for a color attachment gets the swapchain format.
  VkFramebufferAttachmentImageInfo* saved = NULL; VkFramebufferAttachmentsCreateInfo* fai = NULL;
  VkFormat* fixed = NULL; const VkFormat** orig = NULL;
  for (const VkBaseInStructure* b = (const VkBaseInStructure*)in->pNext; b; b = b->pNext)
    if (b->sType == VK_STRUCTURE_TYPE_FRAMEBUFFER_ATTACHMENTS_CREATE_INFO) fai = (VkFramebufferAttachmentsCreateInfo*)b;
  if (fai && fai->attachmentImageInfoCount && g_sc_fmt) {
    orig = (const VkFormat**)calloc(fai->attachmentImageInfoCount, sizeof *orig);
    fixed = (VkFormat*)calloc(fai->attachmentImageInfoCount, sizeof *fixed);
    saved = (VkFramebufferAttachmentImageInfo*)fai->pAttachmentImageInfos;
    for (uint32_t i = 0; orig && fixed && i < fai->attachmentImageInfoCount; i++) {
      VkFramebufferAttachmentImageInfo* ii = &saved[i]; orig[i] = ii->pViewFormats;
      if (ii->viewFormatCount == 1 && ii->pViewFormats && ii->pViewFormats[0] == VK_FORMAT_UNDEFINED && (ii->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) {
        fixed[i] = g_sc_fmt; ii->pViewFormats = &fixed[i];
        if (once(50)) vk_log("FIX vkCreateFramebuffer (imageless): attachment %u view format 0 -> %d (logged once)", i, (int)g_sc_fmt);
      } else if (ii->viewFormatCount == 1 && ii->pViewFormats && (ii->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) && bgra_alias(ii->pViewFormats[0]) != ii->pViewFormats[0]) {
        fixed[i] = bgra_alias(ii->pViewFormats[0]); ii->pViewFormats = &fixed[i];
        if (once(51)) vk_log("FIX vkCreateFramebuffer (imageless): attachment %u view format BGRA8 -> %d (logged once)", i, (int)fixed[i]);
      }
    }
  }
  VkResult r = g_real_fb(dev, in, a, fb);
  for (uint32_t i = 0; fai && orig && i < fai->attachmentImageInfoCount; i++) saved[i].pViewFormats = orig[i];
  free(orig); free(fixed);
  if (first50(C_FB) || r != VK_SUCCESS) vk_log("vkCreateFramebuffer %ux%ux%u, %u attachments%s -> %d", in->width, in->height, in->layers,
                                         in->attachmentCount, fai ? " (imageless)" : "", (int)r);
  return r;
}

// ---- memory ----
static PFN_vkAllocateMemory g_real_alloc;
static VKAPI_ATTR VkResult VKAPI_CALL alloc_hook(VkDevice dev, const VkMemoryAllocateInfo* in, const VkAllocationCallbacks* a, VkDeviceMemory* m) {
  VKB("vkAllocateMemory");
  VkResult r = g_real_alloc(dev, in, a, m);
  if (!in) return r;
  if (r == VK_SUCCESS && m && *m) mem_record(dev, *m, in->allocationSize, in->memoryTypeIndex);
  if (r == VK_SUCCESS) __sync_fetch_and_add(&g_mem_total, (long long)in->allocationSize);
  int bad = g_have_mem && in->memoryTypeIndex >= g_mem.memoryTypeCount;
  long long heap = (g_have_mem && !bad) ? (long long)g_mem.memoryHeaps[g_mem.memoryTypes[in->memoryTypeIndex].heapIndex].size : -1;
  static volatile int fails;
  if (first50(C_MEM) || bad || (r != VK_SUCCESS && __sync_fetch_and_add(&fails, 1) < 50))
    vk_log("vkAllocateMemory %lld KB type %u%s (flags 0x%x, heap %lld MB) -> %d; allocated so far %lld MB", (long long)(in->allocationSize >> 10),
           in->memoryTypeIndex, bad ? " INVALID TYPE INDEX" : "", (g_have_mem && !bad) ? (unsigned)g_mem.memoryTypes[in->memoryTypeIndex].propertyFlags : 0u,
           heap >= 0 ? heap >> 20 : -1, (int)r, g_mem_total >> 20);
  return r;
}

// ---- pipeline cache ----
// A cache blob from another driver / GPU (or a truncated file) is supposed to be ignored, but Mali drivers have
// crashed on bad blobs. The header is checked against this device; a mismatch, or a failure with data, is retried
// with an empty cache.
static PFN_vkCreatePipelineCache g_real_pc;
static VKAPI_ATTR VkResult VKAPI_CALL pc_hook(VkDevice dev, const VkPipelineCacheCreateInfo* in, const VkAllocationCallbacks* a, VkPipelineCache* pc) {
  VKB("vkCreatePipelineCache");
  if (!in) return g_real_pc(dev, in, a, pc);
  VkPipelineCacheCreateInfo ci = *in; const char* drop = NULL;
  if (in->initialDataSize && in->pInitialData) {
    const uint8_t* h = (const uint8_t*)in->pInitialData; uint32_t hs = 0, ver = 0, ven = 0, did = 0;
    if (in->initialDataSize < 32) drop = "shorter than a header";
    else {
      memcpy(&hs, h, 4); memcpy(&ver, h + 4, 4); memcpy(&ven, h + 8, 4); memcpy(&did, h + 12, 4);
      PFN_vkGetPhysicalDeviceProperties gp = (PFN_vkGetPhysicalDeviceProperties)vkfn("vkGetPhysicalDeviceProperties");
      VkPhysicalDevice p = phys_of(dev);
      if (hs < 32 || hs > in->initialDataSize || ver != VK_PIPELINE_CACHE_HEADER_VERSION_ONE) drop = "bad header";
      else if (gp && p) { VkPhysicalDeviceProperties pr; memset(&pr, 0, sizeof pr); gp(p, &pr);
        if (ven != pr.vendorID || did != pr.deviceID) drop = "made on another GPU";
        else if (memcmp(h + 16, pr.pipelineCacheUUID, VK_UUID_SIZE)) drop = "made by another driver version"; }
    }
    if (drop) { ci.initialDataSize = 0; ci.pInitialData = NULL; }
  }
  VkResult r = g_real_pc(dev, &ci, a, pc);
  if (r != VK_SUCCESS && ci.initialDataSize) {
    vk_log("FIX vkCreatePipelineCache with %zu bytes -> %d: retrying empty", ci.initialDataSize, (int)r);
    ci.initialDataSize = 0; ci.pInitialData = NULL; r = g_real_pc(dev, &ci, a, pc);
  }
  if (first50(C_PC) || r != VK_SUCCESS || drop)
    vk_log("vkCreatePipelineCache initial data %zu bytes%s%s -> %d", in->initialDataSize, drop ? ", DROPPED: " : "", drop ? drop : "", (int)r);
  return r;
}

// ---- pipelines / frames (results only: how far rendering gets) ----
static PFN_vkCreateGraphicsPipelines g_real_gp;
static VKAPI_ATTR VkResult VKAPI_CALL gp_hook(VkDevice dev, VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo* in,
                                              const VkAllocationCallbacks* a, VkPipeline* out) {
  VKB("vkCreateGraphicsPipelines");
  // Dynamic rendering formats: 0 -> swapchain format, BGRA8 -> RGBA8 (same rule as the render passes). The game's
  // VkPipelineRenderingCreateInfo is pointed at a patched copy of its format array for the call, then restored.
  enum { MAXP = 64 };
  VkPipelineRenderingCreateInfo* pr_list[MAXP]; const VkFormat* orig[MAXP]; VkFormat* fixed[MAXP]; int np = 0;
  for (uint32_t i = 0; in && i < n; i++)
    for (const VkBaseInStructure* b = (const VkBaseInStructure*)in[i].pNext; b; b = b->pNext)
      if (b->sType == VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO) {
        VkPipelineRenderingCreateInfo* pr = (VkPipelineRenderingCreateInfo*)b;
        int need = 0;
        for (uint32_t k = 0; pr->pColorAttachmentFormats && k < pr->colorAttachmentCount; k++)
          if ((pr->pColorAttachmentFormats[k] == VK_FORMAT_UNDEFINED && g_sc_fmt) || bgra_alias(pr->pColorAttachmentFormats[k]) != pr->pColorAttachmentFormats[k]) need = 1;
        if (need && np < MAXP) {
          VkFormat* f = (VkFormat*)malloc(pr->colorAttachmentCount * sizeof *f);
          if (f) {
            for (uint32_t k = 0; k < pr->colorAttachmentCount; k++) {
              VkFormat x = pr->pColorAttachmentFormats[k];
              f[k] = (x == VK_FORMAT_UNDEFINED && g_sc_fmt) ? g_sc_fmt : bgra_alias(x);
            }
            pr_list[np] = pr; orig[np] = pr->pColorAttachmentFormats; fixed[np] = f; pr->pColorAttachmentFormats = f; np++;
            if (once(60)) vk_log("FIX vkCreateGraphicsPipelines: dynamic rendering color format(s) 0 / BGRA8 -> swapchain RGBA8 (logged once)");
          }
        }
        if ((depth_fix(pr->depthAttachmentFormat) != pr->depthAttachmentFormat) && once(61))
          vk_log("WARN vkCreateGraphicsPipelines: dynamic rendering depth format %d needs the fallback (not changed; logged once)", (int)pr->depthAttachmentFormat);
      }
  VkResult r = g_real_gp(dev, c, n, in, a, out);
  for (int i = 0; i < np; i++) { pr_list[i]->pColorAttachmentFormats = orig[i]; free(fixed[i]); }
  static volatile int fails;
  if ((g_hook_mode >= MODE_FULL && first50(C_GP)) || (r != VK_SUCCESS && __sync_fetch_and_add(&fails, 1) < 50))
    vk_log("vkCreateGraphicsPipelines x%u%s -> %d", n, c ? " (with cache)" : "", (int)r);
  return r;
}
static volatile int g_frame_errs;
static int frame_log(int c, VkResult r) { return first50(c) || (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR && __sync_fetch_and_add(&g_frame_errs, 1) < 100); }
static PFN_vkQueueSubmit g_real_submit;
static VKAPI_ATTR VkResult VKAPI_CALL submit_hook(VkQueue q, uint32_t n, const VkSubmitInfo* s, VkFence f) {
  VKB("vkQueueSubmit");
  bc_before_submit(n, s);
  VkResult r = g_real_submit(q, n, s, f);
  if (frame_log(C_SUB, r)) vk_log("vkQueueSubmit #%d x%u -> %d", g_calls[C_SUB], n, (int)r);
  return r;
}
static PFN_vkAcquireNextImageKHR g_real_acquire;
static VKAPI_ATTR VkResult VKAPI_CALL acquire_hook(VkDevice d, VkSwapchainKHR sc, uint64_t t, VkSemaphore s, VkFence f, uint32_t* idx) {
  VKB("vkAcquireNextImageKHR");
  VkResult r = g_real_acquire(d, sc, t, s, f, idx);
  if (frame_log(C_ACQ, r)) vk_log("vkAcquireNextImageKHR #%d -> %d image %u", g_calls[C_ACQ], (int)r, idx ? *idx : 0);
  return r;
}
static PFN_vkQueuePresentKHR g_real_present;
static VKAPI_ATTR VkResult VKAPI_CALL present_hook(VkQueue q, const VkPresentInfoKHR* p) {
  VKB("vkQueuePresentKHR");
  VkResult r = g_real_present(q, p);
  if (frame_log(C_PRES, r)) vk_log("vkQueuePresentKHR #%d -> %d", g_calls[C_PRES], (int)r);
  if (g_calls[C_PRES] == 1 && r >= 0) write_stage("first_frame", "first vkQueuePresentKHR");
  return r;
}

static PFN_vkVoidFunction wrap(const char* name, PFN_vkVoidFunction real);
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL gipa_hook(VkInstance inst, const char* name) {
  if (!g_real_gipa || !name) return NULL;
  return wrap(name, g_real_gipa(inst, name));
}
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL gdpa_hook(VkDevice dev, const char* name) {
  if (!g_real_gdpa || !name) return NULL;
  return wrap(name, g_real_gdpa(dev, name));
}
static PFN_vkVoidFunction wrap(const char* name, PFN_vkVoidFunction real) {
  if (!real) return NULL;
  if (g_hook_mode == MODE_OFF) return real;  // Off: no Vulkan interception at all
  if (!strcmp(name, "vkGetInstanceProcAddr")) { if (!g_real_gipa) g_real_gipa = (PFN_vkGetInstanceProcAddr)real; return (PFN_vkVoidFunction)gipa_hook; }
  if (!strcmp(name, "vkGetDeviceProcAddr")) { if (!g_real_gdpa) g_real_gdpa = (PFN_vkGetDeviceProcAddr)real; return (PFN_vkVoidFunction)gdpa_hook; }
  if (!strcmp(name, "vkCreateDevice")) { if (!g_real_create_device) g_real_create_device = (PFN_vkCreateDevice)real; return (PFN_vkVoidFunction)create_device_hook; }
  if (!strcmp(name, "vkCreateSwapchainKHR")) {
    if (!g_real_create_swapchain) { g_real_create_swapchain = (PFN_vkCreateSwapchainKHR)real; vk_log("vkCreateSwapchainKHR wrapped"); }
    return (PFN_vkVoidFunction)swapchain_hook;
  }
  if (!strcmp(name, "vkGetPhysicalDeviceSurfaceFormatsKHR")) { if (!g_real_formats) g_real_formats = (PFN_vkGetPhysicalDeviceSurfaceFormatsKHR)real; return (PFN_vkVoidFunction)formats_hook; }
  if (!strcmp(name, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR") && !g_real_caps) g_real_caps = (PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)real;
#define HOOK(N, G, H) if (!strcmp(name, N)) { if (!G) { G = (__typeof__(G))real; vk_log(N " wrapped"); } return (PFN_vkVoidFunction)H; }
  // Minimal and Full: the swapchain format fix and its follow-ups (format 0 / BGRA8 for swapchain things).
  if (g_validation) { HOOK("vkCreateInstance", g_real_create_instance, create_instance_hook) }
  HOOK("vkGetPhysicalDeviceSurfaceFormats2KHR", g_real_formats2, formats2_hook)
  HOOK("vkGetSwapchainImagesKHR", g_real_sc_images, sc_images_hook)
  HOOK("vkCreateImage", g_real_create_image, create_image_hook)
  HOOK("vkDestroyImage", g_real_destroy_image, destroy_image_hook)
  HOOK("vkCreateImageView", g_real_create_view, create_view_hook)
  HOOK("vkCreateRenderPass", g_real_rp, rp_hook)
  HOOK("vkCreateRenderPass2", g_real_rp2, rp2_hook)
  HOOK("vkCreateRenderPass2KHR", g_real_rp2, rp2_hook)
  HOOK("vkCreateFramebuffer", g_real_fb, fb_hook)
  HOOK("vkCreateGraphicsPipelines", g_real_gp, gp_hook)
  if (g_hook_mode < MODE_FULL) return real;
  // Full only.
  HOOK("vkCreateInstance", g_real_create_instance, create_instance_hook)
  HOOK("vkAllocateMemory", g_real_alloc, alloc_hook)
  HOOK("vkFreeMemory", g_real_free_mem, free_mem_hook)
  HOOK("vkMapMemory", g_real_map, map_hook)
  HOOK("vkUnmapMemory", g_real_unmap, unmap_hook)
  HOOK("vkBindBufferMemory", g_real_bind_buf, bind_buf_hook)
  HOOK("vkBindBufferMemory2", g_real_bind_buf2, bind_buf2_hook)
  HOOK("vkBindBufferMemory2KHR", g_real_bind_buf2, bind_buf2_hook)
  HOOK("vkDestroyBuffer", g_real_destroy_buf, destroy_buf_hook)
  HOOK("vkCreatePipelineCache", g_real_pc, pc_hook)
  HOOK("vkCreateDescriptorSetLayout", g_real_dsl, dsl_hook)
  HOOK("vkDestroyDescriptorSetLayout", g_real_dsl_destroy, dsl_destroy_hook)
  HOOK("vkCreatePipelineLayout", g_real_pl, pl_hook)
  HOOK("vkCmdCopyBufferToImage", g_real_copy_b2i, copy_b2i_hook)
  HOOK("vkCmdCopyBufferToImage2", g_real_copy_b2i2, copy_b2i2_hook)
  HOOK("vkCmdCopyBufferToImage2KHR", g_real_copy_b2i2, copy_b2i2_hook)
  HOOK("vkCmdCopyImage", g_real_copy_img, copy_img_hook)
  HOOK("vkCmdCopyImageToBuffer", g_real_copy_i2b, copy_i2b_hook)
  HOOK("vkAllocateCommandBuffers", g_real_alloc_cb, alloc_cb_hook)
  HOOK("vkFreeCommandBuffers", g_real_free_cb, free_cb_hook)
  HOOK("vkBeginCommandBuffer", g_real_begin_cb, begin_cb_hook)
  HOOK("vkResetCommandBuffer", g_real_reset_cb, reset_cb_hook)
  HOOK("vkResetCommandPool", g_real_reset_pool, reset_pool_hook)
  HOOK("vkDestroyCommandPool", g_real_destroy_pool, destroy_pool_hook)
  HOOK("vkCmdExecuteCommands", g_real_exec_cmds, exec_cmds_hook)
  HOOK("vkQueueSubmit", g_real_submit, submit_hook)
  HOOK("vkQueueSubmit2", g_real_submit2, submit2_hook)
  HOOK("vkQueueSubmit2KHR", g_real_submit2, submit2_hook)
  HOOK("vkAcquireNextImageKHR", g_real_acquire, acquire_hook)
  HOOK("vkQueuePresentKHR", g_real_present, present_hook)
#undef HOOK
  // Everything else: the breadcrumb trampoline (records the call, then jumps to the driver's function unchanged).
  return stub_for(name, real);
}

// ---- sigaction / signal hooks (run 3) ----
// Run 3 died with SIGNALED 11 and no tombstone at all (none from the guard, none from debuggerd): the game's SDK
// exception handler (sdk/src/core/exception_handler_posix.cpp in this libmain) replaced or reset the SIGSEGV handler,
// so the fault ended in SIG_DFL. libmain's sigaction / signal imports (and dlsym lookups of them) now land here: for
// the fatal signals the guard stays installed, the game's handler is kept as the "inner" handler the guard chains to,
// and a reset to SIG_DFL / to the handler the game saved (the guard) is noted as "the game gave up on this fault"
// instead of being applied. The game sees the old action it expects.
typedef int (*sigaction_fn)(int, const struct sigaction*, struct sigaction*);
typedef sighandler_t (*signal_fn)(int, sighandler_t);
static sigaction_fn g_real_sigaction;
static signal_fn g_real_signal;
static volatile int g_chain_tid;    // thread currently inside the game's handler, called from guard_handler
static volatile int g_gaveup_tid;   // that thread asked for SIG_DFL / the guard back while handling a fault
static void guard_handler(int sig, siginfo_t* info, void* ctx);
static void install_one(int sig);
static int is_guarded(int sig) { for (unsigned i = 0; i < sizeof kSigs / sizeof kSigs[0]; i++) if (kSigs[i] == sig) return g_tomb_path[0] != 0; return 0; }

static int sigaction_hook(int sig, const struct sigaction* act, struct sigaction* old) {
  if (!is_guarded(sig)) return g_real_sigaction ? g_real_sigaction(sig, act, old) : sigaction(sig, act, old);
  int in_signal = g_chain_tid == gettid();
  if (old) {
    if (g_has_inner[sig]) *old = g_inner[sig];
    else { memset(old, 0, sizeof *old); old->sa_sigaction = guard_handler; old->sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART; }
  }
  if (act) {
    int to_guard = (act->sa_flags & SA_SIGINFO) && act->sa_sigaction == guard_handler;
    if (to_guard || is_default((struct sigaction*)act)) {
      g_has_inner[sig] = 0;
      if (in_signal) g_gaveup_tid = gettid();
      else vk_log("sig: libmain reset signal %d to %s: the guard stays installed", sig, to_guard ? "the handler it saved (guard)" : "SIG_DFL/SIG_IGN");
    } else {
      g_inner[sig] = *act; __sync_synchronize(); g_has_inner[sig] = 1;
      if (!in_signal) vk_log("sig: libmain installed its handler for signal %d: kept behind the guard (guard writes the tombstone, then chains)", sig);
    }
    struct sigaction cur;
    if (sigaction(sig, NULL, &cur) == 0 && !((cur.sa_flags & SA_SIGINFO) && cur.sa_sigaction == guard_handler)) install_one(sig);
  }
  return 0;
}
static sighandler_t signal_hook(int sig, sighandler_t h) {
  if (!is_guarded(sig)) return g_real_signal ? g_real_signal(sig, h) : signal(sig, h);
  struct sigaction act, old; memset(&act, 0, sizeof act); act.sa_handler = h; act.sa_flags = SA_RESTART;
  sigaction_hook(sig, &act, &old);
  return (old.sa_flags & SA_SIGINFO) ? (sighandler_t)old.sa_sigaction : old.sa_handler;
}

// libmain's dlsym import lands here. Plain pass-through except for the Vulkan entry points above.
static void* dlsym_hook(void* handle, const char* name) {
  void* r = g_real_dlsym ? g_real_dlsym(handle, name) : NULL;
  if (r && name && !strcmp(name, "sigaction")) { if (!g_real_sigaction) g_real_sigaction = (sigaction_fn)r; vk_log("dlsym(sigaction) from libmain -> guard"); return (void*)sigaction_hook; }
  if (r && name && !strcmp(name, "signal")) { if (!g_real_signal) g_real_signal = (signal_fn)r; vk_log("dlsym(signal) from libmain -> guard"); return (void*)signal_hook; }
  if (r && name && !strncmp(name, "vk", 2)) {
    void* w = (void*)wrap(name, (PFN_vkVoidFunction)r);
    if (w != r) vk_log("dlsym(%s) from libmain -> guard wrapper", name);
    return w;
  }
  return r;
}

typedef struct { uintptr_t base; const ElfW(Phdr)* phdr; int phnum; char path[256]; } LibInfo;
static int find_libmain(struct dl_phdr_info* info, size_t size, void* arg) {
  (void)size; LibInfo* li = (LibInfo*)arg;
  const char* n = info->dlpi_name; if (!n) return 0;
  size_t l = strlen(n);
  if (l >= 11 && !strcmp(n + l - 11, "/libmain.so")) {
    li->base = info->dlpi_addr; li->phdr = info->dlpi_phdr; li->phnum = info->dlpi_phnum;
    strncpy(li->path, n, sizeof li->path - 1); return 1;
  }
  return 0;
}

// Patches every GOT slot of libmain.so that imports one of the hooked symbols. Idempotent; returns a status string.
static const char* vk_hook_libmain(const char* who) {
  if (g_hook_done) return g_hook_result;
  pthread_mutex_lock(&g_hook_mu);
  if (g_hook_done) { pthread_mutex_unlock(&g_hook_mu); return g_hook_result; }
  LibInfo li; memset(&li, 0, sizeof li);
  dl_iterate_phdr(find_libmain, &li);
  if (!li.base) { snprintf(g_hook_result, sizeof g_hook_result, "libmain.so not loaded yet"); pthread_mutex_unlock(&g_hook_mu); return g_hook_result; }
  if (!g_real_dlsym) g_real_dlsym = (dlsym_fn)dlsym;
  const ElfW(Dyn)* dyn = NULL; uintptr_t relro_lo = 0, relro_hi = 0;
  for (int i = 0; i < li.phnum; i++) {
    if (li.phdr[i].p_type == PT_DYNAMIC) dyn = (const ElfW(Dyn)*)(li.base + li.phdr[i].p_vaddr);
    if (li.phdr[i].p_type == PT_GNU_RELRO) { relro_lo = li.base + li.phdr[i].p_vaddr; relro_hi = relro_lo + li.phdr[i].p_memsz; }
  }
  const ElfW(Sym)* symtab = NULL; const char* strtab = NULL; const ElfW(Rela)* jmprel = NULL; size_t pltsz = 0;
  const ElfW(Rela)* rela = NULL; size_t relasz = 0;
  for (const ElfW(Dyn)* d = dyn; d && d->d_tag != DT_NULL; d++) {
    switch (d->d_tag) {  // bionic leaves these as absolute addresses after relocation
      case DT_SYMTAB: symtab = (const ElfW(Sym)*)d->d_un.d_ptr; break;
      case DT_STRTAB: strtab = (const char*)d->d_un.d_ptr; break;
      case DT_JMPREL: jmprel = (const ElfW(Rela)*)d->d_un.d_ptr; break;
      case DT_PLTRELSZ: pltsz = d->d_un.d_val; break;
      case DT_RELA: rela = (const ElfW(Rela)*)d->d_un.d_ptr; break;
      case DT_RELASZ: relasz = d->d_un.d_val; break;
    }
  }
  // bionic keeps d_ptr as the link-time value; add the load bias when it is not already inside the mapping.
  #define FIX(p) do { if ((p) && (uintptr_t)(p) < li.base) (p) = (void*)((uintptr_t)(p) + li.base); } while (0)
  FIX(*(void**)&symtab); FIX(*(void**)&strtab); FIX(*(void**)&jmprel); FIX(*(void**)&rela);
  #undef FIX
  if (!symtab || !strtab) { snprintf(g_hook_result, sizeof g_hook_result, "libmain.so: no dynamic symbols"); pthread_mutex_unlock(&g_hook_mu); return g_hook_result; }
  static const char* kNames[] = { "dlsym", "vkGetInstanceProcAddr", "vkGetDeviceProcAddr", "vkCreateSwapchainKHR", "sigaction", "signal" };
  for (int i = 0; i < li.phnum; i++)
    if (li.phdr[i].p_type == PT_LOAD && (li.phdr[i].p_flags & PF_X)) {
      uintptr_t lo = li.base + li.phdr[i].p_vaddr, hi = lo + li.phdr[i].p_memsz;
      if (!g_main_lo || lo < g_main_lo) g_main_lo = lo; if (hi > g_main_hi) g_main_hi = hi;
    }
  int patched = 0, failed = 0; char what[120]; size_t wk = 0; what[0] = 0;
  for (int pass = 0; pass < 2; pass++) {
    const ElfW(Rela)* r = pass ? rela : jmprel; size_t n = (pass ? relasz : pltsz) / sizeof(ElfW(Rela));
    for (size_t i = 0; r && i < n; i++) {
      unsigned type = ELF64_R_TYPE(r[i].r_info), si = ELF64_R_SYM(r[i].r_info);
      if (!si || (type != R_AARCH64_JUMP_SLOT && type != R_AARCH64_GLOB_DAT)) continue;
      const char* nm = strtab + symtab[si].st_name; int which = -1;
      for (int k = 0; k < 6; k++) if (!strcmp(nm, kNames[k])) which = k;
      if (which < 0) continue;
      void** slot = (void**)(li.base + r[i].r_offset);
      void* target;
      switch (which) {
        case 0: g_real_dlsym = (dlsym_fn)*slot ? (dlsym_fn)*slot : (dlsym_fn)dlsym; target = (void*)dlsym_hook; break;
        case 4: if (*slot != (void*)sigaction_hook) g_real_sigaction = *slot ? (sigaction_fn)*slot : sigaction; target = (void*)sigaction_hook; break;
        case 5: if (*slot != (void*)signal_hook) g_real_signal = *slot ? (signal_fn)*slot : signal; target = (void*)signal_hook; break;
        default: target = (void*)wrap(nm, (PFN_vkVoidFunction)*slot); break;
      }
      if (!target || *slot == target) continue;
      uintptr_t pg = (uintptr_t)slot & ~(uintptr_t)(getpagesize() - 1);
      int in_relro = (uintptr_t)slot >= relro_lo && (uintptr_t)slot < relro_hi;
      if (mprotect((void*)pg, getpagesize(), PROT_READ | PROT_WRITE) != 0) { failed++; continue; }
      __atomic_store_n(slot, target, __ATOMIC_SEQ_CST);
      if (in_relro) mprotect((void*)pg, getpagesize(), PROT_READ);
      patched++;
      wk += snprintf(what + wk, sizeof what - wk > 0 ? sizeof what - wk : 0, "%s%s", wk ? "," : "", nm);
      if (wk >= sizeof what) wk = sizeof what - 1;
    }
  }
  g_hook_done = 1;  // libmain is there: one attempt, whatever the outcome
  if (patched) snprintf(g_hook_result, sizeof g_hook_result, "patched %d GOT slot(s) in libmain.so (%s) via %s%s", patched,
                        what, who, failed ? ", some mprotect failed" : "");
  else snprintf(g_hook_result, sizeof g_hook_result, "libmain.so: %s (via %s)", failed ? "mprotect failed" : "no hooked import found", who);
  pthread_mutex_unlock(&g_hook_mu);
  vk_log("hook: %s", g_hook_result);
  return g_hook_result;
}

// Per-thread repeat detection for wrapped SDK handlers.
#define SLOTS 128
static struct { int tid; uintptr_t pc, addr; int count; } g_rep[SLOTS];

// libc's load base (for "is this fault in libc", where the game's guest-memory accesses can also land: memcpy).
static uintptr_t g_libc_base;
static int pc_in_game_or_libc(uintptr_t pc) {
  if (g_main_lo && pc >= g_main_lo && pc < g_main_hi) return 1;
  Dl_info d; if (dladdr((void*)pc, &d) && d.dli_fbase && (uintptr_t)d.dli_fbase == g_libc_base) return 1;
  return 0;
}
static volatile int g_provisional;  // tombstone written before chaining, for a fault the game may still handle
static int g_outside_handled;

static void guard_handler(int sig, siginfo_t* info, void* ctx) {
  int saved = errno;
  if (g_has_inner[sig] && !g_in_crash) {
    uintptr_t pc = 0;
#if defined(__aarch64__)
    pc = ctx ? ((ucontext_t*)ctx)->uc_mcontext.pc : 0;
#endif
    int fault = (sig == SIGSEGV || sig == SIGBUS || sig == SIGILL || sig == SIGFPE) && info && info->si_code > 0;
    int tid = gettid();
    // Faults outside libmain / libc (the GPU driver, libvulkan, ...) and non-fault signals (abort) are nothing the
    // game's guest-memory handler can fix: the guard tombstone is written FIRST (with this context and backtrace),
    // then the game's handler runs. If the game then handles it after all, the provisional tombstone is removed.
    int first = !fault || (!pc_in_game_or_libc(pc) && g_outside_handled < 8);
    if (first && __sync_lock_test_and_set(&g_in_crash, 1) == 0) {
      write_tombstone(sig, info, ctx, fault ? "written before the game's handler ran" : "before the game's handler");
      g_provisional = 1;
    }
    if (!first) {
      int slot = tid % SLOTS; uintptr_t addr = info ? (uintptr_t)info->si_addr : 0;
      if (g_rep[slot].tid == tid && g_rep[slot].pc == pc && g_rep[slot].addr == addr) g_rep[slot].count++;
      else { g_rep[slot].tid = tid; g_rep[slot].pc = pc; g_rep[slot].addr = addr; g_rep[slot].count = 1; }
      if (g_rep[slot].count >= 3) { die(sig, info, ctx, "same fault 3x: the game's handler did not handle it"); errno = saved; return; }
    }
    struct sigaction inner = g_inner[sig];
    g_gaveup_tid = 0; g_chain_tid = tid;
    call_action(&inner, sig, info, ctx);
    g_chain_tid = 0;
    int gave_up = g_gaveup_tid == tid || !g_has_inner[sig];
    if (gave_up || !fault) {
      // The game's handler reset the signal (or it was not a fault): the guard reports and hands over to debuggerd.
      g_provisional = 0;
      die(sig, info, ctx, "the game's handler gave up on this fault");
      errno = saved; return;
    }
    if (first && g_provisional) {
      // The game handled it (a guest memory access from outside libmain): not a crash after all.
      g_provisional = 0; g_outside_handled++; unlink(g_tomb_path); __sync_lock_release(&g_in_crash);
    }
    errno = saved; return;
  }
  die(sig, info, ctx, NULL);
  errno = saved;
}

static void install_one(int sig) {
  struct sigaction sa; memset(&sa, 0, sizeof sa);
  sa.sa_sigaction = guard_handler; sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART; sigfillset(&sa.sa_mask);
  sigdelset(&sa.sa_mask, SIGSEGV); sigdelset(&sa.sa_mask, SIGBUS);
  sigaction(sig, &sa, NULL);
}

// Watchdog: when someone replaces our handler for a fault signal, wrap theirs and put ours back in front.
static void* watch(void* arg) {
  (void)arg; pthread_setname_np(pthread_self(), "mk9guard");
  for (int it = 0;; it++) {
    for (unsigned i = 0; i < sizeof kSigs / sizeof kSigs[0]; i++) {
      int s = kSigs[i]; struct sigaction cur; if (sigaction(s, NULL, &cur) != 0) continue;
      if ((cur.sa_flags & SA_SIGINFO) && cur.sa_sigaction == guard_handler) continue;
      if (is_default(&cur)) { install_one(s); continue; }
      if (s == SIGSEGV || s == SIGBUS || s == SIGILL) {
        g_inner[s] = cur; __sync_synchronize(); g_has_inner[s] = 1; install_one(s);
      }
      // SIGABRT/SIGFPE/SIGTRAP: the game's crash log chains back to the previous handler (us) itself.
    }
    if (!g_hook_done && it < 1200) vk_hook_libmain("watchdog");  // backup for Guard.hookVulkan (first 60 s)
    usleep(it < 1200 ? 50000 : 1000000);
  }
  return NULL;
}

// ---- JNI ----
static void jcopy(JNIEnv* env, jstring s, char* out, size_t cap) {
  out[0] = 0; if (!s) return; const char* c = (*env)->GetStringUTFChars(env, s, NULL);
  if (c) { strncpy(out, c, cap - 1); out[cap - 1] = 0; (*env)->ReleaseStringUTFChars(env, s, c); }
}

JNIEXPORT void JNICALL Java_com_markita_mk9_Guard_nativeInstall(JNIEnv* env, jclass cls, jstring logs, jstring header) {
  (void)cls; static int done; if (done) return; done = 1;
  clock_gettime(CLOCK_MONOTONIC, &g_start);
  jcopy(env, logs, g_logs, sizeof g_logs); jcopy(env, header, g_header, sizeof g_header);
  mkdir(g_logs, 0775);
  { Dl_info d; if (dladdr((void*)memcpy, &d)) g_libc_base = (uintptr_t)d.dli_fbase; }
  snprintf(g_stage_path, sizeof g_stage_path, "%s/stage.txt", g_logs);
  snprintf(g_tomb_path, sizeof g_tomb_path, "%s/tombstone_guard.txt", g_logs);
  snprintf(g_stages_log, sizeof g_stages_log, "%s/stages.log", g_logs);
  for (unsigned i = 0; i < sizeof kSigs / sizeof kSigs[0]; i++) {
    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = guard_handler; sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART; sigfillset(&sa.sa_mask);
    sigdelset(&sa.sa_mask, SIGSEGV); sigdelset(&sa.sa_mask, SIGBUS);
    sigaction(kSigs[i], &sa, &g_prev[kSigs[i]]);
  }
  pthread_t t; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
  pthread_create(&t, &a, watch, NULL);
  __android_log_print(ANDROID_LOG_INFO, TAG, "crash guard installed, logs in %s", g_logs);
}

// Build 4: tester settings (SetupActivity, persisted). Called right after nativeInstall, before libmain loads.
JNIEXPORT void JNICALL Java_com_markita_mk9_Guard_nativeConfigure(JNIEnv* env, jclass cls, jint mode, jboolean validation) {
  (void)env; (void)cls;
  g_hook_mode = mode < MODE_OFF || mode > MODE_FULL ? MODE_FULL : (int)mode;
  g_validation = validation ? 1 : 0;
  vk_log("config: Vulkan hooks %s%s, validation layer %s%s", mode_name(g_hook_mode),
         g_hook_mode == MODE_OFF ? " (no Vulkan interception; crash logging only)" : g_hook_mode == MODE_MINIMAL ? " (swapchain format fix + crash logging)" : " (all wrappers, breadcrumbs, layout validation, BC fallback)",
         g_validation ? "ON" : "off", g_validation && g_hook_mode == MODE_OFF ? " (needs Minimal or Full: not applied)" : "");
}

JNIEXPORT void JNICALL Java_com_markita_mk9_Guard_nativeStage(JNIEnv* env, jclass cls, jstring stage, jstring detail) {
  (void)cls; char s[96], d[512]; jcopy(env, stage, s, sizeof s); jcopy(env, detail, d, sizeof d); write_stage(s, d);
}

JNIEXPORT void JNICALL Java_com_markita_mk9_Guard_nativeHeader(JNIEnv* env, jclass cls, jstring header) {
  (void)cls; jcopy(env, header, g_header, sizeof g_header);
}

JNIEXPORT jstring JNICALL Java_com_markita_mk9_Guard_nativeHookVulkan(JNIEnv* env, jclass cls) {
  (void)cls;
  return (*env)->NewStringUTF(env, vk_hook_libmain("Guard.hookVulkan"));
}
