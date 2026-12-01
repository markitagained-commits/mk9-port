/**
 * @file    gpu/backend/metalfx_ios.mm
 * @brief   ios-port (2026-11-30): MetalFX spatial upscaling of the final picture through MoltenVK (metalfx_ios.h).
 *
 * Scaler setup follows the owner's Theft4-MetalFX (markitagained-commits/Theft4-MetalFX 51ba8ab,
 * overlay/ios/bridge/theft4_metal_frame.mm PrepareMetalFX / theft4_native_metal.mm EncodeSpatialUpscale): descriptor
 * sized to the input content and the output, colour format taken from the input texture, RGBA16F output, perceptual
 * colour processing, supportsDevice: gate, and any failure turning MetalFX off for the session. Theft4 renders with
 * native Metal; here the frame is a Vulkan image, so the MTLTextures and MoltenVK's MTLCommandQueue come from
 * VK_EXT_metal_objects (vkExportMetalObjectsEXT), and ordering comes from the queue: the scene's vkQueueSubmit
 * (MoltenVK commits its MTLCommandBuffer during the call), then this MTLCommandBuffer, then the present pass's
 * vkQueueSubmit, all on one MTLCommandQueue (MoltenVK's textures are hazard-tracked, not heap-allocated).
 *
 * Build 8 (owner): separate render and output resolution. The render resolution is renut_resolution (the scene's
 * targets); ios_output_resolution is the size of the finished 16:9 picture before it reaches the screen:
 *   native  the size the frame takes on this phone's drawable (the swap chain: 1792x828 XR, 2532x1170 16e), or
 *   720p / 1080p / 1440p / 2160p (1280x720 ... 3840x2160).
 * Stage 1, render -> output: MetalFX spatial (ios_upscaler = metalfx, supported, render < output) or
 * MPSImageBilinearScale (bilinear; any ratio, a render larger than the output is allowed here). Render == output
 * needs no stage 1. Stage 2, output -> screen: an output larger than the screen's size for the frame (supersampling)
 * is box-filtered down by exact 2:1 bilinear halvings (2x2 box; mip-style) while it stays at least the screen size,
 * then one bilinear step (< 2:1) to the screen size, which the scan-out samples 1:1; an output at or below the
 * screen's size is scanned out with the scan-out's bilinear filter. bilinear + native output is the plain scan-out
 * (no extra pass). Intermediate textures exist only for the stages in use and are released when the sizes or the
 * mode change. MetalFX's spatial scaler has no documented scale limits beyond the GPU's texture size (16384 on A12
 * and later), checked here; it only upscales, so MetalFX with render >= output falls back to bilinear (the launcher
 * keeps render <= output when MetalFX is chosen).
 */
#include "renut_engine/gpu/backend/metalfx_ios.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <rex/cvar.h>
#include <rex/logging.h>

#include <plume_vulkan.h>

#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/perf/mk9_hitch.h"  // build 9: scaler set-up / failure lines in perf.txt
#include "renut_engine/perf/mk9_perf.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#import <MetalPerformanceShaders/MetalPerformanceShaders.h>

REXCVAR_DEFINE_STRING(ios_upscaler, "metalfx", "MK9/iOS",
                      "Render -> output scaler: metalfx (Apple MetalFX spatial upscaling where the GPU supports it and "
                      "the render resolution is below the output; bilinear otherwise) or bilinear")
    .allowed({"metalfx", "bilinear"});
REXCVAR_DEFINE_STRING(ios_output_resolution, "native", "MK9/iOS",
                      "Size of the finished picture before the screen: native (this phone's drawable), 720p, 1080p, "
                      "1440p or 2160p. Larger than the screen = supersampling (box-filtered down to the screen)")
    .allowed({"native", "720p", "1080p", "1440p", "2160p"});

