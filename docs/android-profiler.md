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

## Tester vc10 additions

- `pass breaks` line: render passes ended a frame by reason — another framebuffer bound (and, of those, how many had
  the very same attachments: merge candidates), a barrier that touched an attachment, a copy / resolve outside a
  pass, a clear-only pass (no draw), other (command list end, queries); attachments whose LOAD was replaced because
  nothing had written them (they had just left the UNKNOWN layout: Vulkan's UNDEFINED, contents already gone);
  depth/stencil stores dropped (learned DONT_CARE, cvar `mk9_depth_store_skip`) and mispredicts (a use that read a
  depth target whose store had been dropped: learning turns off for that target for good).
- `pipe cache` line: driver cache hits / misses / no feedback for the window's pipeline creations
  (VK_EXT_pipeline_creation_feedback), the cache file's size now, pipeline_list.bin records at start, and listed
  pipelines queued / built ahead by the prebuild workers.
- `pixel shaders` line: the window's distinct pixel shaders and the top 8 by draws x SPIR-V size (hash, draws a frame,
  SPIR-V KB): a rough rank for where GPU time goes until per-draw GPU timing exists.
- Events: `pipeline cache <path>: loaded (same key | earlier build's file) / rejected: <why>, N KB given to the
  driver` at start; `input binding: <line>` for every line of the game's Config/Coalesced.ini naming an XboxTypeS_ key
  (the game's own pad bindings); `movie: GetOutput writes I420 WxH to guest <addr>` and `movie: draw binds texture
  <va>: <path>, base <phys>, ...` (up to 16 distinct textures a movie: which Renut path each movie texture takes).
- GPU ms: spans with an unavailable or wrapped timestamp are dropped (no more 51598329 ms); game thread CPU ms is per
  thread (no more 118248359446 ms when Swap moves to another thread).

## Tester vc11 additions

- Stale logs fixed. Until vc10 the first screen's "Logs" view, after a clean exit (no `running.txt`), showed and zipped
  the `crash_report.txt` of the last CRASH (the zip only wrote the report when no file existed), and every export
  reused `mk9_logs.zip` (one content:// Uri a share target could cache). Now every Share / Save to Downloads: asks a
  running game to write its pending events and samples (`nativeLogsSnapshot`), builds a fresh report, and writes a NEW
  zip `mk9_logs_<yyyyMMdd_HHmmss>.zip` (with `export_info.txt`: each file's time and size). The Logs screen shows when
  perf.txt / perf_samples.txt / stages.log were last written.
- In game: long-press the FPS overlay, or hold three fingers on the top half of the screen for 1.2 s ->
  `Downloads/mk9_logs_<date>_<time>.zip`. Going to the background (at most once a minute) and closing the game save
  `Downloads/mk9_logs_auto_<date>_<time>.zip` (newest 3 kept).
- perf_samples.txt is rewritten every 5 s (was 30 s); perf.txt is appended + fsynced every 5 s window as before.
- Overlay: top centre of the cut-out safe area below Back/Start, bigger text on a dark box: FPS, frame ms avg / 1 %
  low, game / render / GPU ms, bottleneck, render resolution -> screen size.
- `pass breaks` line: `merged into the open pass instead` = framebuffer changes over the very same attachments that
  continued the open render pass (cvar `mk9_pass_merge`, default on; set false in mk9.toml to compare).

## Tester vc12 additions

- `barriers` line: barriers recorded while a render pass was open, per frame, by what they were for:
  - ended the pass: an attachment of the open pass moved to a copy/resolve source (a resolve or copy of the target
    being drawn), an attachment moved to a read layout (the target sampled next), an attachment to another layout,
    buffer barriers, a texture that is not an attachment leaving a read layout (a re-upload, or a sampled texture
    becoming a target), to/from GENERAL (compute / storage);
  - `hoisted before the pass (no break)`: barriers on textures that are not attachments of the open pass and that no
    draw of the pass can have read (written before the pass began: by an earlier pass, a copy, an upload, or never),
    recorded before the pass's begin instead of ending it (`into a read layout`: of them, the ones that make something
    sampleable). cvar `mk9_barrier_hoist` (default on; `false` in mk9.toml = vc11 behaviour);
  - `redundant same-layout`: barriers on a texture already in that (non-read) layout;
  - `passes resumed on the attachments a barrier ended (splits)`: the real cost of a barrier break on a tiler: the
    pass after it loads the very tiles the break stored. A barrier that ends a pass whose framebuffer changes next
    anyway costs nothing extra;
  - `draws dropped (shader in no cache)`.
- Events: the first 4 barriers of each kind (then one in 4096) with the texture's size, format and layouts
  (`barrier in an open pass #N: ...: pass ended` / `: hoisted before the pass`); `draw dropped: shader not in the shader
  caches (VS ..., PS ...)` (first 12); `shader <hash>: from the XEX shader cache` (first 16); `movie: decoder buffer
  <addr> ...` (once per buffer: whether a texture can alias it). `movie: GetOutput writes ...` is now logged for the
  first 6 frames of each movie only.
- Note on `don't-care` in the passes line: it counts LOAD ops. The learned depth STORE skip shows as `depth stores
  dropped` in the pass breaks line.

## Tester vc13 additions (GPU cost work)

- `GPU by pass` (perf.txt, every 5 s): the GPU time per frame by kind of work (Renut's `gpu_profile` labels: `draws
  WxH color|color+depth|depth` per render target, `resolves`, `depth resolves`, `texture uploads`, `resolve host mip
  levels`, `present and overlays`, `other`), with draws a frame. On whenever the profiler runs (the tester), not only
  with `renut_gpu_profile`. plume writes a timestamp asked for inside an open render pass right after that pass ends,
  so every span falls on a pass boundary (a timestamp inside a pass on a tiler measures the binning, not the pass).
- `GPU split`: with `mk9_split_present` (Android default on) the frame's work is submitted before the swapchain image
  is acquired and the present pass is its own submission; the line gives game work ms + present pass ms (the present
  part includes any wait for the image) and the output (swapchain) size.
- `cpu/frame`: game thread CPU, render thread CPU / busy, and of it guest draw translation, descriptor writes,
  vkQueueSubmit, texture untile/decode; acquire / present blocking shown apart (not CPU work).
- Events: `swapchain: window WxH, images WxH (short side limit N; surface extents ...)`, `output resolution ...`,
  `swapchain images: N`, `frame rate hint: ...`.
- Overlay: `CPU render X (xlate Y, submit Z)`, `GPU work A + present B`, the three most expensive GPU kinds of the last
  second, render size -> output size -> screen size, panel refresh rate.
- Settings: `mk9_output_resolution` (native / 1080p / 900p / 720p / 540p: the swapchain's shorter side; the
  compositor scales it to the panel), `renut_anisotropic_filtering = Off` (no anisotropy at all; `Game` keeps the
  game's own). Lowest preset (`low`): 360p, 540p output, anisotropy off.
