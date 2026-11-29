# MK9 launch tester, build 4 (versionCode 4), 2026-11-29

## Run 4: what crashed

On a Galaxy A16 (Mali-G68, Vulkan 1.3.219, driver r38p1), the swapchain, image views, 4 render passes, framebuffers and
5 `vkCreateGraphicsPipelines` calls all returned 0. Then libc printed `stack corruption detected (-fstack-protector)` and
the process got SIGABRT, inside `libGLES_mali.so` (+0x79577c -> +0x795b08 -> `__stack_chk_fail`), called from libmain.

libmain BuildId `2bd14604aadc19afb090babdaa28d0dd01bde89c` (checked with `readelf -n`):

| libmain offset | what it is |
|---|---|
| `0x4ee7714` / `0x4ee7728` | `vkGetDeviceProcAddr(dev, "vkCreatePipelineLayout")` (name at `.rodata 0x453102`), result stored to the global `0x585ce48` (volk-style table; neighbours: `0x585ce30` vkCreateImageView, `0x585ce40` vkCreatePipelineCache, `0x585ce50` vkCreateQueryPool) |
| `0x4ef8438` | plume `VulkanPipelineLayout::VulkanPipelineLayout` (app/thirdparty/plume/plume_vulkan.cpp): builds `VkPipelineLayoutCreateInfo` at sp+0x20 (sType 30, `setLayoutCount` = (end-begin)>>3 of a thread_local vector at +0x14, `pSetLayouts` at +0x18, push constant ranges from a 12-byte-element vector at +0x20/+0x28) |
| `0x4ef8940` | `blr x8` = the vkCreatePipelineLayout call (x0 device, x1 create info, x2 NULL, x3 out) |
| `0x4f07770` | `VulkanDevice::createPipelineLayout` |
| `0x4ab4118`..`0x4ab4478` | the caller: `renut::gpu::BuildDrawLayout` (app/src/renut_engine/gpu/render/pipeline.cpp) |

`BuildDrawLayout` adds five descriptor sets (Texture2D[8192], Texture3D[8192], TextureCube[8192], Sampler[256],
Texture2DArray[8192]; `0x4a793d8` x5 at `0x4ab425c..0x4ab428c`) and, on the Vulkan backend (`0x4a596c4` returns the backend
id 1, `0x4ab42f8`), three more sets of one dynamic uniform buffer each (`0x4ab4314..0x4ab432c`, sets 5-7:
`kVertexConstantsSet` / `kPixelConstantsSet` / `kSharedConstantsSet`) plus 24 bytes of push constants (`0x4a7917c`).
**8 descriptor sets; the device reports `maxBoundDescriptorSets` 7** (VUID-VkPipelineLayoutCreateInfo-setLayoutCount-00286).
The create info is otherwise well formed (sType, NULL pNext, flags 0, live heap / thread_local arrays, push constants
24 <= 256 and 4-aligned, one range). The driver's pipeline layout init writes per-set state into a fixed array on its
stack, so the 8th set overruns it and the stack protector aborts. This is the root cause as far as static analysis can
establish it; build 4 logs the call in full and validates it against the queried limits, so run 5 confirms it.

It can only be fixed in libmain's source (the guard must not rewrite the layout: a pipeline layout cannot drop a set the
shaders use). The source fix is in this commit; it needs the guest shaders regenerated and libmain rebuilt, which needs
the game files:

- `app/thirdparty/reblue-XenosRecomp/XenosRecomp/shader_common.h`: the three constant buffers are bindings 0, 1, 2 of
  set 5 (deko3d keeps sets 5-7).
- `app/src/renut_engine/gpu/render/pipeline.{h,cpp}`: `BuildDrawLayout` makes one set with three dynamic UBOs on Vulkan
  (6 sets), logs the count.
- `app/src/renut_engine/gpu/render/upload_ring.{h,cpp}`: `UploadRing::ConstantsSet` (one descriptor set per combination
  of the chunks the three allocations are in, dropped when chunks are trimmed).
- `app/src/renut_engine/gpu/render/draw.cpp`: `BindMergedConstantSet` (set 5, three dynamic offsets in binding order).

## Format 44 vs 37

The renderer asks plume for a `B8G8R8A8_UNORM` swap chain (`app/src/renut_engine/gpu/backend/video.cpp`,
`kSwapChainFormat`). Android surfaces list R8G8B8A8 (37, 43), not B8G8R8A8. plume's `VulkanSwapChain` constructor
(libmain `0x4efd9bc` / `0x4efda00` query the formats, "No compatible surface formats were found." at `0x4efdb08`) then
returned early with `pickedSurfaceFormat` UNDEFINED; `resize()` created a format 0 swapchain (the run 2 crash; the guard
substitutes 37 since build 2) while the swap chain textures keep `desc.format` = 44, so plume's framebuffers for them get
44 render passes over 37 views, and the present pipeline / overlays are built for 44. (The SDK's
`sdk/src/ui/vulkan/vulkan_presenter.cpp` also prefers B8G8R8A8 but picks from the surface list, so it is not the source.)

