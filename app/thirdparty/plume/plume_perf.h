// android-port (2026-11-29, tester vc8): the counters of the built-in profiler (app/src/renut_engine/perf/mk9_perf.cpp,
// logs/perf.txt). Header only: C++17 inline variables, so plume, Renut's renderer and the app share one copy in
// libmain.so. Counting is off (one relaxed load and a branch) until the profiler turns it on; the GPU allocation gauges
// are always kept (two relaxed adds per allocation).
#pragma once

#include <atomic>
#include <cstdint>
#include <ctime>

namespace plume::perf {

enum Counter : uint32_t {
  // Vulkan calls (plume_vulkan.cpp), per window.
  kDraws = 0,             // vkCmdDraw + vkCmdDrawIndexed
  kPipelineBindCalls,     // setPipeline calls
  kPipelineBinds,         // of them, a vkCmdBindPipeline (a different pipeline than the bound one)
  kDescriptorWrites,      // vkUpdateDescriptorSets writes
  kDescriptorWriteNs,     //   and their time
  kDescriptorSetBinds,    // vkCmdBindDescriptorSets
  kSubmits,               // vkQueueSubmit
  kSubmitNs,              //   and their time (incl. the queue lock)
  kBufferCopies,          // vkCmdCopyBuffer
  kTextureCopies,         // vkCmdCopyBufferToImage (texture uploads)
  kPipelinesCreated,      // vkCreateGraphicsPipelines / vkCreateComputePipelines
  kPipelineCreateNs,      //   and their time (shader stutter)
  kPipelineCreateMaxNs,   //   the longest one (max, not a sum)
  kAcquireNs,             // vkAcquireNextImageKHR (blocked waiting for a swapchain image)
  kPresentNs,             // vkQueuePresentKHR
  kFenceWaitNs,           // vkWaitForFences (CPU waiting for the GPU)
  kFenceWaits,
  // Renut's renderer (render thread), per window.
  kDrawTranslateNs,       // DrawStateLocked: one guest draw translated to Vulkan (state, pipeline, descriptors, draw)
  kDrawTranslates,
  kPipelineLookups,       // GetPipelineLocked
  kPipelineMisses,        //   not built yet (a create or the generic stand-in)
  kTextureUploads,        // textures.cpp Upload (one texture, all its levels)
  kTextureReadNs,         // untile + convert/decode on the CPU (ReadLevel)
  kTextureReadBytes,      // host bytes written by ReadLevel
  kBcDecodeNs,            // of ReadLevel, levels decoded from BC on the CPU (the device has no BC)
  kBcDecodeBytes,
  kRenderItems,           // queued work items the render thread ran
  kPacingSleepNs,         // present.cpp: sleeping to the 60 fps pace
  kGameWaitNs,            // game thread waiting for the render thread (Swap, fences)
  kMovieFrames,           // cutscene frames decoded (mk9_movie.cpp)
  kMovieDecodeNs,
  // android-port (tester vc9): render passes and their attachments' load / store ops (plume_vulkan.cpp beginPassNow).
  kRenderPasses,          // vkCmdBeginRenderPass
  kLoadOpsLoad,           // attachments read from memory at the pass start (LOAD)
  kLoadOpsClear,          // started with LOAD_OP_CLEAR (a folded full clear or a discarded colour target)
  kLoadOpsDontCare,       // started with DONT_CARE (a discarded depth target)
  kStoreOpsStore,         // attachments written back at the pass end (STORE)
  kClearsFolded,          // full-target clears that became a load op instead of vkCmdClearAttachments
  kPassBreaksAvoided,     // setFramebuffer of the bound framebuffer, read-only no-op barriers: the pass stayed open
  kDescriptorSetBindsSkipped,  // binds of what was bound already (not sent)
  kDecodeJobs,            // BC decode slices run on the worker pool (format.cpp)
  kDecodeQueueMax,        //   the deepest the pool's queue got (max)
  kMovieUploads,          // cutscene frames uploaded to their guest texture (mk9_movie.cpp)
  // android-port (tester vc10)
  kPipelineCacheHits,     // pipeline creations the driver reported as found in the pipeline cache (creation feedback)
  kPipelineCacheMisses,   //   compiled from scratch
  kPipelineCacheUnknown,  //   no valid feedback from the driver
  kPassBreakFramebuffer,  // a render pass ended because another framebuffer was bound
  kPassBreakBarrier,      //   because a barrier touched an attachment or a texture the pass could not keep open for
  kPassBreakCopy,         //   for a copy / resolve / blit outside a pass
  kPassBreakClearOnly,    //   a pass whose only work was a clear (flushed at its end)
  kPassBreakOther,        //   command list end, queries, other
  kLoadsSkippedInvalid,   // attachments that would have LOADed but whose contents were known undefined (validity tracking)
  kStoresSkippedDepth,    // depth/stencil STORE turned into DONT_CARE (learned: its stores were never read)
  kDepthStoreMispredicts, //   a use that read a depth target whose last pass did not store it (learning off for it)
  kPassBreakSameTargets,  // of the framebuffer breaks, the new framebuffer had the very same attachments
  kPrebuildQueued,        // listed pipelines queued for the prebuild workers (their shaders made)
  kPrebuildBuilt,         //   built by a worker
  // android-port (tester vc11)
  kPassBreaksMerged,      // framebuffer changes over the very same attachments that continued the open pass
  // android-port (tester vc12): barriers recorded while a render pass was open, by what they were for.
  kBarrierAttachResolve,  // an attachment of the open pass to COPY/RESOLVE_SOURCE (a resolve or copy of the target)
  kBarrierAttachSample,   //   an attachment to SHADER_READ / DEPTH_READ (the target sampled next)
  kBarrierAttachOther,    //   an attachment to another layout
  kBarrierBuffer,         // buffer barriers (memexport, uploads)
  kBarrierFromRead,       // a texture not attached, leaving a read layout (re-upload, target prep of a sampled texture)
  kBarrierGeneral,        // a texture not attached, to or from GENERAL (compute / storage)
  kBarrierRedundant,      // of all of them: a texture already in that (non-read) layout
  kBarriersHoisted,       // texture barriers not touching the open pass moved before its begin (the pass stayed open)
  kBarrierHoistToRead,    //   of them, into SHADER_READ / DEPTH_READ (something written earlier, sampled now)
  kPassResumedAfterBarrier, // a pass begun on the same attachments as the pass a barrier had just ended (a split)
  kDrawsDroppedNoShader,  // draws skipped because a shader is in no shader cache (Renut draw.cpp)
  kCounterCount
};

// Gauges (not reset per window).
enum Gauge : uint32_t {
  kGpuBufferBytes = 0,
  kGpuBuffers,
  kGpuImageBytes,
  kGpuImages,
  kPipelineCacheLoadedBytes,
  kPipelineCacheSavedBytes,  // android-port (vc10): the cache file's size (loaded, then each save)
  kPipelineListRecords,      //   records in pipeline_list.bin at the start
  kGaugeCount
};

inline std::atomic<bool> g_on{false};
inline std::atomic<uint64_t> g_counters[kCounterCount];
inline std::atomic<int64_t> g_gauges[kGaugeCount];

inline bool On() { return g_on.load(std::memory_order_relaxed); }

inline void Add(Counter c, uint64_t v = 1) {
  if (On())
    g_counters[c].fetch_add(v, std::memory_order_relaxed);
}

inline void Max(Counter c, uint64_t v) {
  if (!On())
    return;
  uint64_t cur = g_counters[c].load(std::memory_order_relaxed);
  while (v > cur && !g_counters[c].compare_exchange_weak(cur, v, std::memory_order_relaxed)) {
  }
}

inline void AddGauge(Gauge g, int64_t delta) { g_gauges[g].fetch_add(delta, std::memory_order_relaxed); }

inline uint64_t NowNs() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
}

// Adds the scope's time to 'c' (and one to 'count' when given). No clock read while the profiler is off.
struct Scope {
  Counter c, count;
  uint64_t t0;
  explicit Scope(Counter c_, Counter count_ = kCounterCount) : c(c_), count(count_), t0(On() ? NowNs() : 0) {}
  ~Scope() {
    if (!t0)
      return;
    const uint64_t dt = NowNs() - t0;
    g_counters[c].fetch_add(dt, std::memory_order_relaxed);
    if (count != kCounterCount)
      g_counters[count].fetch_add(1, std::memory_order_relaxed);
  }
  Scope(const Scope &) = delete;
  Scope &operator=(const Scope &) = delete;
};

}  // namespace plume::perf
