// Fatal host exceptions/signals that the SDK does not report, logged with the module and offset so the crash can be
// symbolized afterwards. Windows: sa2-nx's vectored handler (app/src/sa2_crash_log.cpp there). Linux: a signal handler.

#if defined(_WIN32)

#include <windows.h>

#include <cstring>

#include <rex/logging.h>
#include <rex/logging/api.h>

namespace {

LONG CALLBACK LogFatalException(EXCEPTION_POINTERS* info) {
  const DWORD code = info->ExceptionRecord->ExceptionCode;
  switch (code) {
    case EXCEPTION_ILLEGAL_INSTRUCTION:
    case EXCEPTION_PRIV_INSTRUCTION:
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
    case EXCEPTION_STACK_OVERFLOW:
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
    case STATUS_STACK_BUFFER_OVERRUN:
      break;
    default:
      return EXCEPTION_CONTINUE_SEARCH;
  }
  const auto pc = reinterpret_cast<uintptr_t>(info->ExceptionRecord->ExceptionAddress);
  HMODULE module = nullptr;
  char path[MAX_PATH] = "?";
  if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCSTR>(pc), &module) && module) {
    GetModuleFileNameA(module, path, MAX_PATH);
  }
  const char* name = std::strrchr(path, '\\');
  REXLOG_CRITICAL("[crash] host exception {:08X} at {:016X} ({}+0x{:X}) on thread {}", uint32_t(code), pc,
                  name ? name + 1 : path, pc - reinterpret_cast<uintptr_t>(module), GetCurrentThreadId());
  rex::FlushLogging();
  return EXCEPTION_CONTINUE_SEARCH;
}

// Installed before main, first in the chain; it only logs and never handles.
const PVOID g_handler = AddVectoredExceptionHandler(1, LogFatalException);

}  // namespace

#endif

// Linux: logs fatal host signals that the SDK does not report (illegal instruction from a __builtin_trap in the
// generated code, divide by zero, ...) with the executable offset, so the crash can be symbolized afterwards:
// llvm-symbolizer --obj=mk9 0x<offset> (or addr2line -e mk9 -f -C 0x<offset>). SIGSEGV/SIGBUS
// (android-port): the SDK handles guest memory and MMIO faults itself and hands the rest back to the handler below. The Linux counterpart of sa2-nx's
// Windows vectored handler (app/src/sa2_crash_log.cpp there).

#if defined(__linux__)

#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <cstdio>
#include <exception>
#include <ucontext.h>
#include <unistd.h>
#include <unwind.h>

#include <cstdint>
#include <cstring>

#include <rex/logging.h>
#include <rex/logging/api.h>

