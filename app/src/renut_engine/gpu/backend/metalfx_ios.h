/**
 * @file    gpu/backend/metalfx_ios.h
 * @brief   ios-port (2026-11-30): MetalFX spatial upscaling of the game's frame for the final present (iOS only).
 *
 * The scene renders at the render resolution (renut_resolution); the output resolution (ios_output_resolution:
 * native = the frame's size on this drawable, or 720p..2160p) is reached with MetalFX spatial (ios_upscaler =
 * metalfx, [MTLFXSpatialScalerDescriptor supportsDevice:] on iOS 16+, render < output) or bilinear (MPS); an output
 * larger than the screen is box-filtered down to it (supersampling). The scan-out then samples the result. Anything
 * unsupported or failing falls back to bilinear, or to the plain bilinear scan-out. See metalfx_ios.mm.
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
// viewport, unclipped). When the output setting needs a pass of its own (MetalFX, a non-native output or
// supersampling), ends the open command list
// (Video::SubmitPartLocked), encodes the scaling on MoltenVK's own MTLCommandQueue (in queue order between
// the scene and the present pass), and fills `out` with the scaled image to scan out instead. Returns false (and
// leaves `out` alone) when the plain path should be used. Caller holds s.mutex; the open list is the frame's.
bool UpscaleForPresentLocked(VideoState &s, const PresentImage &image, uint32_t target_w, uint32_t target_h,
                             PresentImage &out);

// One line for the log / perf report: "MetalFX spatial 960x540 -> 1472x828, screen 1472x828", the bilinear /
// supersampling path, or why MetalFX is not used.
const char *StatusLine();

// build 9: the MetalFX scaler ran on the last frame (the compact overlay's "MFX on").
bool MetalFxOn();

} // namespace metalfx
} // namespace renut::gpu
