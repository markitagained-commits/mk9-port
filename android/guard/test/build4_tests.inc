// Build 4 host tests (included by host_test.c): BC decoders, the BC fallback end to end with fake Vulkan entry points,
// pipeline layout logging/validation (read-only), BGRA8 render target alias, the breadcrumb trampolines, the hook
// modes and the validation-layer instance wrapper.

// ---- BC decoders ----
static void bc_decoder_tests(void) {
  uint8_t out[64];
  // BC1: c0 = pure red 0xF800, c1 = pure blue 0x001F (c0 > c1: 4-colour), indices 0,1,2,3 in the first row, rest 0.
  uint8_t b1[8] = { 0x00, 0xF8, 0x1F, 0x00, 0xE4, 0x00, 0x00, 0x00 };
  bc_decode_block(BCK_BC1_RGBA, b1, out);
  CHECK(out[0] == 255 && out[1] == 0 && out[2] == 0 && out[3] == 255);            // texel 0 = c0 red
  CHECK(out[4] == 0 && out[5] == 0 && out[6] == 255 && out[7] == 255);            // texel 1 = c1 blue
  CHECK(out[8] == 170 && out[9] == 0 && out[10] == 85 && out[11] == 255);         // texel 2 = (2r+b)/3
  CHECK(out[12] == 85 && out[13] == 0 && out[14] == 170 && out[15] == 255);       // texel 3 = (r+2b)/3
  CHECK(out[16] == 255 && out[19] == 255);                                         // texel 4 = c0
  // BC1 3-colour mode (c0 <= c1): code 3 is transparent black for RGBA, opaque black for RGB (CTX1 -> RG8).
  uint8_t b1t[8] = { 0x1F, 0x00, 0x00, 0xF8, 0xFF, 0xFF, 0xFF, 0xFF };
  bc_decode_block(BCK_BC1_RGBA, b1t, out); CHECK(out[0] == 0 && out[1] == 0 && out[2] == 0 && out[3] == 0);
  bc_decode_block(BCK_BC1_RGB, b1t, out); CHECK(out[0] == 0 && out[1] == 0 && out[30] == 0 && out[31] == 0);  // RG8 output
  uint8_t b1g[8] = { 0xE0, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };          // c0 = pure green 0x07E0, all code 0
  bc_decode_block(BCK_BC1_RGB, b1g, out); CHECK(out[0] == 0 && out[1] == 255 && out[2] == 0 && out[3] == 255);
  // BC4: a0=255 a1=0 (8-value), codes: texel0=0(255) texel1=1(0) texel2=2 ((6*255+0+3)/7=219) texel3=7 ((1*255+3)/7=36)
  // bits: t0=0, t1=1, t2=2, t3=7 -> 0b111 010 001 000 = 0xE88 -> bytes 0x88 0x0E
  uint8_t b4[8] = { 255, 0, 0x88, 0x0E, 0, 0, 0, 0 };
  bc_decode_block(BCK_BC4, b4, out); CHECK(out[0] == 255 && out[1] == 0 && out[2] == 219 && out[3] == 36 && out[4] == 255);
  // BC4 6-value mode: a0=0 a1=255: code 6 = 0, code 7 = 255, code 2 = (4*0+255+2)/5 = 51. t0=6 t1=7 t2=2 -> 0b010 111 110
  uint8_t b4b[8] = { 0, 255, 0xBE, 0x00, 0, 0, 0, 0 };
  bc_decode_block(BCK_BC4, b4b, out); CHECK(out[0] == 0 && out[1] == 255 && out[2] == 51);
  // BC5: red block as b4, green block constant 128 -> RG8
  uint8_t b5[16] = { 255, 0, 0x88, 0x0E, 0, 0, 0, 0, 128, 128, 0, 0, 0, 0, 0, 0 };
  bc_decode_block(BCK_BC5, b5, out); CHECK(out[0] == 255 && out[1] == 128 && out[2] == 0 && out[3] == 128 && out[4] == 219);
  // BC2: explicit alpha nibbles 0..15 then a white colour block (always 4-colour)
  uint8_t b2[16] = { 0x10, 0x32, 0x54, 0x76, 0x98, 0xBA, 0xDC, 0xFE, 0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0 };
  bc_decode_block(BCK_BC2, b2, out); CHECK(out[0] == 255 && out[3] == 0 && out[7] == 17 && out[63] == 255);
  // BC3: alpha block a0=0 a1=255 all code 7 (=255 in 6-value mode), colour c0=c1=0 (4-colour forced: black)
  uint8_t b3[16] = { 0, 255, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0, 0, 0, 0, 0 };
  bc_decode_block(BCK_BC3, b3, out); CHECK(out[0] == 0 && out[3] == 255 && out[63] == 255);
  // rect: 6x5 BC4 texels (2x2 blocks), edge clipping, short source -> -1 and zeros
  uint8_t src[32]; for (int i = 0; i < 4; i++) { memset(src + i * 8, 0, 8); src[i * 8] = (uint8_t)(10 * (i + 1)); }
  uint8_t img[30]; memset(img, 0xEE, sizeof img);
  CHECK(bc_decode_rect(BCK_BC4, src, sizeof src, 2, 6, 5, img, 6) == 0);
  CHECK(img[0] == 10 && img[3] == 10 && img[4] == 20 && img[5] == 20 && img[4 * 6] == 30 && img[4 * 6 + 5] == 40);
  memset(img, 0xEE, sizeof img);
  CHECK(bc_decode_rect(BCK_BC4, src, 20, 2, 6, 5, img, 6) == -1 && img[4 * 6 + 5] == 0 && img[0] == 10);
}

