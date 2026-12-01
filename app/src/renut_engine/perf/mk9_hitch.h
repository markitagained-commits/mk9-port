// ios-port (build 9): the hitch logger.
//
// Every game frame longer than mk9_hitch_log_ms (iOS default 18 ms) gets one line in logs/perf.txt saying what
// happened since the previous frame: pipelines compiled (and on which thread, and how long the longest took), draws
// skipped while a pipeline compiled in the background, BC textures decoded on the CPU (count, bytes, time), bytes
// uploaded to the GPU, memory warnings (with the footprint), audio underrun frames, and the render thread's busy time.
// Independent of the full profiler (mk9_perf): the counters are a few relaxed atomic adds at events that are already
// expensive (a pipeline build, a texture decode, an upload), nothing per draw. The lines are queued and written by a
// background thread once a second (no file I/O on the game thread).
#pragma once

#include <cstdint>

namespace mk9::hitch {

// A graphics pipeline was built: 'ns' it took; 'render_thread' when the render thread waited for it (a stall).
void CountPipelineBuilt(uint64_t ns, bool render_thread);
// A draw left out because its pipeline is compiling on a worker (mk9_async_pipelines; no stall, a missing draw).
void CountAsyncSkip();
// A texture level read from guest memory: 'decoded' = BC decoded on the CPU (the device has no BC).
void CountTextureRead(uint64_t bytes, uint64_t ns, bool decoded);
// Staging bytes copied to the GPU (texture uploads).
void CountUploadBytes(uint64_t bytes);
// The OS warned about memory (SDL_EVENT_LOW_MEMORY).
void OnMemoryWarning();
// The render thread finished a frame after 'busy_ms' of work.
void OnRenderFrame(double busy_ms);
// The game presented a frame 'frame_us' after the previous one (mk9_frame_counter.cpp, game thread).
void OnGameFrame(uint64_t frame_us, uint64_t frame_index);
// The game started its first frame (frames before it are boot, not counted).
bool Enabled();

// A line of its own in perf.txt (queued; written within a second). Any thread.
void Line(const char *text);
// The app's memory footprint in MB (iOS: phys_footprint, what jetsam counts; elsewhere RSS), -1 unknown.
int64_t FootprintMb();

// build 9: what the app is doing, for the 1 s breadcrumb (logs/breadcrumb.txt, read at the next launch when the app
// died) and the overlay. A static string ("preparing shaders", "game", ...); any thread.
void SetPhase(const char* phase);
const char* Phase();
// build 9: a swap chain present (every present, the guest's frames and overlay-only ones); any thread.
void CountPresent();
uint64_t Presents();
// build 9: game frames since start (OnGameFrame), for frames/s next to presents/s.
uint64_t GameFrames();
// build 9: set by the 1 s watcher from os_proc_available_memory (iOS): under 350 MB left before the app's limit
// (logged; shown on the overlay). Read by anything that can wait for memory.
void SetMemoryTight(bool tight);
bool MemoryTight();

// build 9 (iOS): the app is not active (home, app switcher, a call, Control Centre, a notification pulled down). The
// game thread stops at its next Swap (mk9::hitch::WaitWhilePaused from the frame pacing) and nothing is presented
// until the app is active again, so no GPU work is submitted in the background and the game resumes on the frame it
// stopped at. Any thread.
void SetAppPaused(bool paused);
bool AppPaused();
// Blocks the calling thread (the game thread, at its Swap) while the app is paused. Returns at once otherwise.
void WaitWhilePaused();

struct Totals {
  uint64_t hitches = 0;             // frames over the threshold
  uint64_t pipelines_built = 0;     // since start (workers included)
  uint64_t pipelines_stalled = 0;   //   of them, built on the render thread while a frame waited
  uint64_t async_skips = 0;         // draws left out while their pipeline compiled
  uint64_t memory_warnings = 0;
  uint32_t threshold_ms = 0;
};
Totals GetTotals();

}  // namespace mk9::hitch
