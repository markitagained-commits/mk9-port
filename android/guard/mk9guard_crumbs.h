// mk9guard_crumbs.h (fix/play-crash, build 4): hook modes, the "last vk call" breadcrumbs (wrappers + assembly
// trampolines) and a small handle map. Included by mk9guard.c before the Vulkan wrappers; see mk9guard_vk4.h.

// ---------------------------------------------------------------------------------------------------------------
// 1. modes
// (MODE_* / g_hook_mode / g_validation are declared at the top of mk9guard.c: the tombstone writer reads them.)
static const char* mode_name(int m) { return m == MODE_OFF ? "Off" : m == MODE_MINIMAL ? "Minimal" : "Full"; }

// ---------------------------------------------------------------------------------------------------------------
// 2. breadcrumbs
// Explicit wrappers: per-thread slot (tid & 63) + the newest call of any thread. Trampolines: per-thread slot keyed
// by the thread pointer (TPIDR_EL0) + the newest id. A shared sequence number orders the two kinds. Plain stores
// only: read by the tombstone writer (async-signal-safe), approximate under races by design.
#define VKB_SLOTS 64
static struct { volatile int tid; const char* volatile name; volatile uint64_t seq; } g_vkb[VKB_SLOTS];
static const char* volatile g_vkb_any; static volatile int g_vkb_any_tid;
__attribute__((visibility("hidden"))) volatile uint64_t mk9_vk_seq;
#define VKSTUBS 2048
__attribute__((visibility("hidden"))) void* mk9_stub_real[VKSTUBS];
__attribute__((visibility("hidden"))) volatile uint32_t mk9_stub_last = 0xffffffffu;
// [tp, id, seq, pad] per slot, slot = (tp >> 12) & 63
__attribute__((visibility("hidden"))) volatile uint64_t mk9_tp_ring[64][4];
static const char* g_stub_name[VKSTUBS];
static int g_nstubs;
static volatile int g_stubs_full_logged;

static inline void vkb(const char* n) {
  int t = gettid(); int s = t & (VKB_SLOTS - 1);
  uint64_t q = ++mk9_vk_seq;
  g_vkb[s].tid = t; g_vkb[s].name = n; g_vkb[s].seq = q; g_vkb_any = n; g_vkb_any_tid = t;
}
#define VKB(n) vkb(n)

#if defined(__aarch64__)
// Trampoline i is at mk9_vk_stubs + 8*i: "mov w10, #i; b common". x9-x15 are caller-saved temporaries that carry no
// arguments at a call (x0-x7 and x8, the indirect result register, are left untouched); x16 holds the target.
__asm__(
  ".text\n"
  ".balign 16\n"
  ".globl mk9_vk_stubs\n"
  ".hidden mk9_vk_stubs\n"
  ".type mk9_vk_stubs, %function\n"
  "mk9_vk_stubs:\n"
  ".set mk9_si, 0\n"
  ".rept 2048\n"
  "  mov w10, #mk9_si\n"
  "  b mk9_vk_stub_common\n"
  "  .set mk9_si, mk9_si + 1\n"
  ".endr\n"
  "mk9_vk_stub_common:\n"
  "  mrs x11, tpidr_el0\n"
  "  ubfx x12, x11, #12, #6\n"
  "  adrp x13, mk9_vk_seq\n"
  "  ldr x14, [x13, :lo12:mk9_vk_seq]\n"
  "  add x14, x14, #1\n"
  "  str x14, [x13, :lo12:mk9_vk_seq]\n"
  "  adrp x13, mk9_tp_ring\n"
  "  add x13, x13, :lo12:mk9_tp_ring\n"
  "  add x13, x13, x12, lsl #5\n"
  "  str x11, [x13]\n"
  "  str x10, [x13, #8]\n"
  "  str x14, [x13, #16]\n"
  "  adrp x13, mk9_stub_last\n"
  "  str w10, [x13, :lo12:mk9_stub_last]\n"
  "  adrp x13, mk9_stub_real\n"
  "  add x13, x13, :lo12:mk9_stub_real\n"
  "  ldr x16, [x13, x10, lsl #3]\n"
  "  br x16\n"
  ".size mk9_vk_stubs, . - mk9_vk_stubs\n");
extern char mk9_vk_stubs[];
static inline uint64_t read_tp(void) { uint64_t v; __asm__ volatile("mrs %0, tpidr_el0" : "=r"(v)); return v; }
#else
static char mk9_vk_stubs[1];
static inline uint64_t read_tp(void) { return 0; }
#endif

static pthread_mutex_t g_stub_mu = PTHREAD_MUTEX_INITIALIZER;
// The trampoline for (name, real): the same one for a repeated query.
static PFN_vkVoidFunction stub_for(const char* name, PFN_vkVoidFunction real) {
#if !defined(__aarch64__)
  (void)name; return real;
#else
  if (!real) return NULL;
  pthread_mutex_lock(&g_stub_mu);
  for (int i = 0; i < g_nstubs; i++)
    if (mk9_stub_real[i] == (void*)real && !strcmp(g_stub_name[i], name)) { pthread_mutex_unlock(&g_stub_mu); return (PFN_vkVoidFunction)(void*)(mk9_vk_stubs + 8 * i); }
  if (g_nstubs >= VKSTUBS) {
    pthread_mutex_unlock(&g_stub_mu);
    if (!__sync_lock_test_and_set(&g_stubs_full_logged, 1)) vk_log("breadcrumb: all %d trampolines used; %s and later ones are not tracked", VKSTUBS, name);
    return real;
  }
  int i = g_nstubs; char* n = strdup(name);
  g_stub_name[i] = n ? n : "?"; mk9_stub_real[i] = (void*)real; __sync_synchronize(); g_nstubs = i + 1;
  pthread_mutex_unlock(&g_stub_mu);
  return (PFN_vkVoidFunction)(void*)(mk9_vk_stubs + 8 * i);
#endif
}