// ---- fakes for the BC flow ----
static VkFormat g_img_fmt_seen; static VkImageCreateFlags g_img_flags_seen;
static VKAPI_ATTR VkResult VKAPI_CALL fake_create_image(VkDevice d, const VkImageCreateInfo* ci, const VkAllocationCallbacks* a, VkImage* i) {
  (void)d; (void)a; static uintptr_t next = 0x7000; g_img_fmt_seen = ci->format; g_img_flags_seen = ci->flags; *i = (VkImage)(next++); return VK_SUCCESS; }
static VKAPI_ATTR void VKAPI_CALL fake_destroy_image(VkDevice d, VkImage i, const VkAllocationCallbacks* a) { (void)d; (void)i; (void)a; }
static uint8_t g_gamemem[1 << 16]; static uint8_t* g_staging_mem[16]; static int g_nstaging;
static VKAPI_ATTR VkResult VKAPI_CALL fake_alloc(VkDevice d, const VkMemoryAllocateInfo* ai, const VkAllocationCallbacks* a, VkDeviceMemory* m) {
  (void)d; (void)a; static uintptr_t next = 0x9000;
  if (ai->memoryTypeIndex == 7) { *m = (VkDeviceMemory)0x4747; return VK_SUCCESS; }  // the game's upload memory
  g_staging_mem[g_nstaging] = (uint8_t*)calloc(1, (size_t)ai->allocationSize); *m = (VkDeviceMemory)(next + (uintptr_t)g_nstaging++); return VK_SUCCESS; }
static VKAPI_ATTR void VKAPI_CALL fake_free(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks* a) { (void)d; (void)a; uintptr_t k = (uintptr_t)m - 0x9000; if (k < 16) { free(g_staging_mem[k]); g_staging_mem[k] = NULL; } }
static int g_maps_now;
static VKAPI_ATTR VkResult VKAPI_CALL fake_map(VkDevice d, VkDeviceMemory m, VkDeviceSize off, VkDeviceSize sz, VkMemoryMapFlags f, void** pp) {
  (void)d; (void)sz; (void)f; g_maps_now++;
  if (m == (VkDeviceMemory)0x4747) { *pp = g_gamemem + off; return VK_SUCCESS; }
  uintptr_t k = (uintptr_t)m - 0x9000; if (k >= 16 || !g_staging_mem[k]) return VK_ERROR_MEMORY_MAP_FAILED; *pp = g_staging_mem[k] + off; return VK_SUCCESS; }
static VKAPI_ATTR void VKAPI_CALL fake_unmap(VkDevice d, VkDeviceMemory m) { (void)d; (void)m; g_maps_now--; }
static VKAPI_ATTR VkResult VKAPI_CALL fake_create_buffer(VkDevice d, const VkBufferCreateInfo* bi, const VkAllocationCallbacks* a, VkBuffer* b) { (void)d; (void)bi; (void)a; static uintptr_t n = 0xB000; *b = (VkBuffer)(n++); return VK_SUCCESS; }
static int g_buffers_destroyed;
static VKAPI_ATTR void VKAPI_CALL fake_destroy_buffer(VkDevice d, VkBuffer b, const VkAllocationCallbacks* a) { (void)d; (void)b; (void)a; g_buffers_destroyed++; }
static VKAPI_ATTR void VKAPI_CALL fake_reqs(VkDevice d, VkBuffer b, VkMemoryRequirements* r) { (void)d; (void)b; r->size = 4096; r->alignment = 16; r->memoryTypeBits = 0x3; }
static VKAPI_ATTR VkResult VKAPI_CALL fake_bind(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize o) { (void)d; (void)b; (void)m; (void)o; return VK_SUCCESS; }
static VkBuffer g_copy_src; static VkBufferImageCopy g_copy_reg[4]; static uint32_t g_copy_n;
static VKAPI_ATTR void VKAPI_CALL fake_copy(VkCommandBuffer cb, VkBuffer s, VkImage d, VkImageLayout l, uint32_t n, const VkBufferImageCopy* r) {
  (void)cb; (void)d; (void)l; g_copy_src = s; g_copy_n = n; memcpy(g_copy_reg, r, n * sizeof *r); }
