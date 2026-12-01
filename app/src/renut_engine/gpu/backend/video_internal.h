/**
 * @file    gpu/backend/video_internal.h
 * @brief   Frame-ring helpers shared by video.cpp and present.cpp.
 *          All require State().mutex to be held.
 */
#pragma once

#include <string>

#include "renut_engine/gpu/backend/video.h"

#if defined(__SWITCH__)
// mk9-nx (from usf4-nx): whether the Thorhax intro still draws on the window (the SDK's output hold,
// windowed_app_context_switch.h).
extern "C" bool RexSwitchOutputHeld(void);
#endif

namespace renut::gpu::detail {

// (Re)builds swapchain framebuffers and per-image present semaphores.
bool BuildSwapChainTargets(VideoState &s);

// mk9-nx (from usf4-nx): makes the swapchain on s.swap_window with its targets (CreateHostDevice, or PresentLocked after
// the Thorhax intro).
bool CreateSwapChainLocked(VideoState &s);

// android-port (2026-11-29): the format of the swap chain's images (what the present pipeline, the overlay and the
// frame capture render to): the swap chain's own when it says, else the one asked for (B8G8R8A8_UNORM).
plume::RenderFormat SwapChainFormat(const VideoState &s);

// Frees everything retired into 'slot' and rewinds its upload ring. Only once
// the slot's fence has been waited.
void DrainSlot(VideoState &s, uint32_t slot);

// Waits every submitted slot's fence (resize / shutdown).
void WaitAllSubmitted(VideoState &s);

// Ends and submits the open list for the current slot, then moves to the next
// slot, waiting its fence and draining it.
void SubmitAndAdvance(VideoState &s, plume::RenderCommandSemaphore *wait,
                      plume::RenderCommandSemaphore *signal);

// Completes draw work recorded ahead of its data (draw.cpp) and closes any
// open render pass state before the list is ended.
void FinishRecordingLocked(VideoState &s);

// Submits the open list, waits for the GPU to finish it and opens a new list
// in the same slot: for results the CPU needs before recording goes on.
void SubmitAndWaitLocked(VideoState &s);

// android-port (tester vc13, mk9_split_present): before the present acquires a swapchain image, the frame's work so
// far goes to the GPU in its own submission (no semaphore, no fence: the slot's last submission carries the fence) and
// the present pass records into a kick list of the slot. The work then never waits behind the acquire semaphore (a
// driver that holds a whole submission until its wait semaphore signals would keep the GPU idle until the display
// gives an image back), and the GPU time splits into work and present. False when nothing was split.
bool SubmitFrameWorkLocked(VideoState &s);

// Waits for a slot's submitted list, if it has one (its fence is waited only
// once), ahead of the slot's reuse.
void WaitSlotLocked(VideoState &s, uint32_t slot);

// banjo-nx (2026-10-20, input latency, banjo_deko3d_latency_trim): after the frame's present, holds the render thread
// until the GPU has finished all but the frame's last part (video.cpp); its 10 s report line (empty when off).
void LatencyTrimLocked(VideoState &s);
std::string LatencyTrimReport();  // atomics: any thread

// Once a slot's lists have finished: writes the results of its memexport
// draws to guest memory (draw.cpp).
void CompleteMemExportsLocked(uint32_t slot);

// Once a slot's lists have finished: the cached vertex and index copies freed
// while it recorded can be reused (draw.cpp).
void ReleaseCacheCopiesLocked(uint32_t slot);

// A new descriptor set for stream_convert_cs (its buffers unset).
std::unique_ptr<plume::RenderDescriptorSet> CreateStreamConvertSet(VideoState &s);
// A new descriptor set for target_readback_cs's words buffer (unset).
std::unique_ptr<plume::RenderDescriptorSet> CreateTargetReadbackSet(VideoState &s);
// Right after the current list begins / before it ends: its GPU timestamps.
void BeginListTiming(VideoState &s);
void EndListTiming(VideoState &s, bool last_in_frame);

} // namespace renut::gpu::detail
