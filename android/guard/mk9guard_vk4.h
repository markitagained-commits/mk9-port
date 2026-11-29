// mk9guard_vk4.h (fix/play-crash, build 4): included by mk9guard.c in the middle of the Vulkan section (it uses the
// statics above it). Run 4 (Galaxy A16, Mali-G68): every create call before it returned 0, then
// "stack corruption detected" -> SIGABRT inside libGLES_mali, called from libmain+0x4ef8940 through the global
// 0x585ce48 = vkCreatePipelineLayout (stored by libmain+0x4ee7728 from vkGetDeviceProcAddr(dev, "vkCreatePipelineLayout")).
// That call was not wrapped, so nothing was logged. This file adds:
//  1. hook modes (Full / Minimal / Off, from the tester's Setup screen) and the optional Khronos validation layer;
//  2. a "last vk call" breadcrumb for EVERY vk function the game loads through the wrapped vkGet*ProcAddr: an
//     explicit wrapper records its name, every other function goes through a 2-instruction-per-entry assembly
//     trampoline that records its id and tail-jumps to the real function (no frame, no argument changes);
//  3. read-only logging + validation of vkCreateDescriptorSetLayout / vkCreatePipelineLayout (nothing is changed);
//  4. the BGRA8 -> RGBA8 render-target alias (the game's swapchain render passes say 44 B8G8R8A8_UNORM, the
//     swapchain is 37 R8G8B8A8_UNORM because the surface offers no BGRA format);
//  5. the BC1-BC5 fallback for devices without BC (substitute uncompressed images, decode on the CPU at submit).

#include "bc_decode.h"
#include "vk_limits_table.h"

// ---------------------------------------------------------------------------------------------------------------
// device limits (full dump) for the layout validation
static VkPhysicalDeviceProperties g_props; static volatile int g_have_props;
static VkPhysicalDeviceDescriptorIndexingProperties g_didx; static volatile int g_have_didx;

static void log_limits(VkPhysicalDevice p) {
  PFN_vkGetPhysicalDeviceProperties gp = (PFN_vkGetPhysicalDeviceProperties)vkfn("vkGetPhysicalDeviceProperties");
  PFN_vkGetPhysicalDeviceProperties2 gp2 = (PFN_vkGetPhysicalDeviceProperties2)vkfn("vkGetPhysicalDeviceProperties2");
  if (gp) { memset(&g_props, 0, sizeof g_props); gp(p, &g_props); g_have_props = 1; }
  if (gp2) {
    VkPhysicalDeviceProperties2 p2; memset(&p2, 0, sizeof p2); memset(&g_didx, 0, sizeof g_didx);
    g_didx.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES;
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2; p2.pNext = &g_didx;
    gp2(p, &p2); g_have_didx = 1;
  }
  if (!g_have_props) return;
  char b[1000]; size_t k = 0; int line = 0; b[0] = 0;
  const VkPhysicalDeviceLimits* l = &g_props.limits; const VkPhysicalDeviceDescriptorIndexingProperties* d = &g_didx;
#define LIM_VAL_U32(o, n, p) snprintf(o, n, "%u", *(const uint32_t*)(p))
#define LIM_VAL_I32(o, n, p) snprintf(o, n, "%d", *(const int32_t*)(p))
#define LIM_VAL_F32(o, n, p) snprintf(o, n, "%g", (double)*(const float*)(p))
#define LIM_VAL_U64(o, n, p) snprintf(o, n, "%llu", (unsigned long long)*(const uint64_t*)(p))
#define LIM_VAL_SZ(o, n, p) snprintf(o, n, "%zu", *(const size_t*)(p))
#define LIM_EMIT(s, field, kind, cnt) do { \
    for (int _i = 0; _i < (cnt); _i++) { \
      if (k > 860) { vk_log("limits %d: %s", ++line, b); k = 0; b[0] = 0; } \
      const void* _p = (const char*)&((s)->field) + _i * (sizeof((s)->field) / (cnt)); \
      char _n[64]; if ((cnt) > 1) snprintf(_n, sizeof _n, "%s[%d]", #field, _i); else snprintf(_n, sizeof _n, "%s", #field); \
      k += snprintf(b + k, sizeof b - k, "%s%s=", k ? " " : "", _n); if (k >= sizeof b) k = sizeof b - 1; \
      k += LIM_VAL_##kind(b + k, sizeof b - k, _p); if (k >= sizeof b) k = sizeof b - 1; \
    } } while (0);
#define LIM_L(var, field, kind, cnt) LIM_EMIT(l, field, kind, cnt)
#define LIM_D(var, field, kind, cnt) LIM_EMIT(d, field, kind, cnt)
  MK9_LIMITS_FIELDS(LIM_L)
  if (k) { vk_log("limits %d: %s", ++line, b); k = 0; b[0] = 0; }
  if (g_have_didx) { MK9_DESCIDX_FIELDS(LIM_D) if (k) vk_log("limits %d (descriptor indexing): %s", ++line, b); }
  else vk_log("descriptor indexing limits: vkGetPhysicalDeviceProperties2 not available");
#undef LIM_L
#undef LIM_D
#undef LIM_EMIT
}

// ---------------------------------------------------------------------------------------------------------------
// 3. descriptor set layouts and pipeline layouts: read-only logging and validation
enum { DC_SAMPLER, DC_UBO, DC_SSBO, DC_SAMPLED, DC_STORAGE_IMG, DC_INPUT, DC_N };
static const char* kDcName[DC_N] = { "samplers", "uniform buffers", "storage buffers", "sampled images", "storage images", "input attachments" };
static const VkShaderStageFlagBits kStage[6] = { VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
  VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, VK_SHADER_STAGE_GEOMETRY_BIT, VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_COMPUTE_BIT };
static const char* kStageName[6] = { "vertex", "tess-control", "tess-eval", "geometry", "fragment", "compute" };

typedef struct {
  uint32_t flags, nbind;
  int uab;                       // VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT
  int push;                      // VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR
  uint32_t stage[6][DC_N];       // descriptors per stage per class
  uint32_t total[DC_N];          // descriptors per class (each binding counted once)
  uint32_t ubo_dyn, ssbo_dyn;
} DslInfo;

static pthread_mutex_t g_dsl_mu = PTHREAD_MUTEX_INITIALIZER;
static HMap g_dsl;  // VkDescriptorSetLayout -> DslInfo*

static int dc_of(VkDescriptorType t, int* second) {
  *second = -1;
  switch (t) {
    case VK_DESCRIPTOR_TYPE_SAMPLER: return DC_SAMPLER;
    case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: *second = DC_SAMPLED; return DC_SAMPLER;
    case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE: case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: return DC_SAMPLED;
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: return DC_STORAGE_IMG;
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC: return DC_UBO;
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC: return DC_SSBO;
    case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT: return DC_INPUT;
    default: return -1;
  }
}
static const char* dtype_name(VkDescriptorType t) {
  switch ((int)t) {
    case 0: return "SAMPLER"; case 1: return "COMBINED_IMAGE_SAMPLER"; case 2: return "SAMPLED_IMAGE"; case 3: return "STORAGE_IMAGE";
    case 4: return "UNIFORM_TEXEL_BUFFER"; case 5: return "STORAGE_TEXEL_BUFFER"; case 6: return "UNIFORM_BUFFER"; case 7: return "STORAGE_BUFFER";
    case 8: return "UNIFORM_BUFFER_DYNAMIC"; case 9: return "STORAGE_BUFFER_DYNAMIC"; case 10: return "INPUT_ATTACHMENT";
    case 1000138000: return "INLINE_UNIFORM_BLOCK"; case 1000150000: return "ACCELERATION_STRUCTURE_KHR"; case 1000351000: return "MUTABLE_EXT";
    default: return "?";
  }
}
static void pnext_list(const void* pn, char* out, size_t cap) {
  size_t k = 0; out[0] = 0;
  for (const VkBaseInStructure* b = (const VkBaseInStructure*)pn; b && k + 16 < cap; b = b->pNext)
    k += snprintf(out + k, cap - k, "%s%d", k ? "," : "", (int)b->sType);
  if (!k) snprintf(out, cap, "none");
}