static int g_submits;
static VKAPI_ATTR VkResult VKAPI_CALL fake_submit(VkQueue q, uint32_t n, const VkSubmitInfo* s, VkFence f) { (void)q; (void)n; (void)s; (void)f; g_submits++; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL fake_begin(VkCommandBuffer cb, const VkCommandBufferBeginInfo* b) { (void)cb; (void)b; return VK_SUCCESS; }
static PFN_vkVoidFunction VKAPI_CALL fake_gdpa(VkDevice d, const char* n) {
  (void)d;
  if (!strcmp(n, "vkCreateBuffer")) return (PFN_vkVoidFunction)fake_create_buffer;
  if (!strcmp(n, "vkDestroyBuffer")) return (PFN_vkVoidFunction)fake_destroy_buffer;
  if (!strcmp(n, "vkGetBufferMemoryRequirements")) return (PFN_vkVoidFunction)fake_reqs;
  if (!strcmp(n, "vkAllocateMemory")) return (PFN_vkVoidFunction)fake_alloc;
  if (!strcmp(n, "vkFreeMemory")) return (PFN_vkVoidFunction)fake_free;
  if (!strcmp(n, "vkBindBufferMemory")) return (PFN_vkVoidFunction)fake_bind;
  if (!strcmp(n, "vkMapMemory")) return (PFN_vkVoidFunction)fake_map;
  if (!strcmp(n, "vkUnmapMemory")) return (PFN_vkVoidFunction)fake_unmap;
  return NULL;
}

static void bc_flow_tests(VkDevice D) {
  g_bc_ok = 0; g_have_mem = 1; memset(&g_mem, 0, sizeof g_mem);
  g_mem.memoryTypeCount = 8; for (int i = 0; i < 8; i++) g_mem.memoryTypes[i].propertyFlags = 0x7;  // device-local | host visible | coherent
  g_real_gdpa = fake_gdpa; g_real_create_image = fake_create_image; g_real_destroy_image = fake_destroy_image;
  g_real_alloc = fake_alloc; g_real_map = fake_map; g_real_unmap = fake_unmap; g_real_bind_buf = fake_bind; g_real_copy_b2i = fake_copy;
  g_real_submit = fake_submit; g_real_begin_cb = fake_begin; g_real_free_mem = fake_free;
  // a BC3 64x64 texture with 2 mips
  VkImageCreateInfo ii; memset(&ii, 0, sizeof ii); ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO; ii.imageType = VK_IMAGE_TYPE_2D;
  ii.format = VK_FORMAT_BC3_UNORM_BLOCK; ii.extent.width = 8; ii.extent.height = 8; ii.extent.depth = 1; ii.mipLevels = 2; ii.arrayLayers = 1;
  ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT; ii.flags = VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT | VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
  VkImage img; CHECK(create_image_hook(D, &ii, NULL, &img) == VK_SUCCESS);
  CHECK(g_img_fmt_seen == VK_FORMAT_R8G8B8A8_UNORM && !(g_img_flags_seen & VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT));
  CHECK(ii.format == VK_FORMAT_BC3_UNORM_BLOCK);  // the caller's struct is untouched
  // BC4 and CTX1 (BC1 RGB) targets
  ii.format = VK_FORMAT_BC4_UNORM_BLOCK; ii.flags = 0; VkImage img4; create_image_hook(D, &ii, NULL, &img4); CHECK(g_img_fmt_seen == VK_FORMAT_R8_UNORM);
  ii.format = VK_FORMAT_BC1_RGB_UNORM_BLOCK; VkImage imgc; create_image_hook(D, &ii, NULL, &imgc); CHECK(g_img_fmt_seen == VK_FORMAT_R8G8_UNORM);
  ii.format = VK_FORMAT_BC5_UNORM_BLOCK; VkImage img5; create_image_hook(D, &ii, NULL, &img5); CHECK(g_img_fmt_seen == VK_FORMAT_R8G8_UNORM);
  ii.format = VK_FORMAT_BC7_UNORM_BLOCK; VkImage img7; create_image_hook(D, &ii, NULL, &img7); CHECK(g_img_fmt_seen == VK_FORMAT_BC7_UNORM_BLOCK);  // no fallback: unchanged
  // view of the BC3 image in its BC format -> RGBA8
  VkImageViewCreateInfo vi; memset(&vi, 0, sizeof vi); vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO; vi.image = img; vi.format = VK_FORMAT_BC3_UNORM_BLOCK;
  VkImageView v; create_view_hook(D, &vi, NULL, &v); CHECK(g_view_fmt == VK_FORMAT_R8G8B8A8_UNORM);
  vi.format = VK_FORMAT_BC3_SRGB_BLOCK; create_view_hook(D, &vi, NULL, &v); CHECK(g_view_fmt == VK_FORMAT_R8G8B8A8_SRGB);
  // the game's upload buffer: memory type 7 (host visible), mapped persistently, buffer bound at offset 256
  VkMemoryAllocateInfo ai; memset(&ai, 0, sizeof ai); ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO; ai.allocationSize = sizeof g_gamemem; ai.memoryTypeIndex = 7;
  VkDeviceMemory gm; alloc_hook(D, &ai, NULL, &gm); void* mp; map_hook(D, gm, 0, VK_WHOLE_SIZE, 0, &mp);
  VkBuffer gb = (VkBuffer)0xABCD; bind_buf_hook(D, gb, gm, 256);
  // mip 0: 8x8 = 2x2 BC3 blocks; each block alpha 6-value code 7 (=255) and colour c0=pure red, all code 0
  uint8_t blk[16] = { 0, 255, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0xF8, 0x00, 0x00, 0, 0, 0, 0 };
  for (int i = 0; i < 4; i++) memcpy(g_gamemem + 256 + 64 + i * 16, blk, 16);
  // mip 1: 4x4 = one block, green
  uint8_t blkg[16] = { 0, 255, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xE0, 0x07, 0x00, 0x00, 0, 0, 0, 0 };
  memcpy(g_gamemem + 256 + 128, blkg, 16);
  VkBufferImageCopy rg[2]; memset(rg, 0, sizeof rg);
  rg[0].bufferOffset = 64; rg[0].imageSubresource.aspectMask = 1; rg[0].imageSubresource.mipLevel = 0; rg[0].imageSubresource.layerCount = 1; rg[0].imageExtent.width = 8; rg[0].imageExtent.height = 8; rg[0].imageExtent.depth = 1;
  rg[1] = rg[0]; rg[1].bufferOffset = 128; rg[1].imageSubresource.mipLevel = 1; rg[1].imageExtent.width = 4; rg[1].imageExtent.height = 4;
  VkCommandBuffer cb = (VkCommandBuffer)0xCB01;
  copy_b2i_hook(cb, gb, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 2, rg);
  CHECK(g_copy_src != gb && g_copy_n == 2 && g_copy_reg[0].bufferOffset == 0 && g_copy_reg[1].bufferOffset == 256 && g_copy_reg[0].bufferRowLength == 0);
  CHECK(rg[0].bufferOffset == 64);  // caller's regions untouched
  // the game writes after recording (allowed until submit): change mip 1 to blue now
  uint8_t blkb[16] = { 0, 255, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x1F, 0x00, 0x00, 0x00, 0, 0, 0, 0 };
  memcpy(g_gamemem + 256 + 128, blkb, 16);
  VkSubmitInfo si; memset(&si, 0, sizeof si); si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO; si.commandBufferCount = 1; si.pCommandBuffers = &cb;
  CHECK(submit_hook((VkQueue)1, 1, &si, VK_NULL_HANDLE) == VK_SUCCESS && g_submits == 1);
  uint8_t* st = g_staging_mem[0];
  CHECK(st && st[0] == 255 && st[1] == 0 && st[2] == 0 && st[3] == 255);                       // mip0 texel (0,0) red, alpha 255
  CHECK(st && st[(7 * 8 + 7) * 4] == 255 && st[(7 * 8 + 7) * 4 + 3] == 255);                   // mip0 texel (7,7)
  CHECK(st && st[256] == 0 && st[256 + 2] == 255 && st[256 + 3] == 255);                        // mip1 decoded at submit: blue
  CHECK(g_maps_now == 2);                                                                      // the game's mapping (still there) + the staging buffer's
  // begin again releases the staging buffer
  int before = g_buffers_destroyed; begin_cb_hook(cb, NULL); CHECK(g_buffers_destroyed == before + 1);
  // a copy into a normal image passes through untouched
  copy_b2i_hook(cb, gb, (VkImage)0x5555, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, rg); CHECK(g_copy_src == gb && g_copy_reg[0].bufferOffset == 64);
  // unmapped source memory: the guard maps it itself for the decode, then unmaps it
  unmap_hook(D, gm); int maps_before = g_maps_now;
  copy_b2i_hook(cb, gb, img4, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, rg);
  submit_hook((VkQueue)1, 1, &si, VK_NULL_HANDLE); CHECK(g_maps_now == maps_before + 1);  // +1: the new staging buffer's own mapping
  destroy_image_hook(D, img, NULL);
  pthread_mutex_lock(&g_bc_mu); CHECK(hm_get(&g_bcimg, HK(img)) == NULL && hm_get(&g_bcimg, HK(img4)) != NULL); pthread_mutex_unlock(&g_bc_mu);
}

// ---- pipeline layouts ----
static VkPipelineLayoutCreateInfo g_pl_seen; static const VkPipelineLayoutCreateInfo* g_pl_ptr;
static VKAPI_ATTR VkResult VKAPI_CALL fake_pl(VkDevice d, const VkPipelineLayoutCreateInfo* ci, const VkAllocationCallbacks* a, VkPipelineLayout* o) { (void)d; (void)a; g_pl_ptr = ci; g_pl_seen = *ci; *o = (VkPipelineLayout)0x1A; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL fake_dsl(VkDevice d, const VkDescriptorSetLayoutCreateInfo* ci, const VkAllocationCallbacks* a, VkDescriptorSetLayout* o) { (void)d; (void)ci; (void)a; static uintptr_t n = 0xD000; *o = (VkDescriptorSetLayout)(n++); return VK_SUCCESS; }
static int g_nrepl; static char g_repl[16][300];
static void collect(const char* l) { if (g_nrepl < 16) snprintf(g_repl[g_nrepl], 300, "%s", l); g_nrepl++; }
static int rep_has(const char* s) { for (int i = 0; i < g_nrepl && i < 16; i++) if (strstr(g_repl[i], s)) return 1; return 0; }

static void layout_tests(VkDevice D) {
  g_real_dsl = fake_dsl; g_real_pl = fake_pl;
  memset(&g_props, 0, sizeof g_props); g_have_props = 1;
  VkPhysicalDeviceLimits* l = &g_props.limits;  // Mali-G68 r38-like
  l->maxBoundDescriptorSets = 7; l->maxPushConstantsSize = 256; l->maxPerStageDescriptorSamplers = 128; l->maxPerStageDescriptorUniformBuffers = 24;
  l->maxPerStageDescriptorStorageBuffers = 64; l->maxPerStageDescriptorSampledImages = 128; l->maxPerStageDescriptorStorageImages = 64;
  l->maxPerStageDescriptorInputAttachments = 8; l->maxPerStageResources = 434; l->maxDescriptorSetSamplers = 768; l->maxDescriptorSetUniformBuffers = 144;
  l->maxDescriptorSetUniformBuffersDynamic = 24; l->maxDescriptorSetStorageBuffers = 384; l->maxDescriptorSetStorageBuffersDynamic = 24;
  l->maxDescriptorSetSampledImages = 768; l->maxDescriptorSetStorageImages = 384; l->maxDescriptorSetInputAttachments = 8;
  g_have_didx = 1; memset(&g_didx, 0, sizeof g_didx);
  g_didx.maxPerStageDescriptorUpdateAfterBindSampledImages = 500000; g_didx.maxPerStageDescriptorUpdateAfterBindSamplers = 500000;
  g_didx.maxPerStageDescriptorUpdateAfterBindUniformBuffers = 24; g_didx.maxPerStageUpdateAfterBindResources = 500000;
  g_didx.maxDescriptorSetUpdateAfterBindSampledImages = 500000; g_didx.maxDescriptorSetUpdateAfterBindSamplers = 500000;
  g_didx.maxDescriptorSetUpdateAfterBindUniformBuffersDynamic = 24; g_didx.maxDescriptorSetUpdateAfterBindUniformBuffers = 144;
  // the game's draw layout (render/pipeline.cpp BuildDrawLayout on Vulkan): 4x 8192 textures (UAB, variable count),
  // 256 samplers, 3x one dynamic UBO, 24 bytes of push constants for vertex|geometry|fragment.
  VkDescriptorSetLayoutBinding bt = { 0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 8192, VK_SHADER_STAGE_ALL, NULL };
  VkDescriptorSetLayoutBinding bs = { 0, VK_DESCRIPTOR_TYPE_SAMPLER, 256, VK_SHADER_STAGE_ALL, NULL };
  VkDescriptorSetLayoutBinding bu = { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_ALL, NULL };
  VkDescriptorBindingFlags fl = VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT;
  VkDescriptorSetLayoutBindingFlagsCreateInfo bfi = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, NULL, 1, &fl };
  VkDescriptorSetLayoutCreateInfo dt = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &bfi, VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT, 1, &bt };
  VkDescriptorSetLayoutCreateInfo ds = dt; ds.pBindings = &bs;
  VkDescriptorSetLayoutCreateInfo du = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &bu };
  VkDescriptorSetLayout L[8];
  dsl_hook(D, &dt, NULL, &L[0]); dsl_hook(D, &dt, NULL, &L[1]); dsl_hook(D, &dt, NULL, &L[2]); dsl_hook(D, &ds, NULL, &L[3]);
  dsl_hook(D, &dt, NULL, &L[4]); dsl_hook(D, &du, NULL, &L[5]); dsl_hook(D, &du, NULL, &L[6]); dsl_hook(D, &du, NULL, &L[7]);
  VkPushConstantRange pc = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_GEOMETRY_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 24 };
  VkPipelineLayoutCreateInfo pl = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 8, L, 1, &pc };
  VkPipelineLayout out;
  CHECK(pl_hook(D, &pl, NULL, &out) == VK_SUCCESS && g_pl_ptr == &pl && g_pl_seen.setLayoutCount == 8);  // read-only: same pointer, count 8
  // the pure validator on the same input
  LayoutLimits LL; layout_limits_from_device(&LL);
  const DslInfo* infos[8]; DslInfo di[8];
  for (int i = 0; i < 8; i++) { pthread_mutex_lock(&g_dsl_mu); di[i] = *(DslInfo*)hm_get(&g_dsl, HK(L[i])); pthread_mutex_unlock(&g_dsl_mu); infos[i] = &di[i]; }
  g_nrepl = 0; int nv = validate_pipeline_layout(&pl, infos, &LL, collect);
  CHECK(nv == 1 && rep_has("setLayoutCount 8 > maxBoundDescriptorSets 7"));
  pl.setLayoutCount = 6; g_nrepl = 0; CHECK(validate_pipeline_layout(&pl, infos, &LL, collect) == 0);  // the source fix (6 sets): clean
  pl.setLayoutCount = 8;
  // push constants: over 256, unaligned, overlapping stages
  VkPushConstantRange bad[3] = { { VK_SHADER_STAGE_VERTEX_BIT, 0, 260 }, { VK_SHADER_STAGE_FRAGMENT_BIT, 2, 8 }, { VK_SHADER_STAGE_VERTEX_BIT, 16, 4 } };
  VkPipelineLayoutCreateInfo pb = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 0, NULL, 3, bad };
  g_nrepl = 0; validate_pipeline_layout(&pb, infos, &LL, collect);
  CHECK(rep_has("offset 0 + size 260 > maxPushConstantsSize 256") && rep_has("offset 2 not a multiple of 4") && rep_has("share stages 0x1"));
  // null / unknown set layouts, per-stage overflow without UAB
  VkDescriptorSetLayout nl[2] = { VK_NULL_HANDLE, (VkDescriptorSetLayout)0x999 }; const DslInfo* ni[2] = { NULL, NULL };
  VkPipelineLayoutCreateInfo pn = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 2, nl, 0, NULL };
  g_nrepl = 0; validate_pipeline_layout(&pn, ni, &LL, collect); CHECK(rep_has("pSetLayouts[0] is VK_NULL_HANDLE") && rep_has("not created through the guard"));
  DslInfo big = di[0]; big.uab = 0; const DslInfo* bi1[1] = { &big };
  VkPipelineLayoutCreateInfo p1 = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, L, 0, NULL };
  g_nrepl = 0; validate_pipeline_layout(&p1, bi1, &LL, collect); CHECK(rep_has("vertex stage: 8192 sampled images in non-update-after-bind set layouts > maxPerStageDescriptor* 128"));
}