// For the tombstone (async-signal-safe: plain loads, the async-safe writer).
static void o_vk_breadcrumbs(Out* o) {  // declared before write_tombstone
  int t = gettid(); int s = t & (VKB_SLOTS - 1);
  const char* wname = (g_vkb[s].tid == t) ? g_vkb[s].name : NULL; uint64_t wseq = (g_vkb[s].tid == t) ? g_vkb[s].seq : 0;
  uint64_t tp = read_tp(); int ts = (int)((tp >> 12) & 63);
  const char* sname = NULL; uint64_t sseq = 0;
  if (tp && mk9_tp_ring[ts][0] == tp) { uint64_t id = mk9_tp_ring[ts][1]; if (id < (uint64_t)g_nstubs) { sname = g_stub_name[id]; sseq = mk9_tp_ring[ts][2]; } }
  o_s(o, "last vk call on this thread: ");
  if (!wname && !sname) o_s(o, "(none recorded)");
  else if (sname && (!wname || sseq > wseq)) { o_s(o, sname); o_s(o, " (unwrapped, via trampoline)"); }
  else { o_s(o, wname); o_s(o, " (guard wrapper)"); }
  o_s(o, "\nlast vk call of any thread: wrapper ");
  o_s(o, g_vkb_any ? g_vkb_any : "-"); o_s(o, " (tid "); o_dec(o, g_vkb_any_tid); o_s(o, "), trampoline ");
  uint32_t last = mk9_stub_last; o_s(o, last < (uint32_t)g_nstubs ? g_stub_name[last] : "-");
  o_s(o, "; guard mode "); o_s(o, mode_name(g_hook_mode)); o_s(o, ", "); o_dec(o, g_nstubs); o_s(o, " functions via trampolines\n");
}

// ---------------------------------------------------------------------------------------------------------------
// small open-addressing map: 64-bit handle -> pointer (records are malloc'ed by the caller). Guarded by g_bc_mu.
typedef struct { uint64_t* k; void** v; size_t cap, n; } HMap;
static size_t hm_slot(const HMap* m, uint64_t k) { uint64_t h = k * 0x9E3779B97F4A7C15ull; return (size_t)(h >> 20) & (m->cap - 1); }
static void* hm_get(const HMap* m, uint64_t k) {
  if (!m->cap || !k) return NULL;
  for (size_t i = hm_slot(m, k), c = 0; c < m->cap; i = (i + 1) & (m->cap - 1), c++) { if (m->k[i] == k) return m->v[i]; if (!m->k[i]) return NULL; }
  return NULL;
}
static int hm_put(HMap* m, uint64_t k, void* v);
static int hm_grow(HMap* m) {
  HMap n; n.cap = m->cap ? m->cap * 2 : 256; n.n = 0;
  n.k = (uint64_t*)calloc(n.cap, sizeof *n.k); n.v = (void**)calloc(n.cap, sizeof *n.v);
  if (!n.k || !n.v) { free(n.k); free(n.v); return -1; }
  for (size_t i = 0; i < m->cap; i++) if (m->k[i]) hm_put(&n, m->k[i], m->v[i]);
  free(m->k); free(m->v); *m = n; return 0;
}
static int hm_put(HMap* m, uint64_t k, void* v) {
  if (!k) return -1;
  if ((m->n + 1) * 4 > m->cap * 3 && hm_grow(m)) return -1;
  for (size_t i = hm_slot(m, k);; i = (i + 1) & (m->cap - 1)) {
    if (m->k[i] == k) { m->v[i] = v; return 0; }
    if (!m->k[i]) { m->k[i] = k; m->v[i] = v; m->n++; return 0; }
  }
}
static void* hm_del(HMap* m, uint64_t k) {
  if (!m->cap || !k) return NULL;
  size_t i = hm_slot(m, k);
  for (size_t c = 0; c < m->cap; i = (i + 1) & (m->cap - 1), c++) { if (!m->k[i]) return NULL; if (m->k[i] == k) break; }
  if (m->k[i] != k) return NULL;
  void* v = m->v[i]; m->k[i] = 0; m->v[i] = NULL; m->n--;
  // re-insert the rest of the cluster
  for (size_t j = (i + 1) & (m->cap - 1); m->k[j]; j = (j + 1) & (m->cap - 1)) {
    uint64_t kk = m->k[j]; void* vv = m->v[j]; m->k[j] = 0; m->v[j] = NULL; m->n--; hm_put(m, kk, vv);
  }
  return v;
}
#define HK(h) ((uint64_t)(uintptr_t)(h))

