# Android built-in profiler (tester vc8)

`app/src/renut_engine/perf/mk9_perf.cpp`, counters in `app/thirdparty/plume/plume_perf.h`.

On by default in the tester (`com.markita.mk9.tester`), off in the game app. `mk9_perf = 1` / `0` in `mk9.toml`
forces it on or off; `mk9_perf_sample_hz` (default 200, 0 = off) sets the sampler's rate.

## Files (Android/data/<package>/files/logs/)

- `perf.txt`: a header with the libmain.so BuildId, then one block every 5 s:
  - fps, frame time average / median / 99 % / max, frames over 20 and 34 ms, and a verdict
    (on pace / GPU-bound / render-thread-bound / game-thread-bound);
  - game thread: CPU ms per frame (the recompiled game) and the time it waited for the render thread;
  - render thread: busy ms per frame (and CPU ms), split into draw translation (DrawStateLocked: one guest draw to
    Vulkan), descriptor writes, vkQueueSubmit, texture untile/convert/BC decode, other;
  - GPU ms per frame from Vulkan timestamp queries (or a note when there are no results);
  - time blocked in vkAcquireNextImageKHR, vkQueuePresentKHR, the 60 fps pacing sleep and GPU fence waits;
  - per frame: Vulkan draws, pipeline binds (and set calls), descriptor writes, descriptor set binds, submits, buffer
    copies, texture copies, render-thread work items;
  - (vc9) passes: render passes a frame, attachments loaded / cleared / don't-care / stored a frame (tile memory
    traffic on Mali: every "loaded" is a full read of that target from memory, every "stored" a full write), clears
    folded into load ops, pass breaks avoided (same framebuffer again, read-only no-op barriers) and descriptor set
    binds skipped as redundant;
  - (vc9) decode pool: BC decode slices run on the worker threads and the deepest queue of the window;
  - texture uploads, CPU untile/convert MB and ms, of it BC decoded on the CPU (devices without BC: Mali);
  - pipelines created (any thread) with total and longest ms (shader stutter), lookups and memo misses, the pipeline
    cache size loaded at start;
  - cutscene frames decoded by FFmpeg and their time, and (vc9) frames uploaded to their texture;
  - memory: RSS, live GPU buffer / image allocations;
  - CPU clocks and thermal zones when /sys allows it, Android's thermal status and the battery temperature.
  Events as they happen ((vc9) "movie: first frame texture uploaded" and "movie: first draw sampling a movie frame
  texture" once per movie; sampler start, first game frame / present, movie file opens and codec open/close, pipeline
  cache saves), and a run summary when the game is closed.
- `perf_samples.txt`: a 200 Hz CPU-time sampler (SIGPROF on per-thread CPU clocks) of the game and render threads.
  Lines: `count  percent  thread  pc|caller  module  offset`. Rewritten every 30 s, when the app goes to the background
  and at exit. Symbolize libmain.so offsets with
  `llvm-symbolizer --obj=<unstripped libmain.so of the same BuildId> --relative-address`.
- The previous run's files: `perf.prev.txt`, `perf_samples.prev.txt`.

All four are in the logs zip (first screen: "Logs, performance report, last crash (Share zip)"), and the tail of
perf.txt plus the head of perf_samples.txt are in the crash report.

The FPS counter overlay (on by default in the tester) adds `game X ms | render Y ms | GPU Z ms | <limit>`.