// ---- BGRA8 alias in render passes and images ----
static void alias_tests(VkDevice D) {
  // swapchain is 37 (from the earlier swapchain test), the surface has no BGRA
  CHECK(g_sc_fmt == 37 && !g_surface_has_bgra);
  g_real_create_image = fake_create_image; g_real_destroy_image = fake_destroy_image;
  VkAttachmentDescription at; memset(&at, 0, sizeof at); at.format = VK_FORMAT_B8G8R8A8_UNORM; at.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  VkAttachmentReference cr = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
  VkSubpassDescription sp; memset(&sp, 0, sizeof sp); sp.colorAttachmentCount = 1; sp.pColorAttachments = &cr;
  VkRenderPassCreateInfo rp = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO }; rp.attachmentCount = 1; rp.pAttachments = &at; rp.subpassCount = 1; rp.pSubpasses = &sp;
  VkRenderPass r; rp_hook(D, &rp, NULL, &r); CHECK(g_rp_fmt[0] == 37 && at.format == 44);
  at.format = VK_FORMAT_B8G8R8A8_SRGB; at.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; rp_hook(D, &rp, NULL, &r); CHECK(g_rp_fmt[0] == 43);
  at.format = VK_FORMAT_R16G16B16A16_SFLOAT; rp_hook(D, &rp, NULL, &r); CHECK(g_rp_fmt[0] == 97);
  // a BGRA8 render target image and its view
  VkImageCreateInfo ii; memset(&ii, 0, sizeof ii); ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO; ii.imageType = VK_IMAGE_TYPE_2D; ii.format = VK_FORMAT_B8G8R8A8_UNORM;
  ii.extent.width = ii.extent.height = 16; ii.extent.depth = 1; ii.mipLevels = 1; ii.arrayLayers = 1; ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  VkImage im; create_image_hook(D, &ii, NULL, &im); CHECK(g_img_fmt_seen == 37);
  VkImageViewCreateInfo vi; memset(&vi, 0, sizeof vi); vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO; vi.image = im; vi.format = VK_FORMAT_B8G8R8A8_UNORM;
  VkImageView v; create_view_hook(D, &vi, NULL, &v); CHECK(g_view_fmt == 37);
  ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT; create_image_hook(D, &ii, NULL, &im); CHECK(g_img_fmt_seen == 44);  // plain BGRA texture: untouched
  vi.image = im; create_view_hook(D, &vi, NULL, &v); CHECK(g_view_fmt == 44);
}