Source fix (this commit): plume picks the best 8-bit UNORM surface format when the requested one is missing and reports
it (`RenderSwapChain::getFormat`); the swap chain textures carry the real format; `detail::SwapChainFormat` feeds the
present pipeline, the overlays and the frame capture (whose readback swizzle follows it).

Guard shim (until libmain is rebuilt): while the swapchain is R8G8B8A8 and the surface has no BGRA8, BGRA8 color
attachments in render passes, BGRA8 render-target images, their views, imageless framebuffer formats and dynamic
rendering formats become the matching R8G8B8A8 format. Rendering writes logical components, so the screen keeps its
colours; only raw byte copies out of those images (frame capture readback) see R and B exchanged.

## BC textures

Mali-G68: `textureCompressionBC` 0, BC1-BC5 optimal features 0. sa2_native_draws maps DXT1/3/5 to BC1/2/3, DXN to BC5,
DXT5A to BC4 and k_CTX1 (transcoded in place to BC1 RGB by `TranscodeCtx1`) to `BC1_RGB_UNORM` without a support check.

- Guard (Full mode): the format properties are queried first; an unsupported BC image is created as R8G8B8A8 (BC1 RGBA,
  BC2, BC3, sRGB variants to R8G8B8A8_SRGB), R8 (BC4), R8G8 (BC5, and BC1 RGB = CTX1). Views follow.
  `vkCmdCopyBufferToImage(2)` into such an image is recorded from a guard-owned host-visible staging buffer; the blocks
  are decoded from the game's mapped upload buffer into it at `vkQueueSubmit(2)`. The staging buffer is freed when the
  command buffer is begun again, reset, freed, or its pool reset / destroyed. Not handled (logged, passed through): BC6H,
  BC7, SNORM BC4/5, 3D BC, images with a format list. Decoders: `android/guard/bc_decode.h` (host tested).
- Source (this commit): `sa2_native_draws.cpp` `BcFallbackFormat` + `DecodeBcForUpload`, using renut's
  `g_decode_bc_on_cpu` and `DecodeBlockRow` (render/format.cpp), as renut's own textures already do.

## Tester settings (Setup screen)

- **Vulkan hooks**: Full (default) / Minimal (swapchain format fix and its follow-ups for format 0 / BGRA8 only) / Off
  (no Vulkan interception; crash logging only). The guard logs `vk: config: Vulkan hooks ...` at start.
- **Validation layer**: off (default) / on: `VK_LAYER_KHRONOS_validation` 1.4.363.1 (official Android release, bundled as
  `lib/arm64-v8a/libVkLayer_khronos_validation.so`) is enabled in the guard's vkCreateInstance wrapper with
  `VK_EXT_debug_utils`; every message goes to logcat and to stages.log (`vk: VAL #n ERROR|WARN|INFO ...`; stages.log keeps
  every message up to 20000, then every 1000th). Needs hooks Minimal or Full.

## Run 5 test plan

1. Default settings (Full, validation off), Play. Expected in stages.log:
   `vk: config: Vulkan hooks Full ...`, `vk: limits 1: ...` (all VkPhysicalDeviceLimits), `limits n (descriptor indexing)`,
   `vk: FIX vkCreateRenderPass: attachment 0 format 44 -> 37 ... (BGRA8 color attachment ...)`,
   `vk: vkCreateDescriptorSetLayout from libmain.so+0x...` with each binding,
   `vk: vkCreatePipelineLayout #n from libmain.so+0x4ef8944: ... setLayoutCount 8 ...`, its sets and push range, then
   `vk: VIOLATION vkCreatePipelineLayout: setLayoutCount 8 > maxBoundDescriptorSets 7 ...`.
   If the abort repeats, tombstone_guard.txt starts with `last vk call on this thread: vkCreatePipelineLayout (guard wrapper)`.
2. Validation layer on, Play: `vk: validation: VK_LAYER_KHRONOS_validation found`, then `VAL ... VUID-VkPipelineLayoutCreateInfo-setLayoutCount-00286`
   before the crash, and no format-mismatch VUIDs for the swapchain render passes / framebuffers.
3. Hooks Minimal and Off, Play: confirms whether the guard contributes (Off is expected to crash at the swapchain as in run 2).

Pass criteria (need the libmain rebuild with the source fix): no SIGABRT at pipeline layout creation, validation clean for
layouts and formats, progress past sdl_init into file loading (`Loading XEX image` / game_boot stage).