// Pure: summarises a create info (for validation). Returns 0, or -1 when the create info itself is malformed (logged).
static int dsl_summarise(const VkDescriptorSetLayoutCreateInfo* ci, DslInfo* d, int log) {
  memset(d, 0, sizeof *d);
  d->flags = ci->flags; d->nbind = ci->bindingCount;
  d->uab = (ci->flags & VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT) != 0;
  d->push = (ci->flags & 0x1 /* PUSH_DESCRIPTOR_BIT_KHR */) != 0;
  if (ci->bindingCount && !ci->pBindings) { if (log) vk_log("VIOLATION vkCreateDescriptorSetLayout: bindingCount %u with pBindings NULL", ci->bindingCount); return -1; }
  for (uint32_t i = 0; i < ci->bindingCount; i++) {
    const VkDescriptorSetLayoutBinding* b = &ci->pBindings[i]; int second; int c = dc_of(b->descriptorType, &second);
    if (c < 0) continue;
    for (int pass = 0; pass < 2; pass++) {
      int cc = pass ? second : c; if (cc < 0) continue;
      d->total[cc] += b->descriptorCount;
      for (int s = 0; s < 6; s++) if (b->stageFlags & kStage[s]) d->stage[s][cc] += b->descriptorCount;
    }
    if (b->descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC) d->ubo_dyn += b->descriptorCount;
    if (b->descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC) d->ssbo_dyn += b->descriptorCount;
  }
  return 0;
}

static PFN_vkCreateDescriptorSetLayout g_real_dsl;
static PFN_vkDestroyDescriptorSetLayout g_real_dsl_destroy;
static volatile int g_dsl_logged;
static VKAPI_ATTR VkResult VKAPI_CALL dsl_hook(VkDevice dev, const VkDescriptorSetLayoutCreateInfo* in, const VkAllocationCallbacks* a, VkDescriptorSetLayout* out) {
  VKB("vkCreateDescriptorSetLayout");
  char who[160]; caller_of(__builtin_return_address(0), who, sizeof who);
  int log = __sync_fetch_and_add(&g_dsl_logged, 1) < 400;
  DslInfo d; int bad = 0;
  if (!in) { vk_log("VIOLATION vkCreateDescriptorSetLayout from %s: pCreateInfo NULL", who); return g_real_dsl(dev, in, a, out); }
  if (in->sType != VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO) { vk_log("VIOLATION vkCreateDescriptorSetLayout: sType %d", (int)in->sType); bad++; }
  if (dsl_summarise(in, &d, 1)) bad++;
  const VkDescriptorSetLayoutBindingFlagsCreateInfo* bf = NULL;
  for (const VkBaseInStructure* b = (const VkBaseInStructure*)in->pNext; b; b = b->pNext)
    if (b->sType == VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO) bf = (const VkDescriptorSetLayoutBindingFlagsCreateInfo*)b;
  if (log) {
    char pn[120]; pnext_list(in->pNext, pn, sizeof pn);
    vk_log("vkCreateDescriptorSetLayout from %s: flags 0x%x%s%s, %u bindings, pNext [%s]%s", who, (unsigned)in->flags,
           d.uab ? " (UPDATE_AFTER_BIND_POOL)" : "", d.push ? " (PUSH_DESCRIPTOR)" : "", in->bindingCount, pn,
           bf ? "" : " (no binding flags)");
    for (uint32_t i = 0; in->pBindings && i < in->bindingCount && i < 64; i++) {
      const VkDescriptorSetLayoutBinding* b = &in->pBindings[i]; char bfs[16] = "";
      if (bf && i < bf->bindingCount && bf->pBindingFlags) snprintf(bfs, sizeof bfs, "0x%x", (unsigned)bf->pBindingFlags[i]);
      vk_log("  binding %u: %s (%d) x%u, stages 0x%x, immutable samplers %p%s%s", b->binding, dtype_name(b->descriptorType),
             (int)b->descriptorType, b->descriptorCount, (unsigned)b->stageFlags, (const void*)b->pImmutableSamplers,
             (bf && i < bf->bindingCount && bf->pBindingFlags) ? ", binding flags " : "", bfs);
    }
  }
  if (bf && bf->bindingCount && bf->bindingCount != in->bindingCount) { vk_log("VIOLATION vkCreateDescriptorSetLayout: binding flags count %u != bindingCount %u", bf->bindingCount, in->bindingCount); bad++; }
  for (uint32_t i = 0; in->pBindings && i < in->bindingCount; i++)
    for (uint32_t j = i + 1; j < in->bindingCount; j++)
      if (in->pBindings[i].binding == in->pBindings[j].binding) { vk_log("VIOLATION vkCreateDescriptorSetLayout: binding number %u used twice", in->pBindings[i].binding); bad++; }
  VkResult r = g_real_dsl(dev, in, a, out);
  if (log || r != VK_SUCCESS || bad) vk_log("vkCreateDescriptorSetLayout -> %d, layout %p%s", (int)r, out ? (void*)*out : NULL, bad ? " (create info had violations, passed unchanged)" : "");
  if (r == VK_SUCCESS && out && *out) {
    DslInfo* rec = (DslInfo*)malloc(sizeof *rec);
    if (rec) { *rec = d; pthread_mutex_lock(&g_dsl_mu); free(hm_get(&g_dsl, HK(*out))); hm_put(&g_dsl, HK(*out), rec); pthread_mutex_unlock(&g_dsl_mu); }
  }
  return r;
}
static VKAPI_ATTR void VKAPI_CALL dsl_destroy_hook(VkDevice dev, VkDescriptorSetLayout l, const VkAllocationCallbacks* a) {
  VKB("vkDestroyDescriptorSetLayout");
  pthread_mutex_lock(&g_dsl_mu); free(hm_del(&g_dsl, HK(l))); pthread_mutex_unlock(&g_dsl_mu);
  g_real_dsl_destroy(dev, l, a);
}

typedef struct { uint32_t maxSets, maxPush; uint32_t stage[DC_N + 1], stage_uab[DC_N + 1]; uint32_t set[DC_N], set_uab[DC_N];
                 uint32_t ubo_dyn, ssbo_dyn, ubo_dyn_uab, ssbo_dyn_uab; int have_uab; } LayoutLimits;
static void layout_limits_from_device(LayoutLimits* L) {
  const VkPhysicalDeviceLimits* l = &g_props.limits; const VkPhysicalDeviceDescriptorIndexingProperties* d = &g_didx;
  memset(L, 0, sizeof *L);
  L->maxSets = l->maxBoundDescriptorSets; L->maxPush = l->maxPushConstantsSize;
  L->stage[DC_SAMPLER] = l->maxPerStageDescriptorSamplers; L->stage[DC_UBO] = l->maxPerStageDescriptorUniformBuffers;
  L->stage[DC_SSBO] = l->maxPerStageDescriptorStorageBuffers; L->stage[DC_SAMPLED] = l->maxPerStageDescriptorSampledImages;
  L->stage[DC_STORAGE_IMG] = l->maxPerStageDescriptorStorageImages; L->stage[DC_INPUT] = l->maxPerStageDescriptorInputAttachments;
  L->stage[DC_N] = l->maxPerStageResources;
  L->set[DC_SAMPLER] = l->maxDescriptorSetSamplers; L->set[DC_UBO] = l->maxDescriptorSetUniformBuffers; L->set[DC_SSBO] = l->maxDescriptorSetStorageBuffers;
  L->set[DC_SAMPLED] = l->maxDescriptorSetSampledImages; L->set[DC_STORAGE_IMG] = l->maxDescriptorSetStorageImages; L->set[DC_INPUT] = l->maxDescriptorSetInputAttachments;
  L->ubo_dyn = l->maxDescriptorSetUniformBuffersDynamic; L->ssbo_dyn = l->maxDescriptorSetStorageBuffersDynamic;
  if (g_have_didx) {
    L->have_uab = 1;
    L->stage_uab[DC_SAMPLER] = d->maxPerStageDescriptorUpdateAfterBindSamplers; L->stage_uab[DC_UBO] = d->maxPerStageDescriptorUpdateAfterBindUniformBuffers;
    L->stage_uab[DC_SSBO] = d->maxPerStageDescriptorUpdateAfterBindStorageBuffers; L->stage_uab[DC_SAMPLED] = d->maxPerStageDescriptorUpdateAfterBindSampledImages;
    L->stage_uab[DC_STORAGE_IMG] = d->maxPerStageDescriptorUpdateAfterBindStorageImages; L->stage_uab[DC_INPUT] = d->maxPerStageDescriptorUpdateAfterBindInputAttachments;
    L->stage_uab[DC_N] = d->maxPerStageUpdateAfterBindResources;
    L->set_uab[DC_SAMPLER] = d->maxDescriptorSetUpdateAfterBindSamplers; L->set_uab[DC_UBO] = d->maxDescriptorSetUpdateAfterBindUniformBuffers;
    L->set_uab[DC_SSBO] = d->maxDescriptorSetUpdateAfterBindStorageBuffers; L->set_uab[DC_SAMPLED] = d->maxDescriptorSetUpdateAfterBindSampledImages;
    L->set_uab[DC_STORAGE_IMG] = d->maxDescriptorSetUpdateAfterBindStorageImages; L->set_uab[DC_INPUT] = d->maxDescriptorSetUpdateAfterBindInputAttachments;
    L->ubo_dyn_uab = d->maxDescriptorSetUpdateAfterBindUniformBuffersDynamic; L->ssbo_dyn_uab = d->maxDescriptorSetUpdateAfterBindStorageBuffersDynamic;
  }
}

