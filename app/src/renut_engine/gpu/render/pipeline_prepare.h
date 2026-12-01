/**
 * @file    gpu/render/pipeline_prepare.h
 * @brief   ios-port (build 9): the "Preparing shaders" step's interface, without the renderer's headers.
 *
 * The app target (mk9_prepare_shaders.cpp) only needs the progress counters and the blocking call; pipeline.h pulls in
 * plume and the backend, whose include directories belong to the renderer target (mk9_renut_gpu), not the app.
 * Implemented in pipeline.cpp.
 */
#pragma once

#include <atomic>
#include <cstdint>

namespace renut::gpu {

// Every listed pipeline (this device's list and the shipped seed) built before the game starts, on every core.
// Blocking; call after StartPipelinePrebuild from a thread that is not the render thread. 'progress' is updated as it
// goes (any thread may read it).
struct PrepareProgress {
  std::atomic<uint32_t> total{0}, done{0}, kept{0}, released{0}, failed{0}, threads{0}, own{0}, seed{0};
  std::atomic<double> seconds{0};
  std::atomic<bool> finished{false};
};
void PreparePipelines(PrepareProgress &progress);

}  // namespace renut::gpu
