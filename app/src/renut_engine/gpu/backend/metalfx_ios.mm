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
 */
#include "renut_engine/gpu/backend/metalfx_ios.h"

#include <cmath>
#include <cstdio>
#include <memory>
#include <string>

#include <rex/cvar.h>
#include <rex/logging.h>

#include <plume_vulkan.h>

#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/log.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>

REXCVAR_DEFINE_STRING(ios_upscaler, "metalfx", "MK9/iOS",
                      "Final picture upscaler: metalfx (Apple MetalFX spatial upscaling where the GPU supports it, "
                      "plain bilinear otherwise) or bilinear")
    .allowed({"metalfx", "bilinear"});

namespace renut::gpu::metalfx {

namespace {

struct State {
  bool checked = false;
  bool failed = false;  // off for the rest of the session
  std::string status = "MetalFX: not used yet";
  VkDevice vk_device = VK_NULL_HANDLE;
  PFN_vkExportMetalObjectsEXT export_objects = nullptr;
  id<MTLDevice> device = nil;
  id<MTLCommandQueue> queue = nil;
  id scaler = nil;  // id<MTLFXSpatialScaler>, iOS 16+
  NSUInteger in_w = 0, in_h = 0, out_w = 0, out_h = 0;
  MTLPixelFormat in_format = MTLPixelFormatInvalid;
  std::unique_ptr<plume::RenderTexture> output;
  std::unique_ptr<plume::RenderTextureView> output_view;
  plume::RenderTextureLayout output_layout = plume::RenderTextureLayout::UNKNOWN;
  uint32_t output_slot = kInvalidDescriptor;
  id<MTLTexture> output_mtl = nil;
  uint64_t frames = 0;
};

State &G() {
  static State state;
  return state;
}

void Fail(State &g, const std::string &why) {
  g.failed = true;
  g.status = "MetalFX off: " + why + " (bilinear present)";
  REXLOG_WARN("[ios] {}", g.status);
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
  return (__bridge id<MTLTexture>)info.mtlTexture;
}

bool Init(State &g, VideoState &s) {
  g.checked = true;
  if (REXCVAR_GET(ios_upscaler) != "metalfx") {
    g.failed = true;
    g.status = "MetalFX off: ios_upscaler = bilinear";
    REXLOG_WARN("[ios] {}", g.status);
    return false;
  }
  if (@available(iOS 16.0, *)) {
  } else {
    Fail(g, "needs iOS 16");
    return false;
  }
  auto *vk_device = static_cast<plume::VulkanDevice *>(s.device.get());
  auto *vk_queue = static_cast<plume::VulkanCommandQueue *>(s.queue.get());
  if (!vk_device || !vk_queue || !vk_queue->queue) {
    Fail(g, "no Vulkan device");
    return false;
  }
  g.vk_device = vk_device->vk;
  g.export_objects =
      reinterpret_cast<PFN_vkExportMetalObjectsEXT>(vkGetDeviceProcAddr(g.vk_device, "vkExportMetalObjectsEXT"));
  if (!g.export_objects) {
    Fail(g, "VK_EXT_metal_objects unavailable");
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
  g.device = (__bridge id<MTLDevice>)dev_info.mtlDevice;
  g.queue = (__bridge id<MTLCommandQueue>)queue_info.mtlCommandQueue;
  if (!g.device || !g.queue) {
    Fail(g, "MoltenVK did not export its MTLDevice / MTLCommandQueue");
    return false;
  }
  if (@available(iOS 16.0, *)) {
    if (![MTLFXSpatialScalerDescriptor supportsDevice:g.device]) {
      Fail(g, std::string("MTLFXSpatialScalerDescriptor supportsDevice: NO on ") + [g.device.name UTF8String]);
      return false;
    }
  }
  g.status = std::string("MetalFX spatial supported on ") + [g.device.name UTF8String];
  REXLOG_WARN("[ios] {}", g.status);
  return true;
}

// (Re)creates the scaler and its output for this input / output size and format.
bool EnsureScaler(State &g, VideoState &s, id<MTLTexture> input, NSUInteger in_w, NSUInteger in_h, NSUInteger out_w,
                  NSUInteger out_h) API_AVAILABLE(ios(16.0)) {
  if (g.scaler && g.in_w == in_w && g.in_h == in_h && g.out_w == out_w && g.out_h == out_h &&
      g.in_format == input.pixelFormat)
    return true;
  MTLFXSpatialScalerDescriptor *d = [MTLFXSpatialScalerDescriptor new];
  d.inputWidth = in_w;
  d.inputHeight = in_h;
  d.outputWidth = out_w;
  d.outputHeight = out_h;
  d.colorTextureFormat = input.pixelFormat;
  d.outputTextureFormat = MTLPixelFormatRGBA16Float;
  d.colorProcessingMode = MTLFXSpatialScalerColorProcessingModePerceptual;
  id<MTLFXSpatialScaler> scaler = [d newSpatialScalerWithDevice:g.device];
  if (!scaler) {
    Fail(g, "scaler creation failed");
    return false;
  }
  // The output is a Vulkan image (the scan-out samples it through the bindless set): storage + colour attachment
  // usage give the MTLTexture ShaderWrite + RenderTarget, which covers the scaler's outputTextureUsage.
  if (g.output) {
    if (g.output_slot != kInvalidDescriptor)
      Video::FreeTextureSlotLocked(g.output_slot);
    Video::RetireLocked(std::move(g.output_view));
    Video::RetireLocked(std::move(g.output));
    g.output_slot = kInvalidDescriptor;
    g.output_mtl = nil;
  }
  const plume::RenderFormat format = plume::RenderFormat::R16G16B16A16_FLOAT;
  g.output = s.device->createTexture(plume::RenderTextureDesc::Texture2D(
      uint32_t(out_w), uint32_t(out_h), 1, format,
      plume::RenderTextureFlag::RENDER_TARGET | plume::RenderTextureFlag::UNORDERED_ACCESS));
  if (!g.output) {
    Fail(g, "output allocation failed");
    return false;
  }
  g.output_view = g.output->createTextureView(plume::RenderTextureViewDesc::Texture2D(format));
  g.output_layout = plume::RenderTextureLayout::UNKNOWN;
  g.output_mtl = ExportTexture(g, g.output.get());
  if (!g.output_view || !g.output_mtl ||
      (g.output_mtl.usage & scaler.outputTextureUsage) != scaler.outputTextureUsage) {
    Fail(g, "output texture not usable by MetalFX");
    return false;
  }
  g.output_slot = Video::AllocateTextureSlotLocked();
  if (g.output_slot == kInvalidDescriptor) {
    Fail(g, "no bindless slot for the output");
    return false;
  }
  Video::SetTextureSlotLocked(g.output_slot, g.output.get(), g.output_view.get());
  g.scaler = scaler;
  g.in_w = in_w;
  g.in_h = in_h;
  g.out_w = out_w;
  g.out_h = out_h;
  g.in_format = input.pixelFormat;
  char line[160];
  std::snprintf(line, sizeof(line), "MetalFX spatial %lux%lu -> %lux%lu (%s)", (unsigned long)in_w,
                (unsigned long)in_h, (unsigned long)out_w, (unsigned long)out_h, [g.device.name UTF8String]);
  g.status = line;
  REXLOG_WARN("[ios] {}", g.status);
  return true;
}

}  // namespace

bool UpscaleForPresentLocked(VideoState &s, const PresentImage &image, uint32_t target_w, uint32_t target_h,
                             PresentImage &out) {
  State &g = G();
  if (g.failed)
    return false;
  if (!g.checked && !Init(g, s))
    return false;
  if (!image.texture || !image.layout || target_w == 0 || target_h == 0)
    return false;
  const uint32_t src_w = image.source_width ? image.source_width : image.width;
  const uint32_t src_h = image.source_height ? image.source_height : image.height;
  // Only an upscale; MetalFX's spatial scaler handles up to 2x+ ratios well, a same-size frame needs nothing.
  if (src_w == 0 || src_h == 0 || (src_w >= target_w && src_h >= target_h))
    return false;
  if (@available(iOS 16.0, *)) {
    id<MTLTexture> input = ExportTexture(g, image.texture);
    if (!input || input.textureType != MTLTextureType2D || input.sampleCount != 1) {
      Fail(g, "frame texture is not a single-sampled 2D MTLTexture");
      return false;
    }
    if (!EnsureScaler(g, s, input, src_w, src_h, target_w, target_h))
      return false;

    plume::RenderCommandList *cmd = s.command_list;
    if (*image.layout != plume::RenderTextureLayout::SHADER_READ) {
      cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                    plume::RenderTextureBarrier(image.texture, plume::RenderTextureLayout::SHADER_READ));
      *image.layout = plume::RenderTextureLayout::SHADER_READ;
    }
    // The scene (and the barrier above) go to the queue now; MetalFX follows on the same MTLCommandQueue.
    if (!Video::SubmitPartLocked()) {
      Fail(g, "could not split the frame's command list");
      return false;
    }
    id<MTLCommandBuffer> cb = [g.queue commandBuffer];
    if (!cb) {
      Fail(g, "no MTLCommandBuffer");
      return false;
    }
    cb.label = @"MK9 MetalFX spatial";
    id<MTLFXSpatialScaler> scaler = g.scaler;
    scaler.colorTexture = input;
    scaler.outputTexture = g.output_mtl;
    scaler.inputContentWidth = src_w;
    scaler.inputContentHeight = src_h;
    [scaler encodeToCommandBuffer:cb];
    [cb commit];
    ++g.frames;

    // The present pass (recorded next in the new list) samples the MetalFX output.
    cmd = s.command_list;
    if (g.output_layout != plume::RenderTextureLayout::SHADER_READ) {
      cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                    plume::RenderTextureBarrier(g.output.get(), plume::RenderTextureLayout::SHADER_READ));
      g.output_layout = plume::RenderTextureLayout::SHADER_READ;
    }
    out = image;
    out.texture = g.output.get();
    out.layout = &g.output_layout;
    out.descriptor = g.output_slot;
    out.width = target_w;
    out.height = target_h;
    out.source_width = target_w;
    out.source_height = target_h;
    return true;
  }
  return false;
}

const char *StatusLine() {
  return G().status.c_str();
}

}  // namespace renut::gpu::metalfx