// Pure validation of a pipeline layout create info against limits L, given the summaries of its set layouts
// (infos[i] NULL = unknown handle). Writes one line per violation through 'report' and returns the count.
typedef void (*ReportFn)(const char* line);
static int validate_pipeline_layout(const VkPipelineLayoutCreateInfo* ci, const DslInfo* const* infos, const LayoutLimits* L, ReportFn report) {
  int n = 0; char t[300];
#define V(...) do { snprintf(t, sizeof t, __VA_ARGS__); report(t); n++; } while (0)
  if (ci->sType != VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO) V("sType is %d, not 30 (PIPELINE_LAYOUT_CREATE_INFO)", (int)ci->sType);
  if (ci->flags & ~(VkPipelineLayoutCreateFlags)0x2) V("flags 0x%x has unknown bits", (unsigned)ci->flags);
  if (ci->flags & 0x2) V("flags has INDEPENDENT_SETS_BIT_EXT (needs VK_EXT_graphics_pipeline_library, not enabled by the game)");
  if (L->maxSets && ci->setLayoutCount > L->maxSets)
    V("setLayoutCount %u > maxBoundDescriptorSets %u (VUID-VkPipelineLayoutCreateInfo-setLayoutCount-00286)", ci->setLayoutCount, L->maxSets);
  if (ci->setLayoutCount && !ci->pSetLayouts) V("setLayoutCount %u with pSetLayouts NULL", ci->setLayoutCount);
  for (uint32_t i = 0; ci->pSetLayouts && i < ci->setLayoutCount; i++) {
    if (!ci->pSetLayouts[i]) V("pSetLayouts[%u] is VK_NULL_HANDLE (only allowed with INDEPENDENT_SETS, VUID-06561)", i);
    else if (!infos[i]) V("pSetLayouts[%u] = %p was not created through the guard (unknown or destroyed layout)", i, (void*)ci->pSetLayouts[i]);
    else if (infos[i]->push) { for (uint32_t j = 0; j < i; j++) if (infos[j] && infos[j]->push) V("two push descriptor set layouts (%u and %u)", j, i); }
  }
  if (ci->pushConstantRangeCount && !ci->pPushConstantRanges) V("pushConstantRangeCount %u with pPushConstantRanges NULL", ci->pushConstantRangeCount);
  for (uint32_t i = 0; ci->pPushConstantRanges && i < ci->pushConstantRangeCount; i++) {
    const VkPushConstantRange* r = &ci->pPushConstantRanges[i];
    if (r->offset % 4) V("push constant range %u: offset %u not a multiple of 4", i, r->offset);
    if (r->size % 4 || !r->size) V("push constant range %u: size %u not a positive multiple of 4", i, r->size);
    if (L->maxPush && (r->offset >= L->maxPush || r->size > L->maxPush - (r->offset < L->maxPush ? r->offset : L->maxPush)))
      V("push constant range %u: offset %u + size %u > maxPushConstantsSize %u", i, r->offset, r->size, L->maxPush);
    if (!r->stageFlags) V("push constant range %u: stageFlags 0", i);
    for (uint32_t j = 0; j < i; j++) if (ci->pPushConstantRanges[j].stageFlags & r->stageFlags)
      V("push constant ranges %u and %u share stages 0x%x (VUID-00292)", j, i, (unsigned)(ci->pPushConstantRanges[j].stageFlags & r->stageFlags));
  }
  // descriptor totals
  uint32_t st[6][DC_N + 1], st_all[6][DC_N + 1], tot[DC_N], tot_all[DC_N], dynu = 0, dyns = 0, dynu_all = 0, dyns_all = 0; int any_uab = 0;
  memset(st, 0, sizeof st); memset(st_all, 0, sizeof st_all); memset(tot, 0, sizeof tot); memset(tot_all, 0, sizeof tot_all);
  for (uint32_t i = 0; ci->pSetLayouts && i < ci->setLayoutCount; i++) {
    const DslInfo* d = infos[i]; if (!d) continue; any_uab |= d->uab;
    for (int c = 0; c < DC_N; c++) {
      tot_all[c] += d->total[c]; if (!d->uab) tot[c] += d->total[c];
      for (int s = 0; s < 6; s++) { st_all[s][c] += d->stage[s][c]; if (!d->uab) st[s][c] += d->stage[s][c]; }
    }
    dynu_all += d->ubo_dyn; dyns_all += d->ssbo_dyn; if (!d->uab) { dynu += d->ubo_dyn; dyns += d->ssbo_dyn; }
  }
  for (int s = 0; s < 6; s++) {
    st[s][DC_N] = st[s][DC_UBO] + st[s][DC_SSBO] + st[s][DC_SAMPLED] + st[s][DC_STORAGE_IMG] + st[s][DC_INPUT];
    st_all[s][DC_N] = st_all[s][DC_UBO] + st_all[s][DC_SSBO] + st_all[s][DC_SAMPLED] + st_all[s][DC_STORAGE_IMG] + st_all[s][DC_INPUT];
    for (int c = 0; c <= DC_N; c++) {
      const char* cn = c == DC_N ? "resources" : kDcName[c];
      if (L->stage[c] && st[s][c] > L->stage[c]) V("%s stage: %u %s in non-update-after-bind set layouts > maxPerStage%s %u", kStageName[s], st[s][c], cn, c == DC_N ? "Resources" : "Descriptor*", L->stage[c]);
      if (any_uab && L->have_uab && L->stage_uab[c] && st_all[s][c] > L->stage_uab[c]) V("%s stage: %u %s in all set layouts > maxPerStage*UpdateAfterBind %u", kStageName[s], st_all[s][c], cn, L->stage_uab[c]);
    }
  }
  for (int c = 0; c < DC_N; c++) {
    if (L->set[c] && tot[c] > L->set[c]) V("layout: %u %s in non-update-after-bind set layouts > maxDescriptorSet* %u", tot[c], kDcName[c], L->set[c]);
    if (any_uab && L->have_uab && L->set_uab[c] && tot_all[c] > L->set_uab[c]) V("layout: %u %s in all set layouts > maxDescriptorSetUpdateAfterBind* %u", tot_all[c], kDcName[c], L->set_uab[c]);
  }
  if (L->ubo_dyn && dynu > L->ubo_dyn) V("layout: %u dynamic uniform buffers > maxDescriptorSetUniformBuffersDynamic %u", dynu, L->ubo_dyn);
  if (L->ssbo_dyn && dyns > L->ssbo_dyn) V("layout: %u dynamic storage buffers > maxDescriptorSetStorageBuffersDynamic %u", dyns, L->ssbo_dyn);
  if (any_uab && L->have_uab && L->ubo_dyn_uab && dynu_all > L->ubo_dyn_uab) V("layout: %u dynamic uniform buffers > maxDescriptorSetUpdateAfterBindUniformBuffersDynamic %u", dynu_all, L->ubo_dyn_uab);
  if (any_uab && L->have_uab && L->ssbo_dyn_uab && dyns_all > L->ssbo_dyn_uab) V("layout: %u dynamic storage buffers > maxDescriptorSetUpdateAfterBindStorageBuffersDynamic %u", dyns_all, L->ssbo_dyn_uab);
#undef V
  return n;
}