namespace renut::gpu::metalfx {

namespace {

// A Vulkan image the scan-out can sample (bindless slot) that Metal writes through its exported MTLTexture.
struct VkTarget {
  std::unique_ptr<plume::RenderTexture> texture;
  std::unique_ptr<plume::RenderTextureView> view;
  plume::RenderTextureLayout layout = plume::RenderTextureLayout::UNKNOWN;
  uint32_t slot = kInvalidDescriptor;
  id<MTLTexture> mtl = nil;
  uint32_t w = 0, h = 0;
};

struct State {
  bool checked = false;
  bool unavailable = false;  // no Metal interop at all: the plain scan-out for the rest of the session
  bool metalfx_ok = false;   // MetalFX usable on this device (iOS 16+, supportsDevice:)
  bool mps_ok = false;
  bool metalfx_failed = false;  // a MetalFX failure: bilinear for the rest of the session
  std::string status = "Output scaler: not used yet";
  VkDevice vk_device = VK_NULL_HANDLE;
  PFN_vkExportMetalObjectsEXT export_objects = nullptr;
  id<MTLDevice> device = nil;
  id<MTLCommandQueue> queue = nil;
  NSUInteger max_dim = 16384;
  id scaler = nil;  // id<MTLFXSpatialScaler>, iOS 16+
  NSUInteger in_w = 0, in_h = 0, sc_w = 0, sc_h = 0;
  MTLPixelFormat in_format = MTLPixelFormatInvalid;
  MPSImageBilinearScale *bilinear = nil;
  VkTarget output;  // stage 1 result (render -> output size)
  VkTarget screen;  // stage 2 result (supersampled output -> the screen's size)
  NSMutableArray<id<MTLTexture>> *halves = nil;  // stage 2's 2:1 box steps (Metal-only)
  std::string last_config;
  uint64_t frames = 0;
};

State &G() {
  static State state;
  return state;
}

// A fixed buffer for StatusLine (read by the performance overlay on another thread: at worst a torn line, never a
// dangling pointer).
char g_status_line[256] = "Output scaler: not used yet";
std::atomic<bool> g_metalfx_on{false};  // build 9: the scaler ran on the last scaled frame (compact overlay)

void SetStatus(State &g, const std::string &line) {
  if (line.rfind("MetalFX: ON", 0) != 0)
    g_metalfx_on.store(false, std::memory_order_relaxed);
  if (g.status != line) {
    g.status = line;
    std::snprintf(g_status_line, sizeof(g_status_line), "%s", line.c_str());
    REXLOG_WARN("[ios] {}", g.status);
    // build 9: every change of the scaler's state in perf.txt too (a line per change, not per frame).
    mk9::perf::Event("output scaler: %s", g.status.c_str());
    mk9::hitch::Line(("[scaler] " + g.status).c_str());
  }
}

id<MTLTexture> ExportTexture(State &g, plume::RenderTexture *texture) {
  auto *vk_texture = static_cast<plume::VulkanTexture *>(texture);
  if (!vk_texture || vk_texture->vk == VK_NULL_HANDLE)
    return nil;
  VkExportMetalTextureInfoEXT info = {};
  info.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_TEXTURE_INFO_EXT;
  info.image = vk_texture->vk;
  info.plane = VK_IMAGE_ASPECT_PLANE_0_BIT;
  VkExportMetalObjectsInfoEXT objects = {};
  objects.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECTS_INFO_EXT;
  objects.pNext = &info;
  g.export_objects(g.vk_device, &objects);
  return info.mtlTexture;  // vulkan_metal.h types it id<MTLTexture> under Objective-C
}

void FreeTarget(VkTarget &t) {
  if (t.slot != kInvalidDescriptor)
    Video::FreeTextureSlotLocked(t.slot);
  if (t.view)
    Video::RetireLocked(std::move(t.view));
  if (t.texture)
    Video::RetireLocked(std::move(t.texture));
  t = VkTarget{};
}

const char *StorageName(MTLStorageMode m) {
  switch (m) {
    case MTLStorageModeShared: return "shared";
    case MTLStorageModePrivate: return "private";
    case MTLStorageModeMemoryless: return "memoryless";
    default: return "other";
  }
}

// Sized exactly as asked; kept while the size stays, released (Video::Retire: after the GPU is done) otherwise.
// build 9: on failure 'why' says which step failed and with what (descriptor, usage, storage), for perf.txt and the
// overlay.
bool EnsureTarget(State &g, VideoState &s, VkTarget &t, uint32_t w, uint32_t h, std::string &why) {
  if (t.texture && t.w == w && t.h == h)
    return true;
  FreeTarget(t);
  char buf[320];
  if (w == 0 || h == 0 || w > g.max_dim || h > g.max_dim) {
    std::snprintf(buf, sizeof(buf), "size %ux%u outside 1..%lu", w, h, (unsigned long)g.max_dim);
    why = buf;
    return false;
  }
  const plume::RenderFormat format = plume::RenderFormat::R16G16B16A16_FLOAT;
  // build 9 fix: plume's Vulkan back end maps RenderTextureFlag::STORAGE to VK_IMAGE_USAGE_STORAGE_BIT;
  // UNORDERED_ACCESS is the D3D12 flag and is ignored there. Builds 7/8 passed only UNORDERED_ACCESS, so MoltenVK
  // made the MTLTexture without MTLTextureUsageShaderWrite and the usage check below failed on every device
  // ("could not allocate the output texture"). COLOR_ATTACHMENT -> RenderTarget, SAMPLED -> ShaderRead,
  // STORAGE -> ShaderWrite: what MetalFX's outputTextureUsage and MPS's destination need.
  t.texture = s.device->createTexture(plume::RenderTextureDesc::Texture2D(
      w, h, 1, format,
      plume::RenderTextureFlag::RENDER_TARGET | plume::RenderTextureFlag::STORAGE |
          plume::RenderTextureFlag::UNORDERED_ACCESS));
  if (!t.texture || static_cast<plume::VulkanTexture *>(t.texture.get())->vk == VK_NULL_HANDLE) {
    std::snprintf(buf, sizeof(buf), "vmaCreateImage %ux%u RGBA16F (color attachment|storage|sampled) failed", w, h);
    why = buf;
    FreeTarget(t);
    return false;
  }
  t.view = t.texture->createTextureView(plume::RenderTextureViewDesc::Texture2D(format));
  t.mtl = ExportTexture(g, t.texture.get());
  if (!t.view || !t.mtl) {
    std::snprintf(buf, sizeof(buf), "%s %ux%u", !t.view ? "no image view for" : "vkExportMetalObjectsEXT gave no "
                                                                                  "MTLTexture for", w, h);
    why = buf;
    FreeTarget(t);
    return false;
  }
  const MTLTextureUsage need = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget;
  if ((t.mtl.usage & need) != need) {
    std::snprintf(buf, sizeof(buf), "MTLTexture %lux%lu format %lu usage 0x%lx lacks 0x%lx (storage %s)",
                  (unsigned long)t.mtl.width, (unsigned long)t.mtl.height, (unsigned long)t.mtl.pixelFormat,
                  (unsigned long)t.mtl.usage, (unsigned long)(need & ~t.mtl.usage), StorageName(t.mtl.storageMode));
    why = buf;
    FreeTarget(t);
    return false;
  }
  t.slot = Video::AllocateTextureSlotLocked();
  if (t.slot == kInvalidDescriptor) {
    why = "no free bindless texture slot";
    FreeTarget(t);
    return false;
  }
  Video::SetTextureSlotLocked(t.slot, t.texture.get(), t.view.get());
  t.w = w;
  t.h = h;
  std::snprintf(buf, sizeof(buf), "output scaler texture %ux%u: MTLTexture format %lu usage 0x%lx storage %s", w, h,
                (unsigned long)t.mtl.pixelFormat, (unsigned long)t.mtl.usage, StorageName(t.mtl.storageMode));
  mk9::perf::Event("%s", buf);
  mk9::hitch::Line(buf);
  return true;
}

void DropScaler(State &g) {
  g.scaler = nil;
  g.in_w = g.in_h = g.sc_w = g.sc_h = 0;
  g.in_format = MTLPixelFormatInvalid;
}

void FreeAll(State &g) {
  DropScaler(g);
  FreeTarget(g.output);
  FreeTarget(g.screen);
  g.halves = nil;
}

bool Init(State &g, VideoState &s) {
  g.checked = true;
  auto *vk_device = static_cast<plume::VulkanDevice *>(s.device.get());
  auto *vk_queue = static_cast<plume::VulkanCommandQueue *>(s.queue.get());
  if (!vk_device || !vk_queue || !vk_queue->queue) {
    g.unavailable = true;
    SetStatus(g, "Output scaler off: no Vulkan device (plain bilinear scan-out)");
    return false;
  }
  g.vk_device = vk_device->vk;
  g.export_objects =
      reinterpret_cast<PFN_vkExportMetalObjectsEXT>(vkGetDeviceProcAddr(g.vk_device, "vkExportMetalObjectsEXT"));
  if (!g.export_objects) {
    g.unavailable = true;
    SetStatus(g, "Output scaler off: VK_EXT_metal_objects unavailable (plain bilinear scan-out)");
    return false;
  }
  VkExportMetalDeviceInfoEXT dev_info = {};
  dev_info.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_DEVICE_INFO_EXT;
  VkExportMetalCommandQueueInfoEXT queue_info = {};
  queue_info.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_COMMAND_QUEUE_INFO_EXT;
  queue_info.pNext = &dev_info;
  queue_info.queue = vk_queue->queue->vk;
  VkExportMetalObjectsInfoEXT objects = {};
  objects.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECTS_INFO_EXT;
  objects.pNext = &queue_info;
  g.export_objects(g.vk_device, &objects);
  g.device = dev_info.mtlDevice;
  g.queue = queue_info.mtlCommandQueue;
  if (!g.device || !g.queue) {
    g.unavailable = true;
    SetStatus(g, "Output scaler off: MoltenVK did not export its MTLDevice / MTLCommandQueue");
    return false;
  }
  // Apple2+ GPUs (every arm64 iPhone) take 16384-texel 2D textures from Apple3 (A9) on.
  g.max_dim = [g.device supportsFamily:MTLGPUFamilyApple3] ? 16384 : 8192;
  g.mps_ok = MPSSupportsMTLDevice(g.device);
  if (g.mps_ok)
    g.bilinear = [[MPSImageBilinearScale alloc] initWithDevice:g.device];
  if (@available(iOS 16.0, *)) {
    g.metalfx_ok = [MTLFXSpatialScalerDescriptor supportsDevice:g.device];
  }
  REXLOG_WARN("[ios] Output scaler on {}: MetalFX spatial {}, MPS {}, max texture {}", [g.device.name UTF8String],
              g.metalfx_ok ? "supported" : "not supported (needs iOS 16 and supportsDevice:)",
              g.mps_ok ? "yes" : "no", (unsigned long)g.max_dim);
  mk9::perf::Event("output scaler: GPU %s, [MTLFXSpatialScalerDescriptor supportsDevice:] %s, MPS %s, ios_upscaler %s, "
                   "ios_output_resolution %s",
                   [g.device.name UTF8String], g.metalfx_ok ? "YES" : "NO", g.mps_ok ? "yes" : "no",
                   REXCVAR_GET(ios_upscaler).c_str(), REXCVAR_GET(ios_output_resolution).c_str());
  return true;
}

// (Re)creates the MetalFX scaler for this input / output size and input format.
bool EnsureScaler(State &g, id<MTLTexture> input, NSUInteger in_w, NSUInteger in_h, NSUInteger out_w,
                  NSUInteger out_h) API_AVAILABLE(ios(16.0)) {
  if (g.scaler && g.in_w == in_w && g.in_h == in_h && g.sc_w == out_w && g.sc_h == out_h &&
      g.in_format == input.pixelFormat)
    return true;
  DropScaler(g);
  MTLFXSpatialScalerDescriptor *d = [MTLFXSpatialScalerDescriptor new];
  d.inputWidth = in_w;
  d.inputHeight = in_h;
  d.outputWidth = out_w;
  d.outputHeight = out_h;
  d.colorTextureFormat = input.pixelFormat;
  d.outputTextureFormat = MTLPixelFormatRGBA16Float;
  d.colorProcessingMode = MTLFXSpatialScalerColorProcessingModePerceptual;
  id<MTLFXSpatialScaler> scaler = [d newSpatialScalerWithDevice:g.device];
  if (!scaler)
    return false;
  g.scaler = scaler;
  g.in_w = in_w;
  g.in_h = in_h;
  g.sc_w = out_w;
  g.sc_h = out_h;
  g.in_format = input.pixelFormat;
  return true;
}

void EncodeBilinear(State &g, id<MTLCommandBuffer> cb, id<MTLTexture> src, uint32_t src_w, uint32_t src_h,
                    id<MTLTexture> dst, uint32_t dst_w, uint32_t dst_h) {
  // dst = src * scale + translate over the frame's region (src_w x src_h from the texture's origin).
  MPSScaleTransform t;
  t.scaleX = double(dst_w) / double(src_w);
  t.scaleY = double(dst_h) / double(src_h);
  t.translateX = 0.0;
  t.translateY = 0.0;
  g.bilinear.scaleTransform = &t;
  [g.bilinear encodeToCommandBuffer:cb sourceTexture:src destinationTexture:dst];
  g.bilinear.scaleTransform = nullptr;
}

// The output height for ios_output_resolution, 0 = native.
uint32_t OutputHeightSetting() {
  const std::string o = REXCVAR_GET(ios_output_resolution);
  return o == "720p" ? 720u : o == "1080p" ? 1080u : o == "1440p" ? 1440u : o == "2160p" ? 2160u : 0u;
}

}  // namespace

bool UpscaleForPresentLocked(VideoState &s, const PresentImage &image, uint32_t target_w, uint32_t target_h,
                             PresentImage &out) {
  State &g = G();
  if (g.unavailable)
    return false;
  if (!g.checked && !Init(g, s))
    return false;
  if (!image.texture || !image.layout || target_w == 0 || target_h == 0)
    return false;
  const uint32_t src_w = image.source_width ? image.source_width : image.width;
  const uint32_t src_h = image.source_height ? image.source_height : image.height;
  if (src_w == 0 || src_h == 0)
    return false;

  // Output size: native = the frame's size on this drawable; otherwise the chosen height at the frame's aspect.
  uint32_t out_w = target_w, out_h = target_h;
  if (const uint32_t oh = OutputHeightSetting()) {
    out_h = oh;
    out_w = uint32_t(std::lround(double(oh) * double(src_w) / double(src_h)));
  }
  out_w = std::min<uint32_t>(out_w, uint32_t(g.max_dim));
  out_h = std::min<uint32_t>(out_h, uint32_t(g.max_dim));
  const bool supersample = out_w > target_w || out_h > target_h;
  const bool want_metalfx = REXCVAR_GET(ios_upscaler) == "metalfx";
  const bool upscale = out_w > src_w || out_h > src_h;
  const bool same = out_w == src_w && out_h == src_h;
  const bool use_metalfx = want_metalfx && g.metalfx_ok && !g.metalfx_failed && upscale && out_w >= src_w &&
                           out_h >= src_h;
  const bool stage1 = !same || supersample;  // supersampling needs the output as a texture of its own
  const char *why_not_metalfx = !want_metalfx       ? "bilinear chosen"
                                : !g.metalfx_ok     ? "MetalFX not supported here"
                                : g.metalfx_failed  ? "MetalFX failed earlier"
                                : !upscale || same  ? "render >= output"
                                                    : "";

  char line[200];
  // bilinear (or MetalFX with nothing to upscale) and an output the screen's size: the plain scan-out does it all.
  if (!use_metalfx && same && !supersample) {
    FreeAll(g);
    std::snprintf(line, sizeof(line), "Output %ux%u = render, bilinear scan-out to %ux%u (%s)", out_w, out_h, target_w,
                  target_h, why_not_metalfx);
    SetStatus(g, line);
    return false;
  }
  if (!use_metalfx && !same && !supersample && out_w == target_w && out_h == target_h) {
    // bilinear render -> native output is exactly the plain scan-out's bilinear: no extra pass.
    FreeAll(g);
    std::snprintf(line, sizeof(line), "Bilinear %ux%u -> %ux%u in the scan-out (%s)", src_w, src_h, target_w, target_h,
                  why_not_metalfx);
    SetStatus(g, line);
    return false;
  }
  if (!g.mps_ok && (!use_metalfx || supersample)) {
    SetStatus(g, "Output scaler: Metal Performance Shaders unavailable, plain bilinear scan-out");
    FreeAll(g);
    return false;
  }

  id<MTLTexture> input = ExportTexture(g, image.texture);
  if (!input || input.textureType != MTLTextureType2D || input.sampleCount != 1) {
    g.unavailable = true;
    FreeAll(g);
    SetStatus(g, "Output scaler off: frame texture is not a single-sampled 2D MTLTexture (plain scan-out)");
    return false;
  }

  // Textures for the stages in use; anything not in use is released.
  if (stage1) {
    std::string why;
    if (!EnsureTarget(g, s, g.output, out_w, out_h, why)) {
      FreeAll(g);
      // Not retried every frame: the same failure would repeat (and log) 60 times a second.
      g.unavailable = true;
      SetStatus(g, "Output scaler off: output texture " + std::to_string(out_w) + "x" + std::to_string(out_h) +
                       " failed: " + why);
      return false;
    }
  } else {
    FreeTarget(g.output);
  }
  if (!use_metalfx)
    DropScaler(g);
  // Stage 2 chain: 2:1 halvings while the next one stays at least the screen size, then bilinear to the screen.
  std::vector<std::pair<uint32_t, uint32_t>> halves;
  if (supersample) {
    uint32_t w = out_w, h = out_h;
    while (w / 2 >= target_w && h / 2 >= target_h) {
      w /= 2;
      h /= 2;
      halves.emplace_back(w, h);
    }
    std::string why;
    if (!EnsureTarget(g, s, g.screen, target_w, target_h, why)) {
      FreeAll(g);
      g.unavailable = true;
      SetStatus(g, "Output scaler off: screen-size texture failed: " + why);
      return false;
    }
    bool ok = g.halves && g.halves.count == halves.size();
    for (size_t i = 0; ok && i < halves.size(); ++i)
      ok = g.halves[i].width == halves[i].first && g.halves[i].height == halves[i].second;
    if (!ok) {
      g.halves = [NSMutableArray array];
      for (auto [w2, h2] : halves) {
        MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                                                      width:w2
                                                                                     height:h2
                                                                                  mipmapped:NO];
        td.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
        td.storageMode = MTLStorageModePrivate;
        id<MTLTexture> t = [g.device newTextureWithDescriptor:td];
        if (!t) {
          FreeAll(g);
          SetStatus(g, "Output scaler: could not allocate the supersampling chain, plain scan-out");
          return false;
        }
        [g.halves addObject:t];
      }
    }
  } else {
    FreeTarget(g.screen);
    g.halves = nil;
  }