// ---- trampolines ----
typedef struct { uint64_t a[5]; } Big;
static Big VKAPI_CALL nine_args(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f, uint64_t g, uint64_t h, uint64_t i) {
  Big r; r.a[0] = a + b; r.a[1] = c + d; r.a[2] = e + f; r.a[3] = g + h; r.a[4] = i; return r; }
static double VKAPI_CALL fp_args(double x, float y, int z) { return x * 2 + y + z; }
static void stub_tests(void) {
#if defined(__aarch64__)
  typedef Big (VKAPI_PTR *NineFn)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
  typedef double (VKAPI_PTR *FpFn)(double, float, int);
  NineFn s1 = (NineFn)stub_for("vkTestNine", (PFN_vkVoidFunction)nine_args);
  FpFn s2 = (FpFn)stub_for("vkTestFp", (PFN_vkVoidFunction)fp_args);
  CHECK((void*)s1 != (void*)nine_args && (void*)s1 == (void*)stub_for("vkTestNine", (PFN_vkVoidFunction)nine_args));
  Big r = s1(1, 2, 3, 4, 5, 6, 7, 8, 9);  // 9 args (one on the stack) + a struct returned through x8
  CHECK(r.a[0] == 3 && r.a[1] == 7 && r.a[2] == 11 && r.a[3] == 15 && r.a[4] == 9);
  CHECK(!strcmp(g_stub_name[mk9_stub_last], "vkTestNine"));
  CHECK(s2(1.5, 2.0f, 3) == 8.0 && !strcmp(g_stub_name[mk9_stub_last], "vkTestFp"));
  // tombstone breadcrumb text for this thread: the trampoline call is newer than any wrapper call
  char path[] = "/tmp/mk9t/crumbs.txt"; Out o; o.n = 0; o.fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  o_vk_breadcrumbs(&o); o_flush(&o); close(o.fd);
  char buf[600]; read_file(path, buf, sizeof buf); printf("     breadcrumbs: %s", buf);
  CHECK(strstr(buf, "last vk call on this thread: vkTestFp (unwrapped, via trampoline)") != NULL);
  VKB("vkCreatePipelineLayout");
  o.n = 0; o.fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644); o_vk_breadcrumbs(&o); o_flush(&o); close(o.fd);
  read_file(path, buf, sizeof buf); CHECK(strstr(buf, "last vk call on this thread: vkCreatePipelineLayout (guard wrapper)") != NULL);