static void report_violation(const char* line) { vk_log("VIOLATION vkCreatePipelineLayout: %s", line); }
static PFN_vkCreatePipelineLayout g_real_pl;
static volatile int g_pl_calls;
static VKAPI_ATTR VkResult VKAPI_CALL pl_hook(VkDevice dev, const VkPipelineLayoutCreateInfo* in, const VkAllocationCallbacks* a, VkPipelineLayout* out) {
  VKB("vkCreatePipelineLayout");
  char who[160]; caller_of(__builtin_return_address(0), who, sizeof who);
  int idx = __sync_fetch_and_add(&g_pl_calls, 1);
  if (!in) { vk_log("VIOLATION vkCreatePipelineLayout #%d from %s: pCreateInfo NULL", idx, who); return g_real_pl(dev, in, a, out); }
  char pn[120]; pnext_list(in->pNext, pn, sizeof pn);
  vk_log("vkCreatePipelineLayout #%d from %s: sType %d, pNext [%s], flags 0x%x, setLayoutCount %u, pSetLayouts %p, pushConstantRangeCount %u, "
         "pPushConstantRanges %p, pAllocator %p, out %p", idx, who, (int)in->sType, pn, (unsigned)in->flags, in->setLayoutCount,
         (const void*)in->pSetLayouts, in->pushConstantRangeCount, (const void*)in->pPushConstantRanges, (const void*)a, (void*)out);
  uint32_t ns = in->pSetLayouts ? in->setLayoutCount : 0; if (ns > 64) ns = 64;
  DslInfo copies[64]; const DslInfo* infos[64]; memset(infos, 0, sizeof infos);
  pthread_mutex_lock(&g_dsl_mu);
  for (uint32_t i = 0; i < ns; i++) { DslInfo* d = (DslInfo*)hm_get(&g_dsl, HK(in->pSetLayouts[i])); if (d) { copies[i] = *d; infos[i] = &copies[i]; } }
  pthread_mutex_unlock(&g_dsl_mu);
  for (uint32_t i = 0; i < ns; i++) {
    const DslInfo* d = infos[i];
    if (!d) { vk_log("  set %u: layout %p (unknown to the guard)", i, (void*)in->pSetLayouts[i]); continue; }
    char sb[400]; size_t k = 0; sb[0] = 0;
    for (int c = 0; c < DC_N; c++) if (d->total[c]) k += snprintf(sb + k, sizeof sb - k > 0 ? sizeof sb - k : 0, "%s%u %s", k ? ", " : "", d->total[c], kDcName[c]);
    vk_log("  set %u: layout %p, flags 0x%x%s, %u bindings: %s%s", i, (void*)in->pSetLayouts[i], d->flags, d->uab ? " (UAB pool)" : "", d->nbind,
           sb[0] ? sb : "no descriptors", d->ubo_dyn ? " (dynamic UBOs)" : "");
  }
  for (uint32_t i = 0; in->pPushConstantRanges && i < in->pushConstantRangeCount && i < 32; i++)
    vk_log("  push constant range %u: offset %u, size %u, stages 0x%x", i, in->pPushConstantRanges[i].offset, in->pPushConstantRanges[i].size,
           (unsigned)in->pPushConstantRanges[i].stageFlags);
  int nv = 0;
  if (g_have_props) {
    LayoutLimits L; layout_limits_from_device(&L);
    if (in->setLayoutCount > 64 && in->pSetLayouts) { vk_log("VIOLATION vkCreatePipelineLayout: setLayoutCount %u (only the first 64 checked)", in->setLayoutCount); nv++; }
    VkPipelineLayoutCreateInfo view = *in; view.setLayoutCount = in->pSetLayouts ? ns : in->setLayoutCount;
    nv += validate_pipeline_layout(&view, infos, &L, report_violation);
  } else vk_log("  (no device limits recorded: layout not validated)");
  if (nv) vk_log("vkCreatePipelineLayout #%d: %d violation(s) above; calling the driver with the create info UNCHANGED (read-only by request). "
                 "On Mali a setLayoutCount over maxBoundDescriptorSets overruns the driver's stack (run 4: stack corruption, SIGABRT)", idx, nv);
  VkResult r = g_real_pl(dev, in, a, out);
  vk_log("vkCreatePipelineLayout #%d -> %d, layout %p", idx, (int)r, out ? (void*)*out : NULL);
  return r;
}

// ---------------------------------------------------------------------------------------------------------------
// 4. BGRA8 render targets on a surface without BGRA: the game's swapchain render passes (plume: the swap chain
// textures keep the requested format, B8G8R8A8_UNORM, video.cpp kSwapChainFormat) and every other BGRA8 render
// target get the RGBA8 format of the swapchain, so attachments, views, framebuffers and pipelines all agree.
// Rendering writes logical components, so what reaches the screen keeps its colours; only raw byte copies out of
// such an image (frame capture readback, present.cpp kCaptureFormat) see R and B exchanged.
static volatile int g_alias_logged;
static VkFormat bgra_alias(VkFormat f) {
  VkFormat sc = g_sc_fmt;
  if (!sc || g_surface_has_bgra || (sc != VK_FORMAT_R8G8B8A8_UNORM && sc != VK_FORMAT_R8G8B8A8_SRGB)) return f;
  if (f == VK_FORMAT_B8G8R8A8_UNORM) return VK_FORMAT_R8G8B8A8_UNORM;
  if (f == VK_FORMAT_B8G8R8A8_SRGB) return VK_FORMAT_R8G8B8A8_SRGB;
  return f;
}

// ---------------------------------------------------------------------------------------------------------------
// 5. BC fallback
// Images: BC1-BC5 created on a device whose optimal tiling has no SAMPLED_IMAGE for that format are created in an
// uncompressed format instead (vkGetPhysicalDeviceFormatProperties + textureCompressionBC checked first). Views of
// them get the matching format. vkCmdCopyBufferToImage(2) into them is recorded from a guard-owned host-visible
// staging buffer; the BC blocks are decoded into it at vkQueueSubmit(2) (host writes to the game's mapped upload
// buffer must be complete by then: Vulkan's host-write ordering at submit), so a command buffer submitted again
// decodes again, as the original copy would read again. Staging buffers live until the command buffer is begun again,
// reset, freed, or its pool reset / destroyed (the app may not do any of these while the work is pending).
typedef struct { VkFormat sub; BcKind kind; } BcMap;
static BcMap bc_map(VkFormat f) {
  BcMap m = { VK_FORMAT_UNDEFINED, BCK_NONE };
  switch ((int)f) {
    case VK_FORMAT_BC1_RGB_UNORM_BLOCK: m.sub = VK_FORMAT_R8G8_UNORM; m.kind = BCK_BC1_RGB; break;      // k_CTX1 (transcoded to BC1 RGB)
    case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: m.sub = VK_FORMAT_R8G8B8A8_UNORM; m.kind = BCK_BC1_RGBA; break;
    case VK_FORMAT_BC1_RGBA_SRGB_BLOCK: m.sub = VK_FORMAT_R8G8B8A8_SRGB; m.kind = BCK_BC1_RGBA; break;
    case VK_FORMAT_BC2_UNORM_BLOCK: m.sub = VK_FORMAT_R8G8B8A8_UNORM; m.kind = BCK_BC2; break;
    case VK_FORMAT_BC2_SRGB_BLOCK: m.sub = VK_FORMAT_R8G8B8A8_SRGB; m.kind = BCK_BC2; break;
    case VK_FORMAT_BC3_UNORM_BLOCK: m.sub = VK_FORMAT_R8G8B8A8_UNORM; m.kind = BCK_BC3; break;
    case VK_FORMAT_BC3_SRGB_BLOCK: m.sub = VK_FORMAT_R8G8B8A8_SRGB; m.kind = BCK_BC3; break;
    case VK_FORMAT_BC4_UNORM_BLOCK: m.sub = VK_FORMAT_R8_UNORM; m.kind = BCK_BC4; break;
    case VK_FORMAT_BC5_UNORM_BLOCK: m.sub = VK_FORMAT_R8G8_UNORM; m.kind = BCK_BC5; break;
    default: break;  // BC1_RGB_SRGB, BC4/5 SNORM, BC6H, BC7: not handled (logged)
  }
  return m;
}

static pthread_mutex_t g_bc_mu = PTHREAD_MUTEX_INITIALIZER;
typedef struct { VkFormat orig, sub; BcKind kind; VkDevice dev; uint32_t w, h, d, mips, layers; } BcImage;
typedef struct { VkDeviceMemory mem; VkDeviceSize off; } BufRec;
typedef struct { VkDevice dev; VkDeviceSize size; uint32_t type; void* map; VkDeviceSize map_off, map_size; } MemRec;
typedef struct BcPending {
  struct BcPending* next;
  VkBuffer src; BcKind kind; uint32_t nreg; VkBufferImageCopy* reg;  // the game's regions
  VkDeviceSize* dec_off;                                              // where each region's texels go in staging
  VkDevice dev; VkBuffer staging; VkDeviceMemory staging_mem; uint8_t* staging_map; VkDeviceSize staging_size;
} BcPending;
typedef struct { VkCommandPool pool; VkDevice dev; BcPending* pend; VkCommandBuffer* secs; uint32_t nsecs, capsecs; } CbRec;
static HMap g_bcimg, g_bufs, g_mems, g_cbs;
static volatile int g_bc_images, g_bc_copies, g_bc_decodes, g_bc_errors;
static VkFormatFeatureFlags g_fmt_cache[200]; static unsigned char g_fmt_cached[200];