  if (use_metalfx) {
    bool ok = false;
    char fail[320] = "";
    if (@available(iOS 16.0, *)) {
      if (!EnsureScaler(g, input, src_w, src_h, out_w, out_h)) {
        std::snprintf(fail, sizeof(fail),
                      "newSpatialScalerWithDevice: nil for input %ux%u format %lu -> output %ux%u RGBA16Float", src_w,
                      src_h, (unsigned long)input.pixelFormat, out_w, out_h);
      } else {
        id<MTLFXSpatialScaler> sc = (id<MTLFXSpatialScaler>)g.scaler;
        const MTLTextureUsage in_need = sc.colorTextureUsage, out_need = sc.outputTextureUsage;
        if ((input.usage & in_need) != in_need) {
          std::snprintf(fail, sizeof(fail), "frame texture usage 0x%lx lacks the scaler's colorTextureUsage 0x%lx",
                        (unsigned long)input.usage, (unsigned long)in_need);
        } else if ((g.output.mtl.usage & out_need) != out_need) {
          std::snprintf(fail, sizeof(fail), "output usage 0x%lx lacks the scaler's outputTextureUsage 0x%lx",
                        (unsigned long)g.output.mtl.usage, (unsigned long)out_need);
        } else {
          ok = true;
          if (g.frames == 0 || g.last_config != "mfx") {
            g.last_config = "mfx";
            mk9::perf::Event("MetalFX spatial scaler made: %ux%u (format %lu, usage 0x%lx) -> %ux%u (usage 0x%lx, "
                             "storage %s); scaler wants color 0x%lx, output 0x%lx",
                             src_w, src_h, (unsigned long)input.pixelFormat, (unsigned long)input.usage, out_w, out_h,
                             (unsigned long)g.output.mtl.usage, StorageName(g.output.mtl.storageMode),
                             (unsigned long)in_need, (unsigned long)out_need);
          }
        }
      }
    }
    if (!ok) {
      g.metalfx_failed = true;
      DropScaler(g);
      REXLOG_WARN("[ios] MetalFX scaler {}x{} -> {}x{} could not be made ({}); bilinear from now on", src_w, src_h,
                  out_w, out_h, fail);
      mk9::perf::Event("MetalFX failed: %s; bilinear from now on", fail);
      mk9::hitch::Line((std::string("[scaler] MetalFX failed: ") + fail).c_str());
      if (!g.mps_ok) {
        FreeAll(g);
        return false;
      }
    }
  }
  const bool metalfx_now = use_metalfx && g.scaler != nil;