#endif
}

// ---- modes ----
static void VKAPI_CALL dummy_fn(void) {}
static void mode_tests(void) {
  PFN_vkVoidFunction d = (PFN_vkVoidFunction)dummy_fn;
  g_hook_mode = MODE_OFF; CHECK(wrap("vkCreateSwapchainKHR", d) == d && wrap("vkCreatePipelineLayout", d) == d && wrap("vkCmdDraw", d) == d);
  g_hook_mode = MODE_MINIMAL;
  CHECK(wrap("vkCreateSwapchainKHR", d) == (PFN_vkVoidFunction)swapchain_hook && wrap("vkCreateRenderPass", d) == (PFN_vkVoidFunction)rp_hook);
  CHECK(wrap("vkCreatePipelineLayout", d) == d && wrap("vkCmdDraw", d) == d && wrap("vkCmdCopyBufferToImage", d) == d);
  g_hook_mode = MODE_FULL;
  CHECK(wrap("vkCreatePipelineLayout", d) == (PFN_vkVoidFunction)pl_hook && wrap("vkCreateDescriptorSetLayout", d) == (PFN_vkVoidFunction)dsl_hook);
#if defined(__aarch64__)
  PFN_vkVoidFunction w = wrap("vkCmdDraw", d); CHECK(w != d && (char*)w >= mk9_vk_stubs && (char*)w < mk9_vk_stubs + 8 * VKSTUBS);
#endif
}

