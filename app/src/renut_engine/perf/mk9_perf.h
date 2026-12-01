// android-port (2026-11-29, tester vc8): the built-in profiler, "what is making it slow".
//
// On by default in the tester (package com.markita.mk9.tester), off in the game app; mk9_perf = 0 / 1 in mk9.toml
// forces it. It writes, in the files folder's logs/:
//   perf.txt          every 5 s one block: fps and frame times, the game thread's and the render thread's time per
//                     frame (with the render thread's parts), the GPU's time (Vulkan timestamps), time blocked in
//                     acquire / present / pacing, Vulkan calls per frame, texture uploads and CPU BC decodes,
//                     pipelines created (shader stutter), memory, CPU clocks and thermal state; events (movies, the
//                     pipeline cache, the first present) as they happen; a summary of the whole run at exit.
//   perf_samples.txt  where the game and render threads spend their CPU time: a 200 Hz CPU-time sampler (SIGPROF)
//                     records the program counter (and the return address); each line is "count thread module
//                     offset", the offset ready for llvm-symbolizer against the unstripped libmain.so of the build
//                     (its BuildId is in the file's header). Rewritten every 30 s and at exit.
// The previous run's files are kept as perf.prev.txt and perf_samples.prev.txt.
#pragma once

#include <cstdint>

namespace mk9::perf {

// Whether the profiler runs (decided once, at the first call: only from the game's threads, after the config is read).
bool Enabled();
// Whether it has started (any thread; the Java side asks this one, as it may ask before the game has read its config).
bool Running();

// The game thread's Swap (once per presented game frame; the game thread).
void OnGameFrame();
// The render thread finished a frame, 'busy_ms' of work (render_thread.cpp; the render thread).
void OnRenderFrame(double busy_ms);
// A frame's GPU time from the timestamp queries (video.cpp).
void OnGpuFrame(double ms);
// android-port (tester vc13, mk9_split_present): the same frame's GPU time split into the game's work (every list
// before the present) and the present pass (scan-out, letterbox, overlays, plus any wait on the swapchain image).
void OnGpuSplit(double work_ms, double present_ms);
// The game thread waited 'ms' for the render thread (frame_stats::OnGameThreadWait).
void OnGameWait(double ms);
// The render thread, as it starts: its CPU time is sampled too.
void RegisterRenderThread();

// One line into perf.txt (and the game log at warn), printf style. Any thread; not from a signal handler.
void Event(const char *format, ...) __attribute__((format(printf, 1, 2)));
// android-port (tester vc10): the game's own Xbox pad bindings (Config/Coalesced.ini, every line naming an XboxTypeS_
// key) as perf.txt events, so the touch pad's mapping can be checked against the game itself. Reads only; tester only.
void LogGameInputBindings(const char *game_root);
// android-port (tester vc10): one draw with this pixel shader (Renut's shader cache hash and SPIR-V size): the window's
// most-drawn pixel shaders go into perf.txt (draws a frame, and draws x SPIR-V size as a rough cost rank). Render thread.
void CountPixelShaderDraw(uint64_t hash, uint32_t spirv_bytes);

// Cutscene frames decoded by FFmpeg and the time it took (mk9_movie.cpp).
void CountMovie(uint32_t frames, uint64_t decode_ns);

// Writes the run's summary and the samples now (the activity is finishing, or the process is going to the
// background). Safe to call more than once.
void Flush(const char *why);

// android-port (tester vc11): pending events and the samples written now (a logs export is about to read the files).
void Snapshot(const char *why);

// Android's thermal status (PowerManager.getCurrentThermalStatus) and the battery temperature, from the Java side.
void SetThermal(int status, float battery_c);

// The overlay's line: the last second's averages.
struct Live {
  float fps = 0, frame_ms = 0, game_ms = 0, render_ms = 0, gpu_ms = -1;  // gpu_ms < 0: no GPU timestamps
  // android-port (tester vc13): per frame CPU: the render thread's own CPU time, of its busy time the guest draw
  // translation and vkQueueSubmit; GPU split (work / present pass, -1: not split); the top GPU kinds, one per line
  // ("ms name"), of the last second.
  float render_cpu_ms = 0, translate_ms = 0, submit_ms = 0, gpu_work_ms = -1, gpu_present_ms = -1;
  char gpu_top[192] = {};
};
Live GetLive();

}  // namespace mk9::perf