static struct {
  PFN_vkCreateBuffer create_buffer; PFN_vkDestroyBuffer destroy_buffer; PFN_vkGetBufferMemoryRequirements reqs;
  PFN_vkAllocateMemory alloc; PFN_vkFreeMemory free_mem; PFN_vkBindBufferMemory bind; PFN_vkMapMemory map; PFN_vkUnmapMemory unmap;
} g_bcfn;
static PFN_vkCmdCopyBufferToImage g_real_copy_b2i;
static PFN_vkCmdCopyBufferToImage2 g_real_copy_b2i2;
static PFN_vkBindBufferMemory g_real_bind_buf;
static PFN_vkBindBufferMemory2 g_real_bind_buf2;
static PFN_vkDestroyBuffer g_real_destroy_buf;
static PFN_vkMapMemory g_real_map;
static PFN_vkUnmapMemory g_real_unmap;
static PFN_vkFreeMemory g_real_free_mem;
static PFN_vkAllocateCommandBuffers g_real_alloc_cb;
static PFN_vkFreeCommandBuffers g_real_free_cb;
static PFN_vkBeginCommandBuffer g_real_begin_cb;
static PFN_vkResetCommandBuffer g_real_reset_cb;
static PFN_vkResetCommandPool g_real_reset_pool;
static PFN_vkDestroyCommandPool g_real_destroy_pool;
static PFN_vkCmdExecuteCommands g_real_exec_cmds;
static PFN_vkQueueSubmit2 g_real_submit2;
static PFN_vkCmdCopyImage g_real_copy_img;
static PFN_vkCmdCopyImageToBuffer g_real_copy_i2b;

static int bc_fns(VkDevice dev) {
  if (g_bcfn.map) return 1;
  if (!g_real_gdpa || !dev) return 0;
  g_bcfn.create_buffer = (PFN_vkCreateBuffer)g_real_gdpa(dev, "vkCreateBuffer");
  g_bcfn.destroy_buffer = (PFN_vkDestroyBuffer)g_real_gdpa(dev, "vkDestroyBuffer");
  g_bcfn.reqs = (PFN_vkGetBufferMemoryRequirements)g_real_gdpa(dev, "vkGetBufferMemoryRequirements");
  g_bcfn.alloc = (PFN_vkAllocateMemory)g_real_gdpa(dev, "vkAllocateMemory");
  g_bcfn.free_mem = (PFN_vkFreeMemory)g_real_gdpa(dev, "vkFreeMemory");
  g_bcfn.bind = (PFN_vkBindBufferMemory)g_real_gdpa(dev, "vkBindBufferMemory");
  g_bcfn.unmap = (PFN_vkUnmapMemory)g_real_gdpa(dev, "vkUnmapMemory");
  g_bcfn.map = (PFN_vkMapMemory)g_real_gdpa(dev, "vkMapMemory");
  return g_bcfn.create_buffer && g_bcfn.destroy_buffer && g_bcfn.reqs && g_bcfn.alloc && g_bcfn.free_mem && g_bcfn.bind && g_bcfn.unmap && g_bcfn.map;
}

// 1 when the device can sample this BC format (optimal tiling); checked once per format.
static int bc_supported(VkPhysicalDevice p, VkFormat f) {
  int i = (int)f; if (i < 0 || i >= 200) return 1;
  if (!g_fmt_cached[i]) { g_fmt_cache[i] = p ? opt_features(p, f) : 0; g_fmt_cached[i] = 1;
    vk_log("BC: format %d optimal tiling features 0x%x, textureCompressionBC %d", i, (unsigned)g_fmt_cache[i], g_bc_ok); }
  return g_bc_ok && (g_fmt_cache[i] & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);
}

static void pend_free(BcPending* p) {
  while (p) {
    BcPending* n = p->next;
    if (p->staging_map && g_bcfn.unmap) g_bcfn.unmap(p->dev, p->staging_mem);
    if (p->staging && g_bcfn.destroy_buffer) g_bcfn.destroy_buffer(p->dev, p->staging, NULL);
    if (p->staging_mem && g_bcfn.free_mem) g_bcfn.free_mem(p->dev, p->staging_mem, NULL);
    free(p->reg); free(p->dec_off); free(p); p = n;
  }
}
// with g_bc_mu held
static void cb_clear(CbRec* c) { if (!c) return; pend_free(c->pend); c->pend = NULL; c->nsecs = 0; }
static CbRec* cb_get(VkCommandBuffer cb, int create) {
  CbRec* c = (CbRec*)hm_get(&g_cbs, HK(cb));
  if (!c && create) { c = (CbRec*)calloc(1, sizeof *c); if (c && hm_put(&g_cbs, HK(cb), c)) { free(c); c = NULL; } }
  return c;
}

static int host_coherent_type(uint32_t bits) {
  if (!g_have_mem) return -1;
  const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  for (uint32_t i = 0; i < g_mem.memoryTypeCount; i++) if ((bits & (1u << i)) && (g_mem.memoryTypes[i].propertyFlags & want) == want) return (int)i;
  return -1;
}

// Decoded size of a region (tightly packed texels).
static VkDeviceSize region_out_bytes(BcKind k, const VkBufferImageCopy* r) {
  return (VkDeviceSize)r->imageExtent.width * r->imageExtent.height * (r->imageExtent.depth ? r->imageExtent.depth : 1) *
         (r->imageSubresource.layerCount ? r->imageSubresource.layerCount : 1) * bc_out_bpp(k);
}

// Builds a pending decode (staging buffer) for regions into a BC image. NULL on failure (logged).
static BcPending* bc_make_pending(VkDevice dev, VkBuffer src, BcKind kind, uint32_t n, const VkBufferImageCopy* regions) {
  if (!bc_fns(dev)) { vk_log("BC ERROR: device functions for the staging buffer not available"); return NULL; }
  BcPending* p = (BcPending*)calloc(1, sizeof *p); if (!p) return NULL;
  p->reg = (VkBufferImageCopy*)malloc(n * sizeof *p->reg); p->dec_off = (VkDeviceSize*)malloc(n * sizeof *p->dec_off);
  if (!p->reg || !p->dec_off) { pend_free(p); return NULL; }
  memcpy(p->reg, regions, n * sizeof *regions); p->nreg = n; p->src = src; p->kind = kind; p->dev = dev;
  VkDeviceSize total = 0;
  for (uint32_t i = 0; i < n; i++) { p->dec_off[i] = total; total += (region_out_bytes(kind, &regions[i]) + 15) & ~(VkDeviceSize)15; }
  if (!total) total = 16;
  VkBufferCreateInfo bi; memset(&bi, 0, sizeof bi); bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO; bi.size = total;
  bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  VkResult r = g_bcfn.create_buffer(dev, &bi, NULL, &p->staging);
  if (r != VK_SUCCESS) { vk_log("BC ERROR: staging vkCreateBuffer(%llu) -> %d", (unsigned long long)total, (int)r); p->staging = VK_NULL_HANDLE; pend_free(p); return NULL; }
  VkMemoryRequirements mr; g_bcfn.reqs(dev, p->staging, &mr);
  int type = host_coherent_type(mr.memoryTypeBits);
  if (type < 0) { vk_log("BC ERROR: no host-visible coherent memory type for the staging buffer (bits 0x%x)", mr.memoryTypeBits); pend_free(p); return NULL; }
  VkMemoryAllocateInfo ai; memset(&ai, 0, sizeof ai); ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO; ai.allocationSize = mr.size; ai.memoryTypeIndex = (uint32_t)type;
  r = g_bcfn.alloc(dev, &ai, NULL, &p->staging_mem);
  if (r != VK_SUCCESS) { vk_log("BC ERROR: staging vkAllocateMemory(%llu) -> %d", (unsigned long long)mr.size, (int)r); p->staging_mem = VK_NULL_HANDLE; pend_free(p); return NULL; }
  r = g_bcfn.bind(dev, p->staging, p->staging_mem, 0);
  if (r == VK_SUCCESS) r = g_bcfn.map(dev, p->staging_mem, 0, VK_WHOLE_SIZE, 0, (void**)&p->staging_map);
  if (r != VK_SUCCESS) { vk_log("BC ERROR: staging bind/map -> %d", (int)r); p->staging_map = NULL; pend_free(p); return NULL; }
  memset(p->staging_map, 0, (size_t)total);
  p->staging_size = total;
  return p;
}

// The replacement regions: from staging, tightly packed.
static void bc_regions(const BcPending* p, VkBufferImageCopy* out) {
  for (uint32_t i = 0; i < p->nreg; i++) { out[i] = p->reg[i]; out[i].bufferOffset = p->dec_off[i]; out[i].bufferRowLength = 0; out[i].bufferImageHeight = 0; }
}

