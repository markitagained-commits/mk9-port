# iOS port (iPhone XR and newer)

ios-port, started 2026-11-30 on top of the Android port (fix-play-crash ed91802). Static recompilation: the game code
is native arm64, so no JIT is needed on iOS.

## What it is

- One `MK9.app` (CMake `MACOSX_BUNDLE`, `CMAKE_SYSTEM_NAME=iOS`, arm64, iOS 15+) with the runtime and the GPU plugin
  linked whole, as on Android (`sdk/cmake/rexglue_ios.cmake`).
- `REX_PLATFORM_IOS` (rex/platform.h, from `TARGET_OS_IPHONE`) next to `REX_PLATFORM_MAC`: Darwin's POSIX layer is
  shared with macOS; iOS differs in
  - fibers: the aarch64 assembly switch (`fiber_switch.cpp`, Mach-O symbol names), not ucontext;
  - guest memory: POSIX `shm_open` is refused by the sandbox, so the backing is a named mach memory entry
    (`mach_make_memory_entry_64`) mapped into the reserved window with `vm_map` (`memory_posix.cpp`, `xmemory.cpp`);
  - data folder: `Documents/` replaces "next to the executable" (mk9.toml, logs/, cache/, game_root/), visible in
    Files > On My iPhone > MK9 (`UIFileSharingEnabled`, `LSSupportsOpeningDocumentsInPlace`);
  - Vulkan: MoltenVK linked statically (prebuilt iPhoneOS archives, `ci/moltenvk-ios`, from the owner's
    Theft4-MetalFX CI); the SDK and plume take the entry points directly (`vk_icdGetInstanceProcAddr`, volk names
    renamed as on the Switch); surface = `VK_EXT_metal_surface` on SDL's Metal view (`native_window_ios.mm`,
    `plume_apple_ios.mm`).
- Renderer: the same Renut/plume Vulkan back end and Android optimisations (persistent pipeline cache keyed by GPU and
  driver, barrier hoisting, load-op clears, alpha-test spec constants, 60 fps pacing, CPU BC1-5 decode where the GPU
  has no BC formats: Apple A12 has none, so the decode path is on for the XR).
- Launcher (`app/src/ios/mk9_ios_app.mm`), before the game starts: import an Xbox 360 ISO (XDVDFS extractor from
  Theft4-MetalFX, verified file by file) or an extracted folder via the Files picker, or extract an ISO copied into
  Documents; Upscaler (MetalFX / Bilinear) and render resolution (360p-720p), passed as command-line cvars.
- Settings: `app/mk9_ios_defaults.toml` (compiled in) and `app/mk9_ios.toml` (written to Documents on first start).
  XR defaults: 540p, 256 MB GPU texture budget, 60 fps.

## MetalFX

`app/src/renut_engine/gpu/backend/metalfx_ios.mm`: the final frame is upscaled with `MTLFXSpatialScaler` to the size
it takes on screen; the normal scan-out then samples it 1:1. The scaler setup follows Theft4-MetalFX (RGBA16F output,
perceptual colour processing). The frame's `MTLTexture` and MoltenVK's `MTLCommandQueue` come from
`VK_EXT_metal_objects`; ordering: the scene's `vkQueueSubmit` (`Video::SubmitPartLocked`), the MetalFX
`MTLCommandBuffer` on the same queue, then the present pass. Gated at run time by `ios_upscaler = "metalfx"` and
`[MTLFXSpatialScalerDescriptor supportsDevice:]` (iOS 16+); otherwise, and after any failure, plain bilinear.

**iPhone XR (A12):** Apple's Metal Feature Set Tables list MetalFX spatial upscaling from the Apple3 GPU family
(A9) on iOS 16+, and the A12 is Apple5, so the XR is expected to take the MetalFX path. The deciding check is the
run-time `[MTLFXSpatialScalerDescriptor supportsDevice:]`; if it says NO (or iOS is older than 16, or the scaler fails),
the game uses the bilinear scan-out. The launcher shows which case applies on the device.

## Launcher settings (build 8)

- **Movement**: "D-pad + stick" (default) shows the 8-way d-pad in the bottom-left corner and the floating stick at
  the same time (a thumb on the d-pad presses the pad's d-pad buttons; a thumb anywhere else on the left 45 % is the
  stick, which sends the left stick and the d-pad direction); "Stick only" and "D-pad only" show one of them.
  Buttons follow MK9's Xbox 360 defaults: RB Throw, LB Tag, LT Flip Stance, RT Block, LT+RT X-Ray.
- **Performance overlay**: FPS, frame time, 1 % low, game / render / GPU ms a frame and which one limits, render
  resolution, memory footprint, thermal state and audio underruns at the top of the screen. Turning it on also starts
  the built-in profiler (logs/perf.txt every 5 s; the per-thread CPU sampler stays off on iOS).
- **Audio diagnostics**: "Record on this launch" saves 30 s of exactly what the game sends to the speaker (starting
  20 s after Play) as audio_output.wav in Files > On My iPhone > MK9. Not kept for the next launch.

## Audio (build 8)

CoreAudio consumes 1024-sample buffers, so the SDL driver asked the game for 4 audio frames (256 samples each) in a
row every 21 ms. The Switch port found that this pattern starves MK9's audio server voice ("robotic" in-game audio)
and fixed it with a pump; the iOS build now uses the same pump (audio_sdl_pump = true: one frame every 5.333 ms,
6 frames queued, oldest dropped if the device stops consuming). The game's audio thread and the pump run at
user-interactive QoS. perf.txt has an "audio" line (frames, underruns, frames per device callback, device buffer).

## Install (unsigned IPA)

- **TrollStore** (iOS 15.0-16.6.1 / 17.0 on supported devices): open the IPA in TrollStore. Keeps the ad-hoc
  signature's entitlements (`extended-virtual-addressing`, `increased-memory-limit`).
- **Sideloadly / AltStore**: sign with your Apple ID. A free Apple ID strips the entitlements, so the 4.5 GB guest
  address window may not be reservable on a 3 GB iPhone (the log says so); a paid developer account keeps them.

## Build

GitHub Actions, private build repository only (`.github/workflows/ios.yml`, macOS runner, Xcode 16): MoltenVK archives
(cached), third-party sources, then the private release `ios-inputs` (generated game code + Renut shader caches +
prebuilt host shader headers), engine compile, game code compile, link, ad-hoc sign with `app/ios/MK9.entitlements`,
`Payload/MK9.app` zipped to `app-ios.ipa`.

## Known risks

- Address space: 4.5 GB contiguous reservation needs `com.apple.developer.kernel.extended-virtual-addressing`.
- RAM: iOS kills apps on a 3 GB phone at roughly 1.8-2 GB; the 256 MB texture budget and 540p are the first levers.
- MoltenVK: no geometry shaders (Renut's rectangle-list / point-sprite GS paths need their fallbacks), primitive
  restart always on for strips, triangle fans emulated (disabled in plume), no BC textures on A-series GPUs
  (CPU decode).
- Untested on a device at the time of writing.
