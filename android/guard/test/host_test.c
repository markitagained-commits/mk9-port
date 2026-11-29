// Host test of the guard wrappers (aarch64 Linux / glibc; fake real Vulkan entry points, a forked SIGSEGV test).
// cc -I test/fake -I ../../app/thirdparty/plume/contrib/Vulkan-Headers/include -I $JAVA_HOME/include -I $JAVA_HOME/include/linux test/host_test.c -ldl -lpthread
#include "../mk9guard.c"
#include <assert.h>
#include <sys/wait.h>
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } else printf("ok   %s\n", #c); } while (0)

static VkSurfaceFormatKHR kList[] = {{43,0},{37,0},{4,0},{97,0},{64,0},{23,0},{29,0}};
static VKAPI_ATTR VkResult VKAPI_CALL fake_formats(VkPhysicalDevice p, VkSurfaceKHR s, uint32_t* c, VkSurfaceFormatKHR* o) {
  (void)p; (void)s; uint32_t n = 7; if (!o) { *c = n; return VK_SUCCESS; } uint32_t k = *c < n ? *c : n; memcpy(o, kList, k * sizeof *o); *c = k; return k < n ? VK_INCOMPLETE : VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL fake_formats2(VkPhysicalDevice p, const VkPhysicalDeviceSurfaceInfo2KHR* i, uint32_t* c, VkSurfaceFormat2KHR* o) {
  (void)p; (void)i; uint32_t n = 7; if (!o) { *c = n; return VK_SUCCESS; } uint32_t k = *c < n ? *c : n; for (uint32_t j = 0; j < k; j++) o[j].surfaceFormat = kList[j]; *c = k; return k < n ? VK_INCOMPLETE : VK_SUCCESS; }
static VkSwapchainCreateInfoKHR g_seen_sc;
static VKAPI_ATTR VkResult VKAPI_CALL fake_sc(VkDevice d, const VkSwapchainCreateInfoKHR* ci, const VkAllocationCallbacks* a, VkSwapchainKHR* sc) { (void)d; (void)a; g_seen_sc = *ci; *sc = (VkSwapchainKHR)0x5c; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL fake_caps(VkPhysicalDevice p, VkSurfaceKHR s, VkSurfaceCapabilitiesKHR* c) { (void)p; (void)s; memset(c, 0, sizeof *c);
  c->currentExtent.width = 2340; c->currentExtent.height = 1080; c->minImageExtent.width = c->minImageExtent.height = 1; c->maxImageExtent.width = c->maxImageExtent.height = 4096;
  c->minImageCount = 4; c->maxImageCount = 64; c->supportedUsageFlags = 0x9f; c->supportedCompositeAlpha = 8; c->supportedTransforms = 0x1ff; c->currentTransform = 2; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL fake_imgs(VkDevice d, VkSwapchainKHR s, uint32_t* c, VkImage* o) { (void)d; (void)s; if (!o) { *c = 3; return VK_SUCCESS; } for (uint32_t i = 0; i < 3 && i < *c; i++) o[i] = (VkImage)(uintptr_t)(0x100 + i); *c = 3; return VK_SUCCESS; }
static VkFormat g_view_fmt;
static VKAPI_ATTR VkResult VKAPI_CALL fake_view(VkDevice d, const VkImageViewCreateInfo* ci, const VkAllocationCallbacks* a, VkImageView* v) { (void)d; (void)a; g_view_fmt = ci->format; *v = (VkImageView)1; return VK_SUCCESS; }
static VkFormat g_rp_fmt[4];
static VKAPI_ATTR VkResult VKAPI_CALL fake_rp(VkDevice d, const VkRenderPassCreateInfo* ci, const VkAllocationCallbacks* a, VkRenderPass* r) { (void)d; (void)a; for (uint32_t i = 0; i < ci->attachmentCount; i++) g_rp_fmt[i] = ci->pAttachments[i].format; *r = (VkRenderPass)1; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL fake_rp2(VkDevice d, const VkRenderPassCreateInfo2* ci, const VkAllocationCallbacks* a, VkRenderPass* r) { (void)d; (void)a; for (uint32_t i = 0; i < ci->attachmentCount; i++) g_rp_fmt[i] = ci->pAttachments[i].format; *r = (VkRenderPass)1; return VK_SUCCESS; }
static size_t g_pc_size;
static VKAPI_ATTR VkResult VKAPI_CALL fake_pc(VkDevice d, const VkPipelineCacheCreateInfo* ci, const VkAllocationCallbacks* a, VkPipelineCache* p) { (void)d; (void)a; g_pc_size = ci->initialDataSize; *p = (VkPipelineCache)1; return VK_SUCCESS; }

static struct sigaction g_game_saved; static volatile int g_game_calls; static int g_mode; static char* g_page;
static void game_handler(int sig, siginfo_t* i, void* c) { (void)i; (void)c; g_game_calls++;
  if (g_mode == 1) { sigaction_hook(sig, &g_game_saved, NULL); return; }               // gives up like the SDK
  mprotect(g_page, 4096, PROT_READ | PROT_WRITE); }                                 // handles it (guest memory)

static void sig_test(int mode) {
  pid_t pid = fork();
  if (!pid) {
    g_mode = mode;
    snprintf(g_logs, sizeof g_logs, "/tmp/mk9t"); mkdir(g_logs, 0775);
    snprintf(g_tomb_path, sizeof g_tomb_path, "%s/tombstone_guard.txt", g_logs); unlink(g_tomb_path);
    snprintf(g_stages_log, sizeof g_stages_log, "%s/stages.log", g_logs);
    clock_gettime(CLOCK_MONOTONIC, &g_start);
    { Dl_info d; if (dladdr((void*)memcpy, &d)) g_libc_base = (uintptr_t)d.dli_fbase; }
    for (unsigned i = 0; i < sizeof kSigs / sizeof kSigs[0]; i++) { struct sigaction sa; memset(&sa, 0, sizeof sa);
      sa.sa_sigaction = guard_handler; sa.sa_flags = SA_SIGINFO | SA_ONSTACK; sigfillset(&sa.sa_mask); sigdelset(&sa.sa_mask, SIGSEGV);
      sigaction(kSigs[i], &sa, &g_prev[kSigs[i]]); }
    struct sigaction ga; memset(&ga, 0, sizeof ga); ga.sa_sigaction = game_handler; ga.sa_flags = SA_SIGINFO;
    sigaction_hook(SIGSEGV, &ga, &g_game_saved);       // the game installs its handler through the hooked import
    struct sigaction cur; sigaction(SIGSEGV, NULL, &cur);
    if (cur.sa_sigaction != guard_handler) _exit(40);  // guard must stay first
    g_page = mmap(NULL, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    g_page[1] = 7;                                       // fault
    if (g_mode == 2) { struct stat st; _exit(g_game_calls == 1 && stat(g_tomb_path, &st) != 0 ? 0 : 41); }
    _exit(42);
  }
  int st = 0; waitpid(pid, &st, 0);
  char tomb[300] = ""; read_file("/tmp/mk9t/tombstone_guard.txt", tomb, sizeof tomb);
  if (mode == 1) { CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV); CHECK(strstr(tomb, "MK9 CRASH: SIGSEGV") != NULL); printf("     tombstone: %.140s\n", tomb); }
  else { CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0); }
}

#include "build4_tests.inc"

int main(void) {
  snprintf(g_stages_log, sizeof g_stages_log, "/tmp/mk9t_stages.log"); unlink(g_stages_log); clock_gettime(CLOCK_MONOTONIC, &g_start);
  g_real_formats = fake_formats; g_real_caps = fake_caps;
  VkPhysicalDevice P = (VkPhysicalDevice)0x77; VkSurfaceKHR S = (VkSurfaceKHR)0x88; VkDevice D = (VkDevice)0x99;
  uint32_t n = 0; CHECK(formats_hook(P, S, &n, NULL) == VK_SUCCESS && n == 7);
  VkSurfaceFormatKHR o[7]; CHECK(formats_hook(P, S, &n, o) == VK_SUCCESS && o[0].format == 37 && o[1].format == 43);
  n = 2; CHECK(formats_hook(P, S, &n, o) == VK_INCOMPLETE && n == 2);
  g_real_formats2 = fake_formats2; VkPhysicalDeviceSurfaceInfo2KHR si = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR, NULL, S };
  VkSurfaceFormat2KHR o2[7]; n = 0; CHECK(formats2_hook(P, &si, &n, NULL) == VK_SUCCESS && n == 7);
  for (int i = 0; i < 7; i++) { o2[i].sType = VK_STRUCTURE_TYPE_SURFACE_FORMAT_2_KHR; o2[i].pNext = NULL; }
  CHECK(formats2_hook(P, &si, &n, o2) == VK_SUCCESS && o2[0].surfaceFormat.format == 37);
  g_devs[0].dev = D; g_devs[0].phys = P; g_real_create_swapchain = fake_sc;
  VkSwapchainCreateInfoKHR sc = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR }; sc.surface = S; sc.imageFormat = 0; sc.imageExtent.width = 2340; sc.imageExtent.height = 1080;
  sc.imageUsage = 0x16; sc.compositeAlpha = 8; sc.preTransform = 1; sc.minImageCount = 4; sc.imageArrayLayers = 1;
  VkSwapchainKHR h; CHECK(swapchain_hook(D, &sc, NULL, &h) == VK_SUCCESS && g_seen_sc.imageFormat == 37 && g_sc_fmt == 37);
  g_real_sc_images = fake_imgs; VkImage im[3]; n = 3; CHECK(sc_images_hook(D, h, &n, im) == VK_SUCCESS && n == 3);
  g_real_create_view = fake_view; VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO }; VkImageView v;
  vi.image = im[1]; vi.format = 0; create_view_hook(D, &vi, NULL, &v); CHECK(g_view_fmt == 37);
  vi.image = (VkImage)0x999; vi.format = 0; create_view_hook(D, &vi, NULL, &v); CHECK(g_view_fmt == 0);
  vi.image = im[0]; vi.format = 44; create_view_hook(D, &vi, NULL, &v); CHECK(g_view_fmt == 37);  // build 4: BGRA8 view of the RGBA8 swapchain -> 37
  vi.image = im[0]; vi.format = 97; create_view_hook(D, &vi, NULL, &v); CHECK(g_view_fmt == 97);  // other formats untouched
  g_depth_sub = VK_FORMAT_D32_SFLOAT_S8_UINT; g_real_rp = fake_rp;
  VkAttachmentDescription at[2]; memset(at, 0, sizeof at); at[0].format = 0; at[0].finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR; at[1].format = VK_FORMAT_D24_UNORM_S8_UINT;
  VkAttachmentReference cr = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}, dr = {1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
  VkSubpassDescription sp; memset(&sp, 0, sizeof sp); sp.colorAttachmentCount = 1; sp.pColorAttachments = &cr; sp.pDepthStencilAttachment = &dr;
  VkRenderPassCreateInfo rp = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO }; rp.attachmentCount = 2; rp.pAttachments = at; rp.subpassCount = 1; rp.pSubpasses = &sp;
  VkRenderPass r; rp_hook(D, &rp, NULL, &r); CHECK(g_rp_fmt[0] == 37 && g_rp_fmt[1] == VK_FORMAT_D32_SFLOAT_S8_UINT); CHECK(at[0].format == 0);
  g_real_rp2 = fake_rp2; VkAttachmentDescription2 a2[1]; memset(a2, 0, sizeof a2); a2[0].sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2; a2[0].format = 0;
  VkSubpassDescription2 sp2; memset(&sp2, 0, sizeof sp2); VkRenderPassCreateInfo2 rp2 = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2 }; rp2.attachmentCount = 1; rp2.pAttachments = a2; rp2.subpassCount = 1; rp2.pSubpasses = &sp2;
  g_rp_fmt[0] = 99; rp2_hook(D, &rp2, NULL, &r); CHECK(g_rp_fmt[0] == 37);
  g_real_pc = fake_pc; uint8_t blob[64]; memset(blob, 0, sizeof blob); VkPipelineCacheCreateInfo pc = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO }; pc.initialDataSize = 16; pc.pInitialData = blob;
  VkPipelineCache c; pc_hook(D, &pc, NULL, &c); CHECK(g_pc_size == 0);
  build4_tests(D, P);
  sig_test(1); sig_test(2);
  static char logbuf[65536]; read_file("/tmp/mk9t_stages.log", logbuf, sizeof logbuf); printf("---- stages.log ----\n%s", logbuf);
  printf("%s\n", fails ? "SOME TESTS FAILED" : "ALL TESTS PASSED"); return fails != 0;
}