// ---- validation layer instance wrapper ----
static VkInstanceCreateInfo g_inst_seen; static int g_inst_pnext_stype; static const char* g_inst_layers[8]; static const char* g_inst_exts[8]; static int g_inst_calls;
static VKAPI_ATTR VkResult VKAPI_CALL fake_create_instance(const VkInstanceCreateInfo* ci, const VkAllocationCallbacks* a, VkInstance* i) {
  (void)a; g_inst_calls++; g_inst_seen = *ci; g_inst_pnext_stype = ci->pNext ? (int)((const VkBaseInStructure*)ci->pNext)->sType : 0;
  for (uint32_t k = 0; k < ci->enabledLayerCount && k < 8; k++) g_inst_layers[k] = ci->ppEnabledLayerNames[k];
  for (uint32_t k = 0; k < ci->enabledExtensionCount && k < 8; k++) g_inst_exts[k] = ci->ppEnabledExtensionNames[k];
  *i = (VkInstance)0x1157; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL fake_enum_layers(uint32_t* n, VkLayerProperties* p) {
  if (!p) { *n = 1; return VK_SUCCESS; } memset(p, 0, sizeof *p); strcpy(p->layerName, "VK_LAYER_KHRONOS_validation"); *n = 1; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL fake_enum_exts(const char* layer, uint32_t* n, VkExtensionProperties* p) {
  if (!layer) { *n = 0; return VK_SUCCESS; } if (!p) { *n = 1; return VK_SUCCESS; } memset(p, 0, sizeof *p); strcpy(p->extensionName, "VK_EXT_debug_utils"); *n = 1; return VK_SUCCESS; }
static int g_msgr;
static VKAPI_ATTR VkResult VKAPI_CALL fake_create_msgr(VkInstance i, const VkDebugUtilsMessengerCreateInfoEXT* ci, const VkAllocationCallbacks* a, VkDebugUtilsMessengerEXT* m) {
  (void)i; (void)a; g_msgr = ci->pfnUserCallback == val_cb; *m = (VkDebugUtilsMessengerEXT)1; return VK_SUCCESS; }
static PFN_vkVoidFunction VKAPI_CALL fake_gipa(VkInstance i, const char* n) {
  (void)i;
  if (!strcmp(n, "vkEnumerateInstanceLayerProperties")) return (PFN_vkVoidFunction)fake_enum_layers;
  if (!strcmp(n, "vkEnumerateInstanceExtensionProperties")) return (PFN_vkVoidFunction)fake_enum_exts;
  if (!strcmp(n, "vkCreateDebugUtilsMessengerEXT")) return (PFN_vkVoidFunction)fake_create_msgr;
  return NULL; }
static void validation_tests(void) {
  PFN_vkGetInstanceProcAddr saved = g_real_gipa;
  g_real_gipa = fake_gipa; g_real_create_instance = fake_create_instance; g_validation = 1;
  const char* ext[1] = { "VK_KHR_surface" }; VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO }; app.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo ci = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO }; ci.pApplicationInfo = &app; ci.enabledExtensionCount = 1; ci.ppEnabledExtensionNames = ext;
  VkInstance inst; CHECK(create_instance_hook(&ci, NULL, &inst) == VK_SUCCESS && g_inst_calls == 1);
  CHECK(g_inst_seen.enabledLayerCount == 1 && !strcmp(g_inst_layers[0], "VK_LAYER_KHRONOS_validation"));
  CHECK(g_inst_seen.enabledExtensionCount == 2 && !strcmp(g_inst_exts[1], "VK_EXT_debug_utils"));
  CHECK(g_inst_pnext_stype == VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT);
  CHECK(ci.enabledExtensionCount == 1 && ci.pNext == NULL && g_msgr);  // the game's struct untouched; persistent messenger made
  VkDebugUtilsMessengerCallbackDataEXT cd; memset(&cd, 0, sizeof cd); cd.pMessage = "test message"; cd.pMessageIdName = "VUID-test";
  val_cb(VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT, VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT, &cd, NULL);
  g_validation = 0; g_real_gipa = saved;
}

static void build4_tests(VkDevice D, VkPhysicalDevice P) {
  (void)P;
  bc_decoder_tests();
  alias_tests(D);
  bc_flow_tests(D);
  layout_tests(D);
  stub_tests();
  mode_tests();
  validation_tests();
}
