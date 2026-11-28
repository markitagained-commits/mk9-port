# Android port (arm64-v8a)

**This fork is a mobile port: Android is the only target.** Mobile-first choices (touch-first UI, phone defaults) win
over Switch/PC parity. The Switch and PC code stays in the tree, unmaintained, only so upstream (Thorhax/mk9-nx) fixes
keep merging; their builds are not kept working here.

Branch `android-port`, started 2026-11-28. Goal: the Switch build's features on Android phones (Vulkan 1.1+, arm64,
Android 10 / API 29+), from budget 4 GB phones (Galaxy A16: Exynos 1330 / Mali-G68 MP2 or Helio G99 / Mali-G57 MC2) up.
Nothing from the game is in the repository: you build from your own disc, as for PC and Switch.

## How it is put together

| Part | Switch | Android |
|---|---|---|
| Entry | `windowed_app_main_switch.cpp`, NRO | SDL3's `SDLActivity` (`android/app/.../MK9Activity.java`) loads `libmain.so`, enters `SDL_main` (`windowed_app_main_sdl.cpp`) |
| Binary | one static NRO, runtime linked whole | one `libmain.so`, runtime + GPU plugin linked whole (`sdk/cmake/rexglue_android.cmake`) |
| CPU layer | `_posix` + `_switch` files | `_posix` files (bionic); fibers use the Switch's AAPCS64 assembly switch (`fiber_switch.cpp`): bionic has no `makecontext`/`swapcontext` |
| Guest memory | Horizon window | `ASharedMemory` (API 26+) + `mmap` at 1<<32.. (`memory_posix.cpp`, Xenia's Android path); 39-bit VA leaves room for the 4.5 GB reservation |
| Renderer | Renut on deko3d | Renut on plume's **Vulkan** back end (`renut_gpu_backend = "vulkan"`), `VK_KHR_android_surface` from SDL's `ANativeWindow` |
| Shaders | deko3d GLSL package + DKSH cache | Renut's SPIR-V cache from a PC (Linux) build of this tree (`out/pc/renut_gpu/shader_cache.cpp`) compiled in; persistent `VkPipelineCache` in `cache/renut_pipelines.bin` |
| Input | libnx HID (Joy-Con, Pro) | SDL gamepads (Bluetooth/USB Xbox, DualSense, ...), plus the on-screen pad (`rex::input::touch`) |
| Audio | libnx audren | SDL3 audio (AAudio, OpenSL ES fallback) |
| Data folder | `sdmc:/switch/mk9-nx/` | `/storage/emulated/0/Android/data/com.markita.mk9/files/` (no storage permission) |

Data folder layout (same as next to the NRO): `mk9.toml`, `touch_layout.toml` (optional), `game_root/` (your extracted
disc: made by the setup screen below, or `python tools/extract_iso.py` and a copy over USB), `logs/`, `cache/`, saves.

## First start: the setup screen (ISO extraction on the phone)

`SetupActivity` (the launcher) checks `game_root` against the game file list compiled into the APK
(`assets/mk9_game_files.txt` = `app/mk9_game_files.txt`: sizes and SHA-256 only, no game data). Complete: a home screen
(Play / Graphics & performance / Game files). Missing or wrong files: the setup screen.

- **Pick my .iso**: Android's file picker (`ACTION_OPEN_DOCUMENT`, Storage Access Framework). No storage permission:
  the app reads only the file you pick. The read permission is kept so an interrupted extraction can resume.
- Checks before writing anything: a CCI / CISO / GOD-STFS / ZAR container is refused with a message (convert it to a
  plain .iso first); the XDVDFS game partition is found (XGD2 0x0FD90000 first, then raw / XGD3 / XGD1, then a scan of
  the first GB); `default.xex` must be at the root; its XEX2 execution info must say **title 575207FD** (anything else
  is refused) and **version 0.0.0.8** (another version: a dialog explains the mismatch and offers Cancel / Extract
  anyway); free space = what is still to write + 128 MB (about 7.9 GB for a fresh extraction).
- Extraction: streaming with positional reads, 1 MB at a time (only directory tables are held in memory); each file is
  written to `<name>.part`, synced and renamed. **Resumable**: complete files are skipped, a `.part` continues from its
  length; "Resume the last extraction" reopens the same image. Progress bar with files and GB.
- Verification: the same size check as the game's own (`mk9_file_check`, now on for Android: sizes at every start,
  SHA-256 of the files open at a crash at the next start, a message box and `cache/setup_needed.txt`, which sends the
  next start to the setup screen).
- **Pick an extracted folder** (`ACTION_OPEN_DOCUMENT_TREE`): the folder holding `default.xex` (or the folder right
  above it) is copied into `game_root` with the same checks and resume. Copying `game_root` over USB still works too.
- Port of `tools/extract_iso.py` (`IsoImage.java`, `XexInfo.java`); CI's `setup-ui` job compiles it against
  `android.jar` and runs it on a synthetic XGD2 image (`tools/make_test_iso.py`, no game data).