  plume::RenderCommandList *cmd = s.command_list;
  if (*image.layout != plume::RenderTextureLayout::SHADER_READ) {
    cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                  plume::RenderTextureBarrier(image.texture, plume::RenderTextureLayout::SHADER_READ));
    *image.layout = plume::RenderTextureLayout::SHADER_READ;
  }
  // The scene (and the barrier above) go to the queue now; the Metal work follows on the same MTLCommandQueue.
  if (!Video::SubmitPartLocked()) {
    g.unavailable = true;
    SetStatus(g, "Output scaler off: could not split the frame's command list");
    return false;
  }
  id<MTLCommandBuffer> cb = [g.queue commandBuffer];
  if (!cb) {
    SetStatus(g, "Output scaler: no MTLCommandBuffer this frame");
    return false;  // the frame goes on in the new list with the plain scan-out
  }
  cb.label = @"MK9 output scaler";

  // Stage 1: render -> output.
  id<MTLTexture> stage = input;
  uint32_t stage_w = src_w, stage_h = src_h;
  if (stage1) {
    if (metalfx_now) {
      if (@available(iOS 16.0, *)) {
        id<MTLFXSpatialScaler> scaler = g.scaler;
        scaler.colorTexture = input;
        scaler.outputTexture = g.output.mtl;
        scaler.inputContentWidth = src_w;
        scaler.inputContentHeight = src_h;
        [scaler encodeToCommandBuffer:cb];
      }
    } else {
      EncodeBilinear(g, cb, input, src_w, src_h, g.output.mtl, out_w, out_h);
    }
    stage = g.output.mtl;
    stage_w = out_w;
    stage_h = out_h;
  }
  // Stage 2: supersampled output -> the screen's size.
  if (supersample) {
    for (id<MTLTexture> half in g.halves) {
      EncodeBilinear(g, cb, stage, stage_w, stage_h, half, uint32_t(half.width), uint32_t(half.height));
      stage = half;
      stage_w = uint32_t(half.width);
      stage_h = uint32_t(half.height);
    }
    EncodeBilinear(g, cb, stage, stage_w, stage_h, g.screen.mtl, target_w, target_h);
  }
  [cb commit];
  ++g.frames;

  VkTarget &shown = supersample ? g.screen : g.output;
  cmd = s.command_list;
  if (shown.layout != plume::RenderTextureLayout::SHADER_READ) {
    cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                  plume::RenderTextureBarrier(shown.texture.get(), plume::RenderTextureLayout::SHADER_READ));
    shown.layout = plume::RenderTextureLayout::SHADER_READ;
  }
  // build 9 (owner's wording): "MetalFX: ON in WxH -> out WxH" when the scaler ran this frame.
  std::snprintf(line, sizeof(line), "%s in %ux%u -> out %ux%u%s, screen %ux%u",
                metalfx_now ? "MetalFX: ON" : "MetalFX: OFF, bilinear", src_w, src_h, out_w, out_h,
                supersample ? ", supersampled (box) to the screen" : "", target_w, target_h);
  g_metalfx_on.store(metalfx_now, std::memory_order_relaxed);
  std::string full = line;
  if (!metalfx_now && want_metalfx)
    full += std::string(" (MetalFX: ") + (why_not_metalfx[0] ? why_not_metalfx : "failed") + ")";
  SetStatus(g, full);

  out = image;
  out.texture = shown.texture.get();
  out.layout = &shown.layout;
  out.descriptor = shown.slot;
  out.width = shown.w;
  out.height = shown.h;
  out.source_width = shown.w;
  out.source_height = shown.h;
  return true;
}

bool MetalFxOn() {
  return g_metalfx_on.load(std::memory_order_relaxed);
}

const char *StatusLine() {
  return g_status_line;
}

}  // namespace renut::gpu::metalfx
