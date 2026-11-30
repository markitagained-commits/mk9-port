/**
 * @file    gpu/backend/metalfx_ios.h
 * @brief   ios-port (2026-11-30): MetalFX spatial upscaling of the game's frame for the final present (iOS only).
 *
 * The scene renders at the internal resolution (renut_resolution); MetalFX's spatial scaler upscales it to the size
 * the frame takes on screen, and the normal scan-out then samples that image 1:1. Runtime-gated: ios_upscaler =
 * "metalfx" and [MTLFXSpatialScalerDescriptor supportsDevice:] (iOS 16+, Apple GPUs from the A13 on per Apple's
 * MetalFX documentation; the iPhone XR's A12 reports NO). Anything unsupported or failing falls back, silently and
 * for the rest of the session, to the plain bilinear scan-out.
 */
#pragma once

#include <cstdint>

namespace plume {
struct RenderTexture;
}

namespace renut::gpu {

struct VideoState;
struct PresentImage;

namespace metalfx {

// Called by PresentLocked with the frame about to be scanned out and the size it takes on screen (the fit's
// viewport, unclipped). When MetalFX is active and the frame is smaller than that, ends the open command list
// (Video::SubmitPartLocked), encodes the MetalFX upscale on MoltenVK's own MTLCommandQueue (in queue order between
// the scene and the present pass), and fills `out` with the upscaled image to scan out instead. Returns false (and
// leaves `out` alone) when the plain path should be used. Caller holds s.mutex; the open list is the frame's.
bool UpscaleForPresentLocked(VideoState &s, const PresentImage &image, uint32_t target_w, uint32_t target_h,
                             PresentImage &out);

// One line for the log / perf report: "MetalFX spatial 960x540 -> 1792x1008" or why it is off.
const char *StatusLine();

} // namespace metalfx
} // namespace renut::gpu