The extraction screen stays awake (`FLAG_KEEP_SCREEN_ON`) but is not a foreground service: if Android kills the app
mid-way, start it again and press Resume.

**What extraction on the phone does not do.** The game's code in the APK is statically recompiled from `default.xex`
when the APK is built (`tools/codegen.sh`), and Renut's shaders are compiled in. Extraction on the phone supplies the
game's *assets* only. The APK must still be built from the same `default.xex` (version 0.0.0.8): a different version's
data may not match the recompiled code, which is why the setup screen checks the version.

## Settings (before launch)

"Graphics & performance" on the home screen writes the player's `mk9.toml` (keeps its comments; "Preset" comments a key
out so `mk9_quality_preset` decides it). Applied at the next game start.

| Option | Key | Choices |
|---|---|---|
| Quality preset | `mk9_quality_preset` | Auto, Low 480p30, **Low 720p30** (`low720`), Medium 720p60, High 720p60 |
| Internal resolution | `renut_resolution` | Preset, 480p, 720p, 1080p, 1440p |
| Frame rate cap | `mk9_fps_cap` | Preset, 30, 45, 60, Unlocked |
| Texture memory budget | `mk9_gpu_memory_budget_mb` | Preset, 192-512 MB, Driver |
| Anisotropic filtering | `renut_anisotropic_filtering` | Off (game's), 2x, 4x, 8x |
| MSAA | `sa2_renut_msaa` | Off, 2x, 4x |
| Shadow resolution | `renut_shadow_resolution` | Console 1x, follow resolution, 2x |
| Post-processing buffers | `renut_post_process_precision` | 8-bit, 16-bit |
| Vsync | `renut_vsync` | On, Off |
| Present mode | `renut_present_mode` | Mailbox (default; FIFO where not offered), FIFO |
| Swapchain images | `sa2_renut_double_buffer` | 3, 2 (less latency) |
| Sustained performance | app setting | On (default), Off |
| Performance overlay | app setting | FPS (game frames, JNI), app RSS, battery temperature, thermal throttling |
| On-screen pad | `touch_controls`, `_opacity`, `_scale` | Auto/Always/Off, 5-100 %, 50-200 % |

Not offered yet, because the renderer has no switch for it: dynamic resolution, 360p/540p (Renut's `RenderScale` has
no 1/2 or 3/4 code), texture max size, shadows off, bloom / DOF / motion blur toggles, frames in flight other than 2
(`kFramesInFlight` is a constant), async shader compiles on Vulkan (`mk9_async_pipelines` is deko3d-only), big-core
affinity. Nor is the in-game ImGui menu (Renut's overlay takes Win32 input only).

## Building

```sh
python tools/fetch_thirdparty.py
# 1. PC (Linux) tree as in docs/building.md: rexglue, codegen, glslangValidator, and Renut's shader cache
cmake --build out/pc --target renut_shader_cache_gen          # writes out/pc/renut_gpu/shader_cache.cpp
# 2. The APK (NDK r27+, CMake 3.25+, Gradle 8.11, JDK 17)
export ANDROID_NDK_HOME=$ANDROID_HOME/ndk/27.2.12479018
cd android && gradle assembleRelease                           # app/build/outputs/apk/release/
```

Runtime only (what CI proves): `cmake --preset android-arm64 -S sdk && cmake --build sdk/out/build/android-arm64
--target rexruntime rexgpu-xenos`.

CI (`.github/workflows/android.yml`): jobs `sdk` (runtime, libmain.so link check, and a compile of the app's
Android-only sources) and `setup-ui` always; job `apk` with the secret `MK9_XEX_URL` (private link to your default.xex)
**or** `MK9_ISO_URL` (private link to your .iso: only `default.xex` is extracted with `tools/extract_iso.py --xex-only`,
the image is deleted at once; nothing from it is uploaded or cached), plus `MK9_RENUT_SHADER_CACHE_URL` (private link to
your shader_cache.cpp). The APK holds code and shaders
generated from your game: it is uploaded only on a manual run with `upload_apk`, and public-repo artifacts are visible
to any signed-in GitHub user. Do not publish it.

## Quality presets

`mk9_quality_preset` = `auto` | `low` | `medium` | `high` (src/mk9_android_presets.cpp). Auto picks from RAM and SoC
at each start; any key you set in mk9.toml wins over the preset.

| | low | medium | high |
|---|---|---|---|
| `renut_resolution` | 480p | 720p | 720p |
| `mk9_fps_cap` | 30 | 60 | 60 |
| `mk9_gpu_memory_budget_mb` | 256 | 384 | 512 (Switch's) |
| `banjo_renut_textures_reserve_mb` | 96 | 128 | 192 |

Auto: RAM <= 4.5 GB or a known 2-core-GPU SoC (Helio G99, Dimensity 6100+, Exynos 1330, Exynos 850, SD 680/480, ...)
-> low; <= 6.5 GB -> medium; else high.

## Memory (4 GB phones)

The Switch settled at a 2.06 GB heap with a 512 MB GPU budget. Android's target on low: total RSS ~1.4-1.6 GB.
Levers in this pass: the GPU budget (unified memory, so the texture policy now releases cold textures on Vulkan too:
`mk9_gpu_memory_budget_mb`), `-Os` + ThinLTO for the generated game code (`MK9_ANDROID_GAME_O2`, `MK9_ANDROID_LTO`),
`--gc-sections`, `libmain.so` mapped from the APK uncompressed. Price: lower budgets mean more texture re-uploads,
i.e. short hitches at stage and fighter changes (the Switch's soaks: 512 MB -> 94 five-second windows with a >100 ms
frame in 41 min; 400 MB -> 109).

Not done yet: mmap of the shader index (`sa2_shader_library.cpp` LoadIndexed copies each container into its own
vector; the Renut path compiles its cache into the binary instead, so this matters only for the `me` renderer).

## On-screen pad

`touch_controls` = `auto` (shown while no controller is connected) | `on` | `off`; `touch_controls_opacity`,
`touch_controls_scale`, `touch_controls_stick_deadzone`, `touch_controls_haptics`. A synthetic player-1 device merged
into the same XInput path as the SDL pad. Multitouch; 8-way stick and d-pad; fingers slide between buttons; macro
buttons (several pad buttons in one tap; the default layout has `LT+RT`); sequence buttons (a timed input list in one
tap, F/B relative to the facing toggle); haptic tick per press.

`touch_layout.toml` (data folder) replaces the built-in layout:

```toml
[[control]]
kind = "button"          # stick, dpad, button, sequence, flip
label = "X-Ray"
press = "LT+RT"          # A B X Y LB RB LT RT LS RS START BACK UP DOWN LEFT RIGHT, joined with +
side = "right"           # x measured from this edge; x, y, r in fractions of the screen height
x = 0.36
y = 0.20
r = 0.06

[[control]]
kind = "sequence"
label = "Move 1"
steps = ["AWAY 50", "FWD 50", "FWD+X 70"]   # FWD / AWAY follow the facing toggle; then milliseconds held
side = "right"
x = 0.55
y = 0.45
r = 0.055
```

## Latency

Touch: SDL's `SDLSurface` receives `MotionEvent`s and passes them to native code (one JNI call per event, no
round-trip); `requestUnbufferedDispatch(SOURCE_TOUCHSCREEN)` (API 30+) stops Android batching them to vsync. The pad
stores fingers only; the XInput state is computed when the game polls, with no smoothing or debounce. Present: plume's
FIFO swapchain with Renut's frames-in-flight limit; the activity asks for the panel's highest refresh rate,
sustained performance mode, and Android game mode (`game_mode_config.xml`).

## Lifecycle and presentation

When the app goes to the background Android destroys the `ANativeWindow`. Renut (`present.cpp`,
`AndroidSurfaceLocked`): an SDL event watch flags WILL/DID_ENTER_BACKGROUND .. DID_ENTER_FOREGROUND; at each present the
current window is read from SDL. In the background, or when the window changed, the swapchain (and its VkSurface) is
dropped after the GPU is idle, and no present happens; back in the foreground a new swapchain is made on the new window.
Present mode: `renut_present_mode = "mailbox"` (plume picks MAILBOX when the surface offers it, else FIFO), with
`kFramesInFlight` = 2. Not yet run on a device (the APK job needs the secrets).

## Shaders: could the Renut cache be made without a PC build?

Renut's cache (`renut_shader_cache_gen`, gpu.cmake) = XenosRecomp over the shader containers in
`out/renut_shader_dump`, compiled to SPIR-V with DXC. For MK9 that dump is the run-time dump plus the disc scan:
`ue3_shader_scan` over the `*.xxx` packages finds 7,037 of the 7,042 containers the game registers
(docs/mk9-renut-census.md); the other 5 are Direct3D's own and come only from a run-time dump.

- **In CI (with `MK9_ISO_URL`): realistic, not done yet.** Steps: extract the `*.xxx` files (~7.5 GB, runner disk is
  tight), `ue3_shader_scan`, XenosRecomp + DXC (Linux), then add the 5 Direct3D shaders (they would need to be carried
  as a captured list, which is game data, or be made by `find_shader_microcode` from default.xex: unverified). Until
  then `MK9_RENUT_SHADER_CACHE_URL` stays.
- **On the phone: not realistic now.** It needs XenosRecomp and DXC built for Android arm64 (DXC alone is tens of MB)
  and compiles ~19,000 containers on a phone CPU; the Switch's browser installer does a similar job in WebAssembly for
  the `me` renderer's package, not for Renut's SPIR-V cache, and its output is compiled into the binary at build time.