// Decodes one pending copy from the game's buffer into staging. With g_bc_mu held.
static void bc_decode_pending(BcPending* p) {
  BufRec* b = (BufRec*)hm_get(&g_bufs, HK(p->src));
  MemRec* m = b ? (MemRec*)hm_get(&g_mems, HK(b->mem)) : NULL;
  if (!b || !m) { if (__sync_fetch_and_add(&g_bc_errors, 1) < 20) vk_log("BC ERROR: source buffer %p %s: texture left blank", (void*)p->src, b ? "memory unknown" : "not bound through the guard"); return; }
  if (g_have_mem && m->type < g_mem.memoryTypeCount && !(g_mem.memoryTypes[m->type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
    if (__sync_fetch_and_add(&g_bc_errors, 1) < 20) vk_log("BC ERROR: source buffer %p is in device-only memory (type %u): cannot read it on the CPU, texture left blank", (void*)p->src, m->type);
    return;
  }
  uint8_t* base; VkDeviceSize base_off, base_size; int mapped_here = 0;
  if (m->map) { base = (uint8_t*)m->map; base_off = m->map_off; base_size = m->map_size; }
  else {
    void* v = NULL; VkResult r = g_bcfn.map ? g_bcfn.map(m->dev, b->mem, 0, VK_WHOLE_SIZE, 0, &v) : VK_ERROR_MEMORY_MAP_FAILED;
    if (r != VK_SUCCESS || !v) { if (__sync_fetch_and_add(&g_bc_errors, 1) < 20) vk_log("BC ERROR: vkMapMemory of the source memory -> %d", (int)r); return; }
    base = (uint8_t*)v; base_off = 0; base_size = m->size; mapped_here = 1;
  }
  uint32_t bb = bc_block_bytes(p->kind), bpp = bc_out_bpp(p->kind);
  for (uint32_t i = 0; i < p->nreg; i++) {
    const VkBufferImageCopy* r = &p->reg[i];
    uint32_t w = r->imageExtent.width, h = r->imageExtent.height, d = r->imageExtent.depth ? r->imageExtent.depth : 1;
    uint32_t layers = r->imageSubresource.layerCount ? r->imageSubresource.layerCount : 1;
    uint32_t row_texels = r->bufferRowLength ? r->bufferRowLength : w, img_rows = r->bufferImageHeight ? r->bufferImageHeight : h;
    uint32_t row_blocks = (row_texels + 3) / 4, col_blocks = (img_rows + 3) / 4;
    VkDeviceSize slice = (VkDeviceSize)row_blocks * col_blocks * bb;
    VkDeviceSize start = b->off + r->bufferOffset;  // in the memory object
    for (uint32_t s = 0; s < layers * d; s++) {
      VkDeviceSize at = start + s * slice; uint8_t* dst = p->staging_map + p->dec_off[i] + (VkDeviceSize)s * w * h * bpp;
      if (at < base_off || at >= base_off + base_size) {
        if (__sync_fetch_and_add(&g_bc_errors, 1) < 20) vk_log("BC ERROR: region %u slice %u at memory offset %llu is outside the mapped range [%llu, +%llu)", i, s,
                                                         (unsigned long long)at, (unsigned long long)base_off, (unsigned long long)base_size);
        continue;
      }
      size_t avail = (size_t)(base_off + base_size - at);
      if (bc_decode_rect(p->kind, base + (at - base_off), avail, row_blocks, w, h, dst, (size_t)w * bpp) && __sync_fetch_and_add(&g_bc_errors, 1) < 20)
        vk_log("BC ERROR: region %u slice %u runs past the mapped memory: the missing blocks are left blank", i, s);
    }
  }
  if (mapped_here) g_bcfn.unmap(m->dev, b->mem);
  if (__sync_fetch_and_add(&g_bc_decodes, 1) < 20)
    vk_log("BC: decoded %u region(s) of kind %d from buffer %p into staging (%llu bytes)", p->nreg, (int)p->kind, (void*)p->src, (unsigned long long)p->staging_size);
}

static void bc_process_cb(VkCommandBuffer cb, int depth) {
  CbRec* c = cb_get(cb, 0); if (!c) return;
  for (BcPending* p = c->pend; p; p = p->next) bc_decode_pending(p);
  if (depth < 2) for (uint32_t i = 0; i < c->nsecs; i++) bc_process_cb(c->secs[i], depth + 1);
}
static int g_bc_any;  // any BC image substituted so far (fast path for the hot hooks)

static VKAPI_ATTR void VKAPI_CALL copy_b2i_hook(VkCommandBuffer cb, VkBuffer src, VkImage dst, VkImageLayout layout, uint32_t n, const VkBufferImageCopy* regions) {
  VKB("vkCmdCopyBufferToImage");
  if (!g_bc_any || !n || !regions) { g_real_copy_b2i(cb, src, dst, layout, n, regions); return; }
  pthread_mutex_lock(&g_bc_mu);
  BcImage* bi = (BcImage*)hm_get(&g_bcimg, HK(dst));
  if (!bi) { pthread_mutex_unlock(&g_bc_mu); g_real_copy_b2i(cb, src, dst, layout, n, regions); return; }
  BcPending* p = bc_make_pending(bi->dev, src, bi->kind, n, regions);
  if (!p) {
    pthread_mutex_unlock(&g_bc_mu);
    if (__sync_fetch_and_add(&g_bc_errors, 1) < 20) vk_log("BC ERROR: copy into BC image %p NOT recorded (no staging buffer): the texture stays blank", (void*)dst);
    return;
  }
  CbRec* c = cb_get(cb, 1);
  if (!c) { pend_free(p); pthread_mutex_unlock(&g_bc_mu); return; }
  if (!c->dev) c->dev = bi->dev;
  p->next = c->pend; c->pend = p;
  VkBufferImageCopy* nr = (VkBufferImageCopy*)malloc(n * sizeof *nr);
  if (nr) bc_regions(p, nr);
  int k = __sync_fetch_and_add(&g_bc_copies, 1);
  pthread_mutex_unlock(&g_bc_mu);
  if (k < 20) vk_log("BC: copy into image %p (%d -> %d, %u regions, first %ux%u) recorded from staging %p; decoded at submit", (void*)dst,
                     (int)bi->orig, (int)bi->sub, n, regions[0].imageExtent.width, regions[0].imageExtent.height, (void*)p->staging);
  if (nr) { g_real_copy_b2i(cb, p->staging, dst, layout, n, nr); free(nr); }
}

static VKAPI_ATTR void VKAPI_CALL copy_b2i2_hook(VkCommandBuffer cb, const VkCopyBufferToImageInfo2* info) {
  VKB("vkCmdCopyBufferToImage2");
  if (!g_bc_any || !info || !info->regionCount) { g_real_copy_b2i2(cb, info); return; }
  pthread_mutex_lock(&g_bc_mu);
  BcImage* bi = (BcImage*)hm_get(&g_bcimg, HK(info->dstImage));
  if (!bi) { pthread_mutex_unlock(&g_bc_mu); g_real_copy_b2i2(cb, info); return; }
  uint32_t n = info->regionCount;
  VkBufferImageCopy* v1 = (VkBufferImageCopy*)malloc(n * sizeof *v1);
  VkBufferImageCopy2* v2 = (VkBufferImageCopy2*)malloc(n * sizeof *v2);
  BcPending* p = NULL;
  if (v1 && v2) {
    for (uint32_t i = 0; i < n; i++) {
      const VkBufferImageCopy2* r = &info->pRegions[i];
      v1[i].bufferOffset = r->bufferOffset; v1[i].bufferRowLength = r->bufferRowLength; v1[i].bufferImageHeight = r->bufferImageHeight;
      v1[i].imageSubresource = r->imageSubresource; v1[i].imageOffset = r->imageOffset; v1[i].imageExtent = r->imageExtent;
    }
    p = bc_make_pending(bi->dev, info->srcBuffer, bi->kind, n, v1);
  }
  CbRec* c = p ? cb_get(cb, 1) : NULL;
  if (!p || !c) {
    if (p) pend_free(p);
    pthread_mutex_unlock(&g_bc_mu); free(v1); free(v2);
    if (__sync_fetch_and_add(&g_bc_errors, 1) < 20) vk_log("BC ERROR: copy2 into BC image %p NOT recorded: the texture stays blank", (void*)info->dstImage);
    return;
  }
  if (!c->dev) c->dev = bi->dev;
  p->next = c->pend; c->pend = p;
  for (uint32_t i = 0; i < n; i++) { v2[i] = info->pRegions[i]; v2[i].bufferOffset = p->dec_off[i]; v2[i].bufferRowLength = 0; v2[i].bufferImageHeight = 0; }
  VkCopyBufferToImageInfo2 ni = *info; ni.srcBuffer = p->staging; ni.pRegions = v2;
  pthread_mutex_unlock(&g_bc_mu);
  if (__sync_fetch_and_add(&g_bc_copies, 1) < 20) vk_log("BC: copy2 into image %p recorded from staging %p; decoded at submit", (void*)info->dstImage, (void*)p->staging);
  g_real_copy_b2i2(cb, &ni);
  free(v1); free(v2);
}

static VKAPI_ATTR void VKAPI_CALL copy_img_hook(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageCopy* r) {
  VKB("vkCmdCopyImage");
  if (g_bc_any) {
    pthread_mutex_lock(&g_bc_mu); int hit = hm_get(&g_bcimg, HK(s)) || hm_get(&g_bcimg, HK(d)); pthread_mutex_unlock(&g_bc_mu);
    if (hit && once(150)) vk_log("WARN BC: vkCmdCopyImage with a substituted BC image (texel sizes now differ from the game's view; logged once)");
  }
  g_real_copy_img(cb, s, sl, d, dl, n, r);
}
static VKAPI_ATTR void VKAPI_CALL copy_i2b_hook(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkBuffer d, uint32_t n, const VkBufferImageCopy* r) {
  VKB("vkCmdCopyImageToBuffer");
  if (g_bc_any) {
    pthread_mutex_lock(&g_bc_mu); int hit = hm_get(&g_bcimg, HK(s)) != NULL; pthread_mutex_unlock(&g_bc_mu);
    if (hit && once(151)) vk_log("WARN BC: vkCmdCopyImageToBuffer from a substituted BC image (the game gets uncompressed texels; logged once)");
  }
  g_real_copy_i2b(cb, s, sl, d, n, r);
}

static VKAPI_ATTR VkResult VKAPI_CALL bind_buf_hook(VkDevice dev, VkBuffer b, VkDeviceMemory m, VkDeviceSize off) {
  VKB("vkBindBufferMemory");
  VkResult r = g_real_bind_buf(dev, b, m, off);
  if (r == VK_SUCCESS) { BufRec* rec = (BufRec*)malloc(sizeof *rec);
    if (rec) { rec->mem = m; rec->off = off; pthread_mutex_lock(&g_bc_mu); free(hm_get(&g_bufs, HK(b))); hm_put(&g_bufs, HK(b), rec); pthread_mutex_unlock(&g_bc_mu); } }
  return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL bind_buf2_hook(VkDevice dev, uint32_t n, const VkBindBufferMemoryInfo* infos) {
  VKB("vkBindBufferMemory2");
  VkResult r = g_real_bind_buf2(dev, n, infos);
  if (r == VK_SUCCESS && infos) {
    pthread_mutex_lock(&g_bc_mu);
    for (uint32_t i = 0; i < n; i++) { BufRec* rec = (BufRec*)malloc(sizeof *rec);
      if (rec) { rec->mem = infos[i].memory; rec->off = infos[i].memoryOffset; free(hm_get(&g_bufs, HK(infos[i].buffer))); hm_put(&g_bufs, HK(infos[i].buffer), rec); } }
    pthread_mutex_unlock(&g_bc_mu);
  }
  return r;
}
static VKAPI_ATTR void VKAPI_CALL destroy_buf_hook(VkDevice dev, VkBuffer b, const VkAllocationCallbacks* a) {
  VKB("vkDestroyBuffer");
  pthread_mutex_lock(&g_bc_mu); free(hm_del(&g_bufs, HK(b))); pthread_mutex_unlock(&g_bc_mu);
  g_real_destroy_buf(dev, b, a);
}
static void mem_record(VkDevice dev, VkDeviceMemory m, VkDeviceSize size, uint32_t type) {
  MemRec* rec = (MemRec*)calloc(1, sizeof *rec); if (!rec) return;
  rec->dev = dev; rec->size = size; rec->type = type;
  pthread_mutex_lock(&g_bc_mu); free(hm_get(&g_mems, HK(m))); hm_put(&g_mems, HK(m), rec); pthread_mutex_unlock(&g_bc_mu);
}
static VKAPI_ATTR VkResult VKAPI_CALL map_hook(VkDevice dev, VkDeviceMemory m, VkDeviceSize off, VkDeviceSize size, VkMemoryMapFlags f, void** pp) {
  VKB("vkMapMemory");
  VkResult r = g_real_map(dev, m, off, size, f, pp);
  if (r == VK_SUCCESS && pp && *pp) {
    pthread_mutex_lock(&g_bc_mu);
    MemRec* rec = (MemRec*)hm_get(&g_mems, HK(m));
    if (rec) { rec->map = *pp; rec->map_off = off; rec->map_size = size == VK_WHOLE_SIZE ? (rec->size > off ? rec->size - off : 0) : size; }
    pthread_mutex_unlock(&g_bc_mu);
  }
  return r;
}
static VKAPI_ATTR void VKAPI_CALL unmap_hook(VkDevice dev, VkDeviceMemory m) {
  VKB("vkUnmapMemory");
  pthread_mutex_lock(&g_bc_mu); MemRec* rec = (MemRec*)hm_get(&g_mems, HK(m)); if (rec) { rec->map = NULL; rec->map_off = rec->map_size = 0; } pthread_mutex_unlock(&g_bc_mu);
  g_real_unmap(dev, m);
}
static VKAPI_ATTR void VKAPI_CALL free_mem_hook(VkDevice dev, VkDeviceMemory m, const VkAllocationCallbacks* a) {
  VKB("vkFreeMemory");
  pthread_mutex_lock(&g_bc_mu); free(hm_del(&g_mems, HK(m))); pthread_mutex_unlock(&g_bc_mu);
  g_real_free_mem(dev, m, a);
}

static VKAPI_ATTR VkResult VKAPI_CALL alloc_cb_hook(VkDevice dev, const VkCommandBufferAllocateInfo* ai, VkCommandBuffer* out) {
  VKB("vkAllocateCommandBuffers");
  VkResult r = g_real_alloc_cb(dev, ai, out);
  if (r == VK_SUCCESS && ai && out) {
    pthread_mutex_lock(&g_bc_mu);
    for (uint32_t i = 0; i < ai->commandBufferCount; i++) { CbRec* c = cb_get(out[i], 1); if (c) { cb_clear(c); c->pool = ai->commandPool; c->dev = dev; } }
    pthread_mutex_unlock(&g_bc_mu);
  }
  return r;
}
static VKAPI_ATTR void VKAPI_CALL free_cb_hook(VkDevice dev, VkCommandPool pool, uint32_t n, const VkCommandBuffer* cbs) {
  VKB("vkFreeCommandBuffers");
  if (cbs) { pthread_mutex_lock(&g_bc_mu);
    for (uint32_t i = 0; i < n; i++) { CbRec* c = (CbRec*)hm_del(&g_cbs, HK(cbs[i])); if (c) { cb_clear(c); free(c->secs); free(c); } }
    pthread_mutex_unlock(&g_bc_mu); }
  g_real_free_cb(dev, pool, n, cbs);
}
static VKAPI_ATTR VkResult VKAPI_CALL begin_cb_hook(VkCommandBuffer cb, const VkCommandBufferBeginInfo* bi) {
  VKB("vkBeginCommandBuffer");
  if (g_bc_any) { pthread_mutex_lock(&g_bc_mu); cb_clear(cb_get(cb, 0)); pthread_mutex_unlock(&g_bc_mu); }
  return g_real_begin_cb(cb, bi);
}
static VKAPI_ATTR VkResult VKAPI_CALL reset_cb_hook(VkCommandBuffer cb, VkCommandBufferResetFlags f) {
  VKB("vkResetCommandBuffer");
  if (g_bc_any) { pthread_mutex_lock(&g_bc_mu); cb_clear(cb_get(cb, 0)); pthread_mutex_unlock(&g_bc_mu); }
  return g_real_reset_cb(cb, f);
}
static void pool_clear(VkCommandPool pool, int forget) {
  pthread_mutex_lock(&g_bc_mu);
  for (size_t i = 0; i < g_cbs.cap; i++) {
    if (!g_cbs.k[i]) continue; CbRec* c = (CbRec*)g_cbs.v[i];
    if (c && c->pool == pool) { cb_clear(c); if (forget) { uint64_t k = g_cbs.k[i]; hm_del(&g_cbs, k); free(c->secs); free(c); i = (size_t)-1; } }
  }
  pthread_mutex_unlock(&g_bc_mu);
}
static VKAPI_ATTR VkResult VKAPI_CALL reset_pool_hook(VkDevice dev, VkCommandPool pool, VkCommandPoolResetFlags f) {
  VKB("vkResetCommandPool");
  if (g_bc_any) pool_clear(pool, 0);
  return g_real_reset_pool(dev, pool, f);
}
static VKAPI_ATTR void VKAPI_CALL destroy_pool_hook(VkDevice dev, VkCommandPool pool, const VkAllocationCallbacks* a) {
  VKB("vkDestroyCommandPool");
  pool_clear(pool, 1);
  g_real_destroy_pool(dev, pool, a);
}
static VKAPI_ATTR void VKAPI_CALL exec_cmds_hook(VkCommandBuffer cb, uint32_t n, const VkCommandBuffer* secs) {
  VKB("vkCmdExecuteCommands");
  if (g_bc_any && secs && n) {
    pthread_mutex_lock(&g_bc_mu);
    CbRec* c = cb_get(cb, 1);
    if (c) {
      if (c->nsecs + n > c->capsecs) { uint32_t cap = (c->nsecs + n) * 2; VkCommandBuffer* s = (VkCommandBuffer*)realloc(c->secs, cap * sizeof *s); if (s) { c->secs = s; c->capsecs = cap; } }
      for (uint32_t i = 0; i < n && c->nsecs < c->capsecs; i++) c->secs[c->nsecs++] = secs[i];
    }
    pthread_mutex_unlock(&g_bc_mu);
  }
  g_real_exec_cmds(cb, n, secs);
}
static void bc_before_submit(uint32_t n, const VkSubmitInfo* s) {
  if (!g_bc_any || !s) return;
  pthread_mutex_lock(&g_bc_mu);
  for (uint32_t i = 0; i < n; i++) for (uint32_t j = 0; j < s[i].commandBufferCount; j++) bc_process_cb(s[i].pCommandBuffers[j], 0);
  pthread_mutex_unlock(&g_bc_mu);
}
static VKAPI_ATTR VkResult VKAPI_CALL submit2_hook(VkQueue q, uint32_t n, const VkSubmitInfo2* s, VkFence f) {
  VKB("vkQueueSubmit2");
  if (g_bc_any && s) {
    pthread_mutex_lock(&g_bc_mu);
    for (uint32_t i = 0; i < n; i++) for (uint32_t j = 0; j < s[i].commandBufferInfoCount; j++) bc_process_cb(s[i].pCommandBufferInfos[j].commandBuffer, 0);
    pthread_mutex_unlock(&g_bc_mu);
  }
  VkResult r = g_real_submit2(q, n, s, f);
  if (frame_log(C_SUB, r)) vk_log("vkQueueSubmit2 #%d x%u -> %d", g_calls[C_SUB], n, (int)r);
  return r;
}

// ---------------------------------------------------------------------------------------------------------------
// validation layer (tester toggle): VK_LAYER_KHRONOS_validation from the APK's lib dir, messages -> stages.log/logcat
static volatile int g_val_msgs;
static VKAPI_ATTR VkBool32 VKAPI_CALL val_cb(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT type,
                                            const VkDebugUtilsMessengerCallbackDataEXT* d, void* user) {
  (void)user;
  int k = __sync_fetch_and_add(&g_val_msgs, 1);
  const char* s = sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? "ERROR" : sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT ? "WARN" :
                  sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT ? "INFO" : "VERBOSE";
  char line[2048];
  snprintf(line, sizeof line, "VAL #%d %s type 0x%x id 0x%x %s: %s (last vk call: %s)", k, s, (unsigned)type, d ? (unsigned)d->messageIdNumber : 0u,
           d && d->pMessageIdName ? d->pMessageIdName : "-", d && d->pMessage ? d->pMessage : "-", g_vkb_any ? g_vkb_any : "-");
  log_write_fn w = real_write(); if (w) w(sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? ANDROID_LOG_ERROR : ANDROID_LOG_WARN, TAG, line);
  // stages.log: every message up to 20000 (no fsync per line), then a count every 1000 (logcat keeps getting all).
  if (g_stages_log[0] && (k < 20000 || k % 1000 == 0)) {
    int fd = open(g_stages_log, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    if (fd >= 0) { Out o; o.fd = fd; o.n = 0; o_s(&o, "vk: "); if (k >= 20000) o_s(&o, "(stages.log keeps every 1000th message from here; logcat has all) ");
      o_s(&o, line); o_s(&o, "\n"); o_flush(&o); if (sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) fsync(fd); close(fd); }
  }
  return VK_FALSE;
}

static PFN_vkCreateInstance g_real_create_instance;
static VKAPI_ATTR VkResult VKAPI_CALL create_instance_hook(const VkInstanceCreateInfo* in, const VkAllocationCallbacks* a, VkInstance* inst) {
  VKB("vkCreateInstance");
  if (!in) return g_real_create_instance(in, a, inst);
  {
    char lb[600]; size_t k = 0; lb[0] = 0;
    for (uint32_t i = 0; i < in->enabledExtensionCount && k + 60 < sizeof lb; i++) k += snprintf(lb + k, sizeof lb - k, "%s%s", k ? "," : "", in->ppEnabledExtensionNames[i]);
    vk_log("vkCreateInstance: API 0x%x, %u layers, extensions [%s], validation layer toggle %s", in->pApplicationInfo ? in->pApplicationInfo->apiVersion : 0,
           in->enabledLayerCount, lb, g_validation ? "ON" : "off");
  }
  if (!g_validation) { VkResult r = g_real_create_instance(in, a, inst); vk_log("vkCreateInstance -> %d", (int)r); return r; }
  static const char* kLayer = "VK_LAYER_KHRONOS_validation";
  PFN_vkEnumerateInstanceLayerProperties el = (PFN_vkEnumerateInstanceLayerProperties)(g_real_gipa ? g_real_gipa(NULL, "vkEnumerateInstanceLayerProperties") : NULL);
  PFN_vkEnumerateInstanceExtensionProperties ee = (PFN_vkEnumerateInstanceExtensionProperties)(g_real_gipa ? g_real_gipa(NULL, "vkEnumerateInstanceExtensionProperties") : NULL);
  int have_layer = 0, have_du = 0; uint32_t n = 0;
  if (el && el(&n, NULL) == VK_SUCCESS && n) {
    VkLayerProperties* lp = (VkLayerProperties*)calloc(n, sizeof *lp);
    if (lp && el(&n, lp) == VK_SUCCESS) for (uint32_t i = 0; i < n; i++) if (!strcmp(lp[i].layerName, kLayer)) { have_layer = 1; vk_log("validation: %s found, spec 0x%x impl %u", kLayer, lp[i].specVersion, lp[i].implementationVersion); }
    free(lp);
  }
  if (!have_layer) { vk_log("validation: %s NOT found (expected libVkLayer_khronos_validation.so in the app's native library dir); instance created without it", kLayer);
    VkResult r = g_real_create_instance(in, a, inst); vk_log("vkCreateInstance -> %d", (int)r); return r; }
  for (int pass = 0; pass < 2 && !have_du; pass++) {
    n = 0; const char* ln = pass ? kLayer : NULL;
    if (ee && ee(ln, &n, NULL) == VK_SUCCESS && n) {
      VkExtensionProperties* ep = (VkExtensionProperties*)calloc(n, sizeof *ep);
      if (ep && ee(ln, &n, ep) == VK_SUCCESS) for (uint32_t i = 0; i < n; i++) if (!strcmp(ep[i].extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) have_du = 1;
      free(ep);
    }
  }
  const char** layers = (const char**)calloc(in->enabledLayerCount + 1, sizeof *layers);
  const char** exts = (const char**)calloc(in->enabledExtensionCount + 1, sizeof *exts);
  if (!layers || !exts) { free(layers); free(exts); return g_real_create_instance(in, a, inst); }
  uint32_t nl = 0, nx = 0; int had_l = 0, had_x = 0;
  for (uint32_t i = 0; i < in->enabledLayerCount; i++) { layers[nl++] = in->ppEnabledLayerNames[i]; if (!strcmp(in->ppEnabledLayerNames[i], kLayer)) had_l = 1; }
  for (uint32_t i = 0; i < in->enabledExtensionCount; i++) { exts[nx++] = in->ppEnabledExtensionNames[i]; if (!strcmp(in->ppEnabledExtensionNames[i], VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) had_x = 1; }
  if (!had_l) layers[nl++] = kLayer;
  if (!had_x && have_du) exts[nx++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
  VkDebugUtilsMessengerCreateInfoEXT dci; memset(&dci, 0, sizeof dci);
  dci.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT; dci.pNext = in->pNext;
  dci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
  dci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
  dci.pfnUserCallback = val_cb;
  VkInstanceCreateInfo ci = *in; ci.enabledLayerCount = nl; ci.ppEnabledLayerNames = layers; ci.enabledExtensionCount = nx; ci.ppEnabledExtensionNames = exts;
  if (have_du) ci.pNext = &dci;  // prepended to the game's chain (the game's structs are not modified)
  VkResult r = g_real_create_instance(&ci, a, inst);
  vk_log("validation: vkCreateInstance with %s%s -> %d", kLayer, have_du ? " + VK_EXT_debug_utils" : " (no VK_EXT_debug_utils: messages go to the layer's own logcat output)", (int)r);
  if (r != VK_SUCCESS) { r = g_real_create_instance(in, a, inst); vk_log("validation: retried without the layer -> %d", (int)r); }
  else if (have_du && inst && *inst) {
    PFN_vkCreateDebugUtilsMessengerEXT cm = (PFN_vkCreateDebugUtilsMessengerEXT)g_real_gipa(*inst, "vkCreateDebugUtilsMessengerEXT");
    VkDebugUtilsMessengerEXT msgr = VK_NULL_HANDLE; dci.pNext = NULL;
    VkResult mr = cm ? cm(*inst, &dci, NULL, &msgr) : VK_ERROR_EXTENSION_NOT_PRESENT;
    vk_log("validation: debug messenger -> %d (kept for the life of the instance)", (int)mr);
  }
  free(layers); free(exts);
  return r;
}