namespace {

struct sigaction g_previous[32];

// android-port: logs/crash.txt (relative to the data folder, the process's working directory on Android) gets one
// line per fatal signal, written with plain open/write so it lands even when the logger cannot flush. Symbolize the
// offset with: llvm-symbolizer --obj=libmain.so 0x<offset> (unstripped libmain.so from the build tree).
void WriteCrashTxt(int sig, uintptr_t pc, const char* module, uintptr_t offset, uintptr_t fault) {
  mkdir("logs", 0775);
  const int fd = open("logs/crash.txt", O_WRONLY | O_CREAT | O_APPEND, 0644);
  if (fd < 0)
    return;
  char line[512];
  const int n = std::snprintf(line, sizeof(line),
                              "fatal signal %d (%s) at 0x%016llx (%s+0x%llx), fault address 0x%016llx, thread %d\n", sig,
                              strsignal(sig), (unsigned long long)pc, module, (unsigned long long)offset,
                              (unsigned long long)fault, int(gettid()));
  if (n > 0)
    (void)!write(fd, line, size_t(n < int(sizeof(line)) ? n : int(sizeof(line)) - 1));
  close(fd);
}


// ---- android-port (2026-11-28): async-signal-safe text for logs/crash.txt (write(2) only, no allocation) ----
struct Out {
  char buf[4096];
  size_t n = 0;
  int fd;
  explicit Out(int f) : fd(f) {}
  void flush() {
    if (n && fd >= 0)
      (void)!write(fd, buf, n);
    n = 0;
  }
  Out& s(const char* t) {
    while (t && *t) {
      if (n == sizeof(buf))
        flush();
      buf[n++] = *t++;
    }
    return *this;
  }
  Out& hex(uint64_t v) {
    char t[19] = "0x";
    for (int i = 0; i < 16; i++)
      t[2 + i] = "0123456789abcdef"[(v >> (60 - 4 * i)) & 15];
    t[18] = 0;
    return s(t);
  }
  Out& dec(int64_t v) {
    char t[24];
    int i = 23;
    t[i] = 0;
    bool neg = v < 0;
    uint64_t u = neg ? uint64_t(-v) : uint64_t(v);
    do {
      t[--i] = char('0' + u % 10);
      u /= 10;
    } while (u && i > 1);
    if (neg)
      t[--i] = '-';
    return s(t + i);
  }
};

// "  #NN 0x<pc> <module>+0x<offset> (<symbol>)"
void Frame(Out& o, int index, uintptr_t pc) {
  o.s("  #").dec(index).s(" ").hex(pc);
  Dl_info dl{};
  if (pc && dladdr(reinterpret_cast<void*>(pc), &dl) && dl.dli_fname) {
    const char* slash = std::strrchr(dl.dli_fname, '/');
    o.s(" ").s(slash ? slash + 1 : dl.dli_fname).s("+").hex(pc - reinterpret_cast<uintptr_t>(dl.dli_fbase));
    if (dl.dli_sname)
      o.s(" (").s(dl.dli_sname).s(")");
  }
  o.s("\n");
}

struct UnwindState {
  Out* out;
  int count;
};

_Unwind_Reason_Code UnwindFrame(_Unwind_Context* ctx, void* arg) {
  auto* st = static_cast<UnwindState*>(arg);
  const uintptr_t pc = _Unwind_GetIP(ctx);
  if (!pc || st->count >= 48)
    return _URC_END_OF_STACK;
  Frame(*st->out, st->count++, pc);
  return _URC_NO_REASON;
}

// Signal, fault address, registers, the unwinder's backtrace and a frame-pointer walk from the faulting frame
// (offsets in libmain.so: llvm-symbolizer --obj=libmain.so 0x<offset>, the unstripped one from out/android).
void WriteCrashReport(int sig, siginfo_t* info, void* context) {
  mkdir("logs", 0775);
  const int fd = open("logs/crash.txt", O_WRONLY | O_CREAT | O_APPEND, 0644);
  if (fd < 0)
    return;
  Out o(fd);
  o.s("==== fatal signal ").dec(sig).s(" (").s(sig == SIGSEGV ? "SIGSEGV" : sig == SIGBUS ? "SIGBUS"
      : sig == SIGILL ? "SIGILL" : sig == SIGABRT ? "SIGABRT" : sig == SIGFPE ? "SIGFPE" : sig == SIGTRAP ? "SIGTRAP" : "?")
      .s("), code ").dec(info ? info->si_code : 0).s(", fault address ").hex(info ? uintptr_t(info->si_addr) : 0)
      .s(", pid ").dec(getpid()).s(", thread ").dec(gettid()).s("\n");
#if defined(__aarch64__)
  if (context) {
    const auto& mc = static_cast<ucontext_t*>(context)->uc_mcontext;
    o.s("pc ").hex(mc.pc).s(" lr ").hex(mc.regs[30]).s(" sp ").hex(mc.sp).s(" fp ").hex(mc.regs[29]).s("\n");
    for (int i = 0; i < 29; i++) {
      o.s(i < 10 ? "x0" : "x").dec(i).s(" ").hex(mc.regs[i]).s((i % 4 == 3) ? "\n" : "  ");
    }
    o.s("\nfaulting frame:\n");
    Frame(o, 0, mc.pc);
    Frame(o, 1, mc.regs[30]);
    // Frame records [fp] = previous fp, [fp+8] = return address; only inside the stack above sp.
    o.s("frame pointer walk:\n");
    uintptr_t fp = mc.regs[29];
    const uintptr_t lo = mc.sp, hi = mc.sp + (8u << 20);
    for (int i = 0; i < 48 && fp >= lo && fp < hi && (fp & 7) == 0; i++) {
      const uintptr_t* rec = reinterpret_cast<const uintptr_t*>(fp);
      const uintptr_t next = rec[0], ret = rec[1];
      if (!ret)
        break;
      Frame(o, i, ret);
      if (next <= fp)
        break;
      fp = next;
    }
  }
#endif
  o.s("unwinder backtrace:\n");
  UnwindState st{&o, 0};
  _Unwind_Backtrace(UnwindFrame, &st);
  o.s("====\n");
  o.flush();
  fsync(fd);
  close(fd);
}

// SIGSEGV / SIGBUS reach this only when the SDK's handler did not handle them (it puts this one back and returns,
// exception_handler_posix.cpp), or before it is installed: write the report, then hand over to the previous handler
// (debuggerd: tombstone) by re-running the instruction with it installed.
struct sigaction g_previous_fault[32];

void OnFatalFault(int sig, siginfo_t* info, void* context) {
  static volatile sig_atomic_t busy = 0;
  if (!busy) {
    busy = 1;
    WriteCrashReport(sig, info, context);
  }
  sigaction(sig, &g_previous_fault[sig], nullptr);
  if (info && info->si_code <= 0)
    raise(sig);  // sent by kill/tgkill/raise: nothing to re-run
}

// An uncaught C++ exception (std::terminate) is logged too, then aborts (which the SIGABRT handler also records).
void OnTerminate() {
  mkdir("logs", 0775);
  const int fd = open("logs/crash.txt", O_WRONLY | O_CREAT | O_APPEND, 0644);
  if (fd >= 0) {
    char line[512];
    const char* what = "unknown";
    try {
      if (auto e = std::current_exception())
        std::rethrow_exception(e);
    } catch (const std::exception& ex) {
      what = ex.what();
    } catch (...) {
    }
    const int n = std::snprintf(line, sizeof(line), "std::terminate: uncaught exception: %s\n", what);
    if (n > 0)
      (void)!write(fd, line, size_t(n < int(sizeof(line)) ? n : int(sizeof(line)) - 1));
    close(fd);
  }
  REXLOG_CRITICAL("[crash] std::terminate (uncaught exception)");
  rex::FlushLogging();
  std::abort();
}

void LogFatalSignal(int sig, siginfo_t* info, void* context) {
  uintptr_t pc = 0;
#if defined(__x86_64__)
  pc = static_cast<uintptr_t>(static_cast<ucontext_t*>(context)->uc_mcontext.gregs[REG_RIP]);
#elif defined(__aarch64__)
  pc = static_cast<uintptr_t>(static_cast<ucontext_t*>(context)->uc_mcontext.pc);
#endif
  Dl_info dl{};
  const char* name = "?";
  uintptr_t base = 0;
  if (dladdr(reinterpret_cast<void*>(pc), &dl) && dl.dli_fname) {
    name = std::strrchr(dl.dli_fname, '/') ? std::strrchr(dl.dli_fname, '/') + 1 : dl.dli_fname;
    base = reinterpret_cast<uintptr_t>(dl.dli_fbase);
  }
  WriteCrashTxt(sig, pc, name, pc - base, reinterpret_cast<uintptr_t>(info->si_addr));
  WriteCrashReport(sig, info, context);
  REXLOG_CRITICAL("[crash] host signal {} ({}) at {:016X} ({}+0x{:X}), fault address {:016X}, thread {}", sig,
                  strsignal(sig), pc, name, pc - base, reinterpret_cast<uintptr_t>(info->si_addr), gettid());
  rex::FlushLogging();
  // Hand over to whatever was installed before (or the default action: core dump / exit).
  sigaction(sig, &g_previous[sig], nullptr);
  raise(sig);
}

bool Install() {
  std::set_terminate(OnTerminate);
  for (int sig : {SIGILL, SIGFPE, SIGTRAP, SIGABRT}) {
    struct sigaction sa {};
    sa.sa_sigaction = LogFatalSignal;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, &g_previous[sig]);
  }
  // android-port: SIGSEGV / SIGBUS too, installed before the SDK's handler, which runs first (guest memory) and
  // falls back to this one for a real crash.
  for (int sig : {SIGSEGV, SIGBUS}) {
    struct sigaction sa {};
    sa.sa_sigaction = OnFatalFault;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, &g_previous_fault[sig]);
  }
  return true;
}

// Installed before main; it only logs, then re-raises with the previous action.
const bool g_installed = Install();

}  // namespace

#endif
